#include "mqtt_bridge.h"
#include "cloud_hold.h"
#include "click.h"
#include "mqtt_rx.h"
#include "mqtt_subs.h"   /* abonnements regroupes en quelques paquets */
#include "sched_text.h"
#include "sched.h"          /* SCHED_STATUS_JSON_MAX : le plus grand message recu (MQTT_RX_MAX) */
#include "hardware_config.h"
#include "mqtt_tls_policy.h"
#include "memprobe.h"
#include "tls_pool.h"   /* TARGET_NAME, utilise ligne 130 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <mqtt_client.h>
#include <esp_log.h>
#include <esp_app_desc.h>
#include <esp_crt_bundle.h>
#include <nvs.h>
#include <cJSON.h>
#include <esp_timer.h>
#include <esp_system.h>    /* esp_reset_reason (etat systeme) */
#include <esp_wifi.h>      /* SSID du reseau rejoint (etat systeme) */
#include "wifi_bridge.h"
#include "cover_attrs.h"   /* json_string : SSID et hote echappes pour JSON */
#include "ota.h"           /* etat de la version (essai, precedente) pour le portail */

/* Adresse du broker local, au niveau du fichier : mqtt_bridge_start la pose, l'etat systeme en lit l'hote. */
static char s_uri[160];
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

/* Evenements qui demandent une reponse du broker : le reseau marche (garde-fou, wifi_bridge). */
static bool mqtt_event_proves_network(esp_mqtt_event_id_t id) {
    return id == MQTT_EVENT_CONNECTED || id == MQTT_EVENT_DATA || id == MQTT_EVENT_PUBLISHED
        || id == MQTT_EVENT_SUBSCRIBED;
}


static const char *TAG = "mqtt";
static esp_mqtt_client_handle_t s_mqtt = NULL;
static mqtt_handlers_t          s_hdl = {0};
static bool s_rx_retained;   /* message local en cours : conserve par le broker, envoye a l'abonnement */
bool mqtt_rx_retained(void) { return s_rx_retained; }
static char s_client_id[32];
static char s_avail_topic[64];   /* topic de disponibilite HA (LWT) : openprofalux/<device>/status */

/* Certificats TLS charges sur le tas quand mqtts:// est actif, gardes vivants le temps de
 * la connexion (esp-mqtt peut les referencer), liberes au stop. NULL = absent. */
static char *s_tls_ca = NULL, *s_tls_cert = NULL, *s_tls_key = NULL;

/* ── Connexion CLOUD additive (broker ISNO), EN PLUS du local qui reste INTACT. Un 2e client, ses
 * propres certificats, et des topics prefixes par le device_id (= segment d'isolation de l'ACL). ── */
static esp_mqtt_client_handle_t s_mqtt_cloud = NULL;
static char s_curi_saved[160] = "";   /* broker du client cloud en cours (pause/reprise) */
static char  s_cloud_id[40];      /* device_id (doit = CN du certificat client cote broker) */
static char  s_cloud_base[56];    /* "openprofalux/{device_id}" */
static char  s_cloud_avail[72];   /* LWT cloud : "{base}/status" */
static char *s_cloud_ca = NULL, *s_cloud_cert = NULL, *s_cloud_key = NULL;
static volatile bool s_cloud_connected = false;
/* Coupures et tentatives ratees du cloud depuis le demarrage, publiees avec le battement : une
 * fuite par tentative se voit alors comme une baisse de memoire a chaque increment. */
static volatile uint32_t s_cloud_drops = 0, s_cloud_errors = 0;
uint32_t mqtt_cloud_drops(void)  { return s_cloud_drops; }
uint32_t mqtt_cloud_errors(void) { return s_cloud_errors; }
static volatile bool s_connected = false;         /* client local connecte (lu par sa file) */

/* Tour de poignee de main TLS (tls_pool.h) : pris juste avant la connexion (BEFORE_CONNECT,
 * distribue dans la tache du client, avant la connexion TCP et TLS), rendu une seule fois au
 * premier evenement qui la conclut (CONNECTED, ERROR ou DISCONNECTED) ou a l'arret du client.
 * Le local ne le prend qu'en mqtts://. */
static bool s_local_tls = false;
static bool s_turn_local = false, s_turn_cloud = false;
static void turn_take(bool *held) { if (!*held) *held = tls_turn_take(TLS_TURN_WAIT_MS); }
static void turn_give(bool *held) { if (*held) { *held = false; tls_turn_give(); } }

/* ── Envoi par FILE, une par connexion ──
 * esp-mqtt tient le verrou d'un client pendant que sa tache traite un evenement (connexion,
 * message recu) et pendant qu'elle se connecte. Publier DIRECTEMENT sur un client depuis la
 * tache de l'AUTRE client croise les deux verrous : a la connexion simultanee des deux
 * brokers, la tache locale attend le verrou cloud pendant que la tache cloud attend le verrou
 * local, et tout ce qui publie ensuite reste bloque (battement, donc validation OTA). Mesure
 * le 2026-11-13 sur l'ATOM et reproduit dans QEMU (test/qemu/run.sh).
 * Ici, publier = deposer dans la file du client vise ; une tache par client la vide. Aucune
 * tache ne tient un verrou de client en attendant l'autre : les deux connexions vivent en
 * parallele, et un broker injoignable ne retarde plus l'autre. L'ordre est garde par client.
 * Seules les publications d'un client DEPUIS SA PROPRE tache (disponibilite a la connexion)
 * restent directes : meme tache, meme verrou, rien a croiser. */
#define OUTBOX_DEPTH     32   /* emplacements : la tache vide la file au fil de l'eau */
/* Plafond des copies en attente, par connexion. Mesure le 2026-11-13 sur l'ATOM (broker local
 * injoignable, volet en mouvement) : la file cloud s'est remplie de 32 copies d'etat (~400 o
 * chacune, plus de 12 Ko) pendant une ecriture TLS lente, le tas est tombe a 16 o et tout a
 * echoue ensuite (web en 500, cloud incapable de se reconnecter). 6 Ko laissent passer une
 * annonce HA complete au fil de l'eau (l'emetteur attend la place, voir OUTBOX_WAIT_MS). */
#define OUTBOX_BUDGET  MQTT_OUTBOX_BUDGET   /* 6 Ko, declare dans mqtt_bridge.h */
#define OUTBOX_FULL_RETRIES 20   /* file interne esp-mqtt pleine : 20 x 50 ms = 1 s au plus */
#define OUTBOX_FULL_WAIT_MS 50
#define OUTBOX_WAIT_MS  200   /* file pleine : attente bornee, puis le message est compte perdu */
/* Pile : 1 552 o utilises au plus haut sur l'ATOM (cloudtest5, out_stack = 1 520 o libres sur
 * 3 072). 2 304 o laissent ~750 o de marge. out_stack, publie avec le battement, le surveille. */
#define OUTBOX_STACK   2304
/* Pile de chaque tache esp-mqtt (une pour HA, une pour le cloud). Marge minimale mesuree au
 * pire cas sur l'ATOM Lite le 2026-11-14 : 2948 o jamais touches sur les 6144 par defaut,
 * poignee de main TLS mutuelle et commandes comprises. 5120 en gardent ~1,9 Ko. */
#define MQTT_TASK_STACK 5120
/* Keepalive du client CLOUD. Le broker declare un client mort apres 1,5 keepalive sans paquet : a 120 s
 * (defaut d'esp-mqtt), une liaison coupee sans fermeture (Wi-Fi faible, box qui oublie la connexion)
 * laissait le boitier « en ligne » pendant 3 minutes, et les ordres envoyes entre-temps partaient dans
 * le vide (vu le 2026-12-18 : ordres perdus, reconnexion 7 minutes plus tard sans deconnexion vue par
 * le broker). A 30 s, il est vu hors ligne en 45 s au plus ; le cout est un PINGREQ toutes les 30 s. */
#define CLOUD_KEEPALIVE_S 30
#define OUTBOX_PRIO       5   /* celle des taches esp-mqtt */
typedef struct { char *topic; char *payload; int qos; int retain; } outmsg_t;
typedef struct {
    const char *task_name;
    esp_mqtt_client_handle_t *client;   /* &s_mqtt ou &s_mqtt_cloud : NULL = connexion absente */
    volatile bool *connected;           /* &s_connected ou &s_cloud_connected */
    outmsg_t slot[OUTBOX_DEPTH];        /* anneau : head = le plus ancien */
    int head, count;
    size_t bytes;                       /* octets des copies en attente (topic + contenu) */
    SemaphoreHandle_t lock;             /* protege l'anneau, jamais tenu pendant une publication */
    SemaphoreHandle_t room;             /* donne a chaque sortie : reveille un emetteur qui attend */
    TaskHandle_t task;
    SemaphoreHandle_t use;              /* tenu pendant une publication : l'arret attend qu'elle finisse */
    uint32_t dropped;
} outbox_t;
static outbox_t s_out_local = { .task_name = "mqtt_out_local", .client = &s_mqtt, .connected = &s_connected };
static outbox_t s_out_cloud = { .task_name = "mqtt_out_cloud", .client = &s_mqtt_cloud, .connected = &s_cloud_connected };

static size_t outmsg_size(const outmsg_t *m) { return strlen(m->topic) + strlen(m->payload) + 2; }

/* Retire le plus ancien message (anneau verrouille). false = file vide. */
static bool outbox_pop(outbox_t *o, outmsg_t *m) {
    if (!o->count) return false;
    *m = o->slot[o->head];
    o->head = (o->head + 1) % OUTBOX_DEPTH;
    o->count--;
    o->bytes -= outmsg_size(m);
    return true;
}

static void outbox_task(void *arg) {
    outbox_t *o = arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            outmsg_t m;
            xSemaphoreTake(o->lock, portMAX_DELAY);
            bool got = outbox_pop(o, &m);
            xSemaphoreGive(o->lock);
            if (!got) break;
            xSemaphoreGive(o->room);
            xSemaphoreTake(o->use, portMAX_DELAY);   /* le client ne peut pas etre detruit pendant ce temps */
            esp_mqtt_client_handle_t c = *o->client;
            /* Coupee depuis le depot : on jette. Publie sur un client deconnecte, un message QoS 1
             * irait dans la file interne d'esp-mqtt attendre la reconnexion ; or chaque client
             * republie l'etat complet a la connexion (voir plus bas). */
            /* -2 = file interne pleine (OUTBOX_BUDGET) : les accuses du broker la videront, on
             * laisse passer un peu de temps plutot que de perdre une annonce en rafale. */
            for (int t = 0; c && *o->connected && t < OUTBOX_FULL_RETRIES; t++) {
                if (esp_mqtt_client_publish(c, m.topic, m.payload, 0, m.qos, m.retain) != -2) break;
                vTaskDelay(pdMS_TO_TICKS(OUTBOX_FULL_WAIT_MS));
            }
            xSemaphoreGive(o->use);
            free(m.topic); free(m.payload);
        }
    }
}

/* Cree l'anneau et sa tache au premier demarrage du client ; ils vivent ensuite pour toujours
 * (un client arrete puis relance retrouve la meme file). */
static void outbox_open(outbox_t *o) {
    if (o->lock) return;
    SemaphoreHandle_t lock = xSemaphoreCreateMutex(), use = xSemaphoreCreateMutex();
    SemaphoreHandle_t room = xSemaphoreCreateBinary();
    if (!lock || !use || !room
        || xTaskCreate(outbox_task, o->task_name, OUTBOX_STACK, o, OUTBOX_PRIO, &o->task) != pdPASS) {
        ESP_LOGE(TAG, "%s : file non creee (memoire)", o->task_name);
        if (lock) vSemaphoreDelete(lock);
        if (use) vSemaphoreDelete(use);
        if (room) vSemaphoreDelete(room);
        return;
    }
    o->use = use; o->room = room;
    o->lock = lock;   /* en dernier : outbox_send ne depose rien avant que tout existe */
}

/* Rien n'entre dans la file d'une connexion coupee. Mesure le 2026-11-13 sur l'ATOM : pendant
 * qu'un cloud tombe se reconnectait, sa tache d'envoi attendait la fin de la poignee de main et la
 * file se remplissait de copies (un volet en mouvement publie toutes les 150 ms) ; la memoire
 * manquait alors a la poignee de main elle-meme, qui echouait, et ainsi de suite. Rien n'est perdu
 * a ne pas garder ces messages : a la connexion, chaque client republie l'etat complet
 * (annonce HA en local, shutters_cloud_resync pour le cloud). */
/* Pile restee libre au plus bas, la plus petite des deux taches d'envoi : sert a ajuster
 * OUTBOX_STACK d'apres la mesure (publiee avec le battement). 0 = aucune tache. */
uint32_t mqtt_outbox_stack_free(void) {
    uint32_t m = 0;
    outbox_t *all[] = { &s_out_local, &s_out_cloud };
    for (int i = 0; i < 2; i++) {
        if (!all[i]->task) continue;
        uint32_t w = (uint32_t)uxTaskGetStackHighWaterMark(all[i]->task);
        if (!m || w < m) m = w;
    }
    return m;
}

#define DRAIN_POLL_MS 20   /* attente de mqtt_wait_drained entre deux regards */
/* Vrai si la connexion n'a plus rien en route : sa file vide, aucune publication en cours, et rien dans la file
 * d'esp-mqtt (QoS 1 en attente d'accuse). Une connexion absente n'a rien en route. */
static bool outbox_drained(outbox_t *o) {
    if (!o->lock || !o->use) return true;
    xSemaphoreTake(o->use, portMAX_DELAY);   /* aucune publication en cours pendant le regard */
    xSemaphoreTake(o->lock, portMAX_DELAY);
    bool idle = o->count == 0;
    xSemaphoreGive(o->lock);
    esp_mqtt_client_handle_t c = *o->client;
    if (idle && c && *o->connected) idle = esp_mqtt_client_get_outbox_size(c) == 0;
    xSemaphoreGive(o->use);
    return idle;
}
bool mqtt_wait_drained(uint32_t timeout_ms) {
    TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        if (outbox_drained(&s_out_local) && outbox_drained(&s_out_cloud)) return true;
        if ((int32_t)(until - xTaskGetTickCount()) <= 0) return false;
        vTaskDelay(pdMS_TO_TICKS(DRAIN_POLL_MS));
    }
}

/* Rend le client a detruire, apres l'avoir retire de sa file (qui ne le touchera plus). */
static esp_mqtt_client_handle_t outbox_detach(outbox_t *o) {
    if (o->use) xSemaphoreTake(o->use, portMAX_DELAY);
    esp_mqtt_client_handle_t c = *o->client;
    *o->client = NULL;
    if (o->use) xSemaphoreGive(o->use);
    return c;
}

/* Un message retenu (etat, position, attributs) ne vaut que par sa DERNIERE valeur : s'il en
 * attend deja un pour le meme topic, on remplace son contenu au lieu d'empiler une copie. Un
 * volet en mouvement (une publication toutes les 150 ms) ne tient alors qu'un emplacement par
 * topic, quelle que soit la lenteur de la connexion. Le reste attend sa place (OUTBOX_WAIT_MS)
 * dans la limite de OUTBOX_DEPTH messages et OUTBOX_BUDGET octets, puis est compte perdu. */
static int outbox_send(outbox_t *o, const char *topic, const char *payload, int qos, int retain) {
    if (!o->lock || !*o->client || !*o->connected) return MQTT_PUB_OFFLINE;
    if (!payload) payload = "";
    size_t need = strlen(topic) + strlen(payload) + 2;
    TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(OUTBOX_WAIT_MS);
    for (;;) {
        xSemaphoreTake(o->lock, portMAX_DELAY);
        if (retain) {
            for (int i = 0; i < o->count; i++) {
                outmsg_t *s = &o->slot[(o->head + i) % OUTBOX_DEPTH];
                if (!s->retain || strcmp(s->topic, topic)) continue;
                char *p = strdup(payload);
                if (p) {
                    o->bytes = o->bytes - strlen(s->payload) + strlen(p);
                    free(s->payload); s->payload = p; s->qos = qos;
                }
                xSemaphoreGive(o->lock);
                if (!p) break;
                xTaskNotifyGive(o->task);
                return MQTT_PUB_QUEUED;
            }
        }
        if (o->count < OUTBOX_DEPTH && o->bytes + need <= OUTBOX_BUDGET) {
            outmsg_t m = { strdup(topic), strdup(payload), qos, retain };
            bool ok = m.topic && m.payload;
            if (ok) {
                o->slot[(o->head + o->count) % OUTBOX_DEPTH] = m;
                o->count++; o->bytes += need;
            }
            xSemaphoreGive(o->lock);
            if (ok) { xTaskNotifyGive(o->task); return MQTT_PUB_QUEUED; }
            free(m.topic); free(m.payload);
            break;
        }
        xSemaphoreGive(o->lock);
        TickType_t now = xTaskGetTickCount();
        if ((int32_t)(until - now) <= 0 || xSemaphoreTake(o->room, until - now) != pdTRUE) break;
    }
    o->dropped++;   /* journal hors verrou : il peut republier (publish_log) dans cette file */
    ESP_LOGW(TAG, "%s : message perdu (%s), %u depuis le demarrage", o->task_name, topic, (unsigned)o->dropped);
    return MQTT_PUB_LOST;
}

/* Reconnexion espacee : 10 s, puis 20, 40, 80, et 2 min au plus ; 10 s des qu'une
 * connexion reussit. La reconnexion automatique d'esp-mqtt retentait toutes les 10 s
 * sans fin : un broker injoignable ecrivait ~6 lignes toutes les 17 s, plus de la
 * moitie du journal de l'interface (log_ring.h), qui ne gardait plus que 5 minutes.
 * esp-mqtt attend alors esp_mqtt_client_reconnect(), qu'appelle la minuterie. */
#define MQTT_RETRY_MIN_MS  10000
#define MQTT_RETRY_MAX_MS 120000
static esp_timer_handle_t s_retry_timer = NULL;
static uint32_t s_retry_ms = MQTT_RETRY_MIN_MS;
static void retry_cb(void *arg) {
    (void)arg;
    if (!s_mqtt || s_connected) return;
    /* Refus si le client n'attend pas de reconnexion (deja en cours) : on repasse plus
     * tard, pour ne jamais rester deconnecte faute d'avoir relance. */
    if (esp_mqtt_client_reconnect(s_mqtt) != ESP_OK)
        esp_timer_start_once(s_retry_timer, (uint64_t)MQTT_RETRY_MIN_MS * 1000);
}

/* Topic base, set at start */
#define TOPIC_BASE "openprofalux"
/* Plus grand message reassemble quand esp-mqtt le livre en morceaux (mqtt_rx.h) : la liste des horaires
 * (sched/set), que le portail renvoie telle qu'il l'a lue sur sched/list. Elle peut donc atteindre la longueur
 * de celle-ci (SCHED_STATUS_JSON_MAX, sched.h, environ 5 Ko au pire), sans ouvrir la porte a un message demesure.
 * 4 Ko auparavant : la liste publiee au pire cas (4 825 o) aurait ete refusee au retour (revue Codex de #172). */
#define MQTT_RX_MAX SCHED_STATUS_JSON_MAX
static mqtt_rx_t s_rx_local, s_rx_cloud;

static void publish_log(const char *level, const char *msg) {
    if (!s_mqtt) return;
    char topic[64], payload[512];
    snprintf(topic, sizeof(topic), TOPIC_BASE "/log");
    snprintf(payload, sizeof(payload),
             "{\"lvl\":\"%s\",\"msg\":\"%s\",\"client\":\"%s\"}",
             level, msg, s_client_id);
    outbox_send(&s_out_local, topic, payload, 0, 0);   /* appele aussi depuis la tache cloud */
}

/* Route incoming message to handlers based on topic */
static void handle_incoming(const char *topic, int tlen, const char *data, int dlen) {
    char t[128]; int n = tlen < 127 ? tlen : 127;
    memcpy(t, topic, n); t[n] = 0;
    ESP_LOGI(TAG, "RX topic=%s len=%d", t, dlen);
    publish_log("info", t);

    /* Cover HA + switch "Ecoute RF permanente" + repeuplement frames/log -> handler shutters */
    if (strncmp(t, TOPIC_BASE "/cover/", strlen(TOPIC_BASE "/cover/")) == 0
        || strncmp(t, TOPIC_BASE "/frames/log/", strlen(TOPIC_BASE "/frames/log/")) == 0
        || strncmp(t, TOPIC_BASE "/listen/", strlen(TOPIC_BASE "/listen/")) == 0   /* set + state (restauration au boot) */
        || strncmp(t, TOPIC_BASE "/counter/", strlen(TOPIC_BASE "/counter/")) == 0   /* synchro compteur inter-cartes */
        || strncmp(t, TOPIC_BASE "/motion/", strlen(TOPIC_BASE "/motion/")) == 0     /* position partagee inter-cartes */
        || strncmp(t, TOPIC_BASE "/busy/", strlen(TOPIC_BASE "/busy/")) == 0         /* verrou d'emission inter-cartes */
        || strncmp(t, TOPIC_BASE "/update/", strlen(TOPIC_BASE "/update/")) == 0     /* install MAJ via HA */
        || strncmp(t, TOPIC_BASE "/remote/", strlen(TOPIC_BASE "/remote/")) == 0     /* telecommandes connues (portail) */
        || strncmp(t, TOPIC_BASE "/ignored/", strlen(TOPIC_BASE "/ignored/")) == 0   /* telecommandes ignorees (portail) */
        || strncmp(t, TOPIC_BASE "/" SCHED_TOPIC_ROOT, strlen(TOPIC_BASE "/" SCHED_TOPIC_ROOT)) == 0   /* horaires (HA, portail) */
        || strcmp(t, TOPIC_BASE "/ota/rollback") == 0) {                              /* retour arriere (portail) */
        if (s_hdl.on_message) s_hdl.on_message(t, data, dlen);
        return;
    }
    /* OTA pull : payload = URL du .bin */
    if (strcmp(t, TOPIC_BASE "/ota/pull") == 0 && s_hdl.on_ota_pull) {
        char url[256]; int un = dlen < 255 ? dlen : 255;
        memcpy(url, data, un); url[un] = 0;
        s_hdl.on_ota_pull(url);
        return;
    }
}

/* ── Presence ──
 * Apres un redemarrage, le broker garde l'ancienne session jusqu'a l'expiration de son keepalive,
 * puis publie son testament « offline », retenu, PAR-DESSUS le « online » que la nouvelle session
 * vient de publier : le boitier connecte parait hors ligne (constate le 2026-11-13 sur le cloud et
 * sur HA). Chaque client s'abonne donc a sa propre presence et republie « online » s'il y lit
 * « offline » alors qu'il est connecte ; le battement la republie aussi, en filet. */
#define PRESENCE_ONLINE  "online"
#define PRESENCE_OFFLINE "offline"
/* Cloud coupe SUR le boitier (interface locale : interrupteur ou oubli) : annonce au portail avant de
 * partir, pour qu'il dise « cloud desactive sur le boitier » et non une panne (docs/CLOUD.md). */
#define PRESENCE_DISABLED "disabled"
/* oublie sur le boitier (certificat efface) : le portail le retire du compte au lieu de le griser */
#define PRESENCE_FORGOTTEN "forgotten"
static bool is_own_offline(const char *topic, int tlen, const char *data, int dlen, const char *own) {
    return own[0] && tlen == (int)strlen(own) && !strncmp(topic, own, (size_t)tlen)
        && dlen == (int)strlen(PRESENCE_OFFLINE) && !strncmp(data, PRESENCE_OFFLINE, (size_t)dlen);
}

void mqtt_pub_presence(void) {
    outbox_send(&s_out_local, s_avail_topic, PRESENCE_ONLINE, 1, 1);
    outbox_send(&s_out_cloud, s_cloud_avail, PRESENCE_ONLINE, 1, 1);
}

/* ── Abonnements, declares une fois : les commandes communes aux deux connexions, puis celles d'une seule. Le
 * sujet complet = prefixe de la connexion (TOPIC_BASE "/" en local, "openprofalux/{device_id}/" sur le cloud) +
 * ces suffixes. Envoyes regroupes, en deux ou trois paquets SUBSCRIBE (mqtt_subs.h). ── */
static const char *const SUBS_COMMON[] = {
    "cover/+/set", "cover/+/set_position",
    "cover/+/config",                                   /* reglages (etalonnage, portail) */
    "listen/#",                                         /* ecoute permanente : commande et restauration au boot */
    "ota/pull", "update/install",                       /* entite update HA, portail */
    "ota/rollback",                                     /* retour a la version precedente */
    "remote/+/set", "remote/+/config",                  /* telecommandes : supprimer, ignorer, renommer */
    "ignored/+/set",                                    /* telecommandes ignorees : reaccepter */
    SCHED_TOPIC_SET,                                    /* horaires : la liste entiere */
    SCHED_TOPIC_PRESENCE_SET,                           /* horaires : simulation de presence */
    SCHED_TOPIC_PROGRAM "+" SCHED_PROGRAM_SET_SUFFIX,   /* horaires : un programme */
};
/* Synchro entre cartes, par le broker local seul. PAS d'abonnement a frames/log/# : le ring est deja persiste en
 * SPIFFS (load_ring au boot). S'y abonner = l'ESP s'auto-inonde de ses propres trames retenues (jeu qui grossit
 * sans fin) au boot -> la tache MQTT traite ce flot en prenant le LOCK pendant que la discovery publie sous le
 * LOCK -> DEADLOCK au demarrage. */
static const char *const SUBS_LOCAL_ONLY[] = {
    "counter/#", "busy/#", "motion/#",
    "+/click/+/set",   /* ordres d'une carte Click ; ceux d'un autre boitier s'ecartent a la reception (oic_service.h) */
};
#define SUBS_LOCAL_ONLY_N ((int)(sizeof(SUBS_LOCAL_ONLY) / sizeof(SUBS_LOCAL_ONLY[0])))
/* Portail seul : sauvegarde, retrait du compte, nom du boitier. */
static const char *const SUBS_CLOUD_ONLY[] = { "backup/get", "cloud/forget", "cloud/name" };
#define SUBS_CLOUD_ONLY_N ((int)(sizeof(SUBS_CLOUD_ONLY) / sizeof(SUBS_CLOUD_ONLY[0])))
#define SUBS_COMMON_N ((int)(sizeof(SUBS_COMMON) / sizeof(SUBS_COMMON[0])))
#define SUBS_ONLY_MAX (SUBS_LOCAL_ONLY_N > SUBS_CLOUD_ONLY_N ? SUBS_LOCAL_ONLY_N : SUBS_CLOUD_ONLY_N)
#define SUBS_MAX (1 + SUBS_COMMON_N + SUBS_ONLY_MAX)   /* presence + communs + ceux d'une connexion */

/* Abonne le client a sa presence (own, relatif au prefixe), aux commandes communes et aux siennes, par paquets
 * regroupes. Appele depuis la tache du client (evenement CONNECTED) : le paquet se compose sur sa pile. */
static void subscribe_all(esp_mqtt_client_handle_t c, const char *prefix, const char *own,
                          const char *const *only, int only_n) {
    const char *all[SUBS_MAX];
    int n = 0;
    all[n++] = own;
    for (int i = 0; i < SUBS_COMMON_N; i++) all[n++] = SUBS_COMMON[i];
    for (int i = 0; i < only_n && n < SUBS_MAX; i++) all[n++] = only[i];
    char buf[MQTT_SUB_PACKET_MAX];
    const char *names[MQTT_SUB_BATCH_MAX];
    esp_mqtt_topic_t list[MQTT_SUB_BATCH_MAX];
    for (int i = 0; i < n;) {
        int k = 0, next = mqtt_sub_pack(prefix, all, n, i, buf, sizeof(buf), names, MQTT_SUB_BATCH_MAX, &k);
        if (next < 0) { ESP_LOGE(TAG, "abonnement %s%s trop long : ignore", prefix, all[i]); i++; continue; }
        for (int j = 0; j < k; j++) list[j] = (esp_mqtt_topic_t){ .filter = names[j], .qos = 1 };
        if (esp_mqtt_client_subscribe_multiple(c, list, k) < 0)
            ESP_LOGE(TAG, "abonnements %s... (%d) non envoyes", names[0], k);
        i = next;
    }
}

static void mqtt_event_cb(void *arg, esp_event_base_t base, int32_t id, void *event_data) {
    (void)arg; (void)base;
    esp_mqtt_event_handle_t evt = event_data;
    if (mqtt_event_proves_network(evt->event_id)) wifi_bridge_note_traffic();
    switch (evt->event_id) {
        case MQTT_EVENT_BEFORE_CONNECT:
            memstage("L-avant-connexion");
            memprobe("local-avant-connexion");
            if (s_local_tls) turn_take(&s_turn_local);
            break;
        case MQTT_EVENT_CONNECTED:
            turn_give(&s_turn_local);
            memstage("L-connecte");
            memprobe("local-connecte");
            ESP_LOGI(TAG, "Connected to broker");
            s_connected = true;
            s_retry_ms = MQTT_RETRY_MIN_MS;
            esp_mqtt_client_publish(s_mqtt, s_avail_topic, PRESENCE_ONLINE, 0, 1, 1);   /* disponibilite HA */
            /* abonnements regroupes (mqtt_subs.h) : sa propre presence (testament d'une ancienne session, voir
             * Presence), puis les commandes communes au cloud, puis la synchro entre cartes */
            subscribe_all(s_mqtt, TOPIC_BASE "/", s_avail_topic + strlen(TOPIC_BASE "/"), SUBS_LOCAL_ONLY, SUBS_LOCAL_ONLY_N);
            memstage("L-abonnements");
            mqtt_pub_system_status();
            publish_log("info", "MQTT connected");
            if (s_hdl.on_connected) s_hdl.on_connected();   /* -> publie la decouverte HA (vraie connexion) */
            memstage("L-fin-rappel");
            break;
        case MQTT_EVENT_DISCONNECTED:
            memstage("L-deconnecte");
            turn_give(&s_turn_local);
            s_connected = false;
            mqtt_rx_release(&s_rx_local);   /* un message coupe par la deconnexion ne s'achevera pas : rend sa memoire */
            if (s_retry_timer) {
                ESP_LOGW(TAG, "MQTT deconnecte : nouvel essai dans %u s", (unsigned)(s_retry_ms / 1000));
                esp_timer_stop(s_retry_timer);
                esp_timer_start_once(s_retry_timer, (uint64_t)s_retry_ms * 1000);
                s_retry_ms = s_retry_ms * 2 > MQTT_RETRY_MAX_MS ? MQTT_RETRY_MAX_MS : s_retry_ms * 2;
            } else {
                ESP_LOGW(TAG, "MQTT disconnected");
            }
            if (s_hdl.on_disconnected) s_hdl.on_disconnected();
            break;
        case MQTT_EVENT_DATA:
            if (is_own_offline(evt->topic, evt->topic_len, evt->data, evt->data_len, s_avail_topic)) {
                ESP_LOGW(TAG, "presence locale ecrasee par un ancien testament : republiee");
                esp_mqtt_client_publish(s_mqtt, s_avail_topic, PRESENCE_ONLINE, 0, 1, 1);
                break;
            }
            /* Un ordre pour la carte Click. Jamais un ordre RETENU : un relais ne doit pas se fermer tout seul parce que
             * le boitier redemarre. */
            if (!evt->retain && evt->total_data_len == evt->data_len && oic_service_message(evt->topic, evt->topic_len, evt->data, evt->data_len)) break;
            s_rx_retained = evt->retain;
            /* un message en morceaux (plus grand que le tampon d'esp-mqtt) est reassemble avant d'etre traite */
            switch (mqtt_rx_feed(&s_rx_local, evt->topic, evt->topic_len, evt->data, evt->data_len,
                                 evt->current_data_offset, evt->total_data_len, MQTT_RX_MAX)) {
            case MQTT_RX_PASS: handle_incoming(evt->topic, evt->topic_len, evt->data, evt->data_len); break;
            case MQTT_RX_DONE:
                handle_incoming(s_rx_local.topic, (int)strlen(s_rx_local.topic), s_rx_local.buf, s_rx_local.total);
                mqtt_rx_release(&s_rx_local);
                break;
            case MQTT_RX_DROP: ESP_LOGW(TAG, "message en morceaux ignore (plus de %d o, ou incomplet)", MQTT_RX_MAX); break;
            case MQTT_RX_WAIT: break;
            }
            break;
        case MQTT_EVENT_ERROR:
            turn_give(&s_turn_local);
            /* Sur un echec de transport/TLS, on remonte la cause exacte du handshake :
             * esp_tls_cert_verify_flags (certificat refuse) et esp_tls_stack_err (mbedTLS). */
            if (evt->error_handle && evt->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT)
                ESP_LOGE(TAG, "MQTT erreur transport/TLS : tls_stack=0x%x cert_flags=0x%08x sock_errno=%d",
                         (unsigned)evt->error_handle->esp_tls_stack_err,
                         (unsigned)evt->error_handle->esp_tls_cert_verify_flags,
                         evt->error_handle->esp_transport_sock_errno);
            else
                ESP_LOGE(TAG, "MQTT error");
            break;
        default: break;
    }
}

/* ── Certificats TLS en NVS (namespace "mqtt_tls") ──
 * La config MQTT (URI, user, mot de passe) vit deja en NVS ; les certificats l'y rejoignent,
 * sans nouvelle partition, donc compatible OTA. Stockes en blob AVEC le \0 final (esp-mqtt
 * exige un PEM termine par \0). Plafond par certificat (MQTT_CERT_MAX) pour ne pas noyer la
 * config des volets dans la nvs de 16 Ko : au-dela, l'ecriture est refusee proprement. */
#define MQTT_TLS_NS   "mqtt_tls"
#define MQTT_CERT_MAX 2048          /* octets max par certificat PEM, \0 compris */

static const char *cert_key(const char *which) {
    if (!strcmp(which, "ca"))   return "ca";
    if (!strcmp(which, "cert")) return "cert";
    if (!strcmp(which, "key"))  return "key";
    if (!strcmp(which, "cloud_ca"))   return "cloud_ca";
    if (!strcmp(which, "cloud_cert")) return "cloud_cert";
    if (!strcmp(which, "cloud_key"))  return "cloud_key";
    return NULL;
}
/* Lit un certificat PEM sur le tas, termine par \0 (exige par esp-mqtt). NULL si absent,
 * vide ou erreur : l'appelant retombe alors sur le bundle (CA) ou coupe le TLS mutuel. */
static char *read_cert_nvs(const char *which) {
    const char *key = cert_key(which);
    if (!key) return NULL;
    nvs_handle_t h;
    if (nvs_open(MQTT_TLS_NS, NVS_READONLY, &h) != ESP_OK) return NULL;
    size_t n = 0;
    char *buf = NULL;
    if (nvs_get_blob(h, key, NULL, &n) == ESP_OK && n > 1 && n <= MQTT_CERT_MAX) {
        buf = malloc(n);
        if (buf && nvs_get_blob(h, key, buf, &n) != ESP_OK) { free(buf); buf = NULL; }
    }
    nvs_close(h);
    if (buf) buf[n - 1] = 0;   /* garantit le \0 final */
    return buf;
}
int mqtt_cert_load(const char *which, char **pem) {
    *pem = NULL;
    const char *key = cert_key(which);
    if (!key) return -1;
    nvs_handle_t h;
    esp_err_t e = nvs_open(MQTT_TLS_NS, NVS_READONLY, &h);
    if (e == ESP_ERR_NVS_NOT_FOUND) return 1;   /* espace jamais cree : rien d'enregistre */
    if (e != ESP_OK) return -1;
    size_t n = 0;
    e = nvs_get_blob(h, key, NULL, &n);
    int r = -1;
    if (e == ESP_ERR_NVS_NOT_FOUND || (e == ESP_OK && n <= 1)) r = 1;
    else if (e == ESP_OK && n <= MQTT_CERT_MAX && (*pem = malloc(n)) != NULL) {
        if (nvs_get_blob(h, key, *pem, &n) == ESP_OK) { (*pem)[n - 1] = 0; r = 0; }
        else { free(*pem); *pem = NULL; }
    }
    nvs_close(h);
    return r;
}

const char *const MQTT_LOCAL_CERT_SLOT[MQTT_LOCAL_CERT_SLOTS] = { "ca", "cert", "key" };
void mqtt_local_certs_drop_if_unused(const char *uri) {
    if (mqtt_uri_is_tls(uri)) return;
    for (int i = 0; i < MQTT_LOCAL_CERT_SLOTS; i++) {
        if (!mqtt_cert_len(MQTT_LOCAL_CERT_SLOT[i])) continue;
        mqtt_cert_write(MQTT_LOCAL_CERT_SLOT[i], "");
        ESP_LOGI(TAG, "MQTT local sans TLS : certificat %s efface de la NVS", MQTT_LOCAL_CERT_SLOT[i]);
    }
}
int mqtt_cert_write(const char *which, const char *pem) {
    const char *key = cert_key(which);
    if (!key) return -1;
    size_t len = pem ? strlen(pem) : 0;
    nvs_handle_t h;
    if (nvs_open(MQTT_TLS_NS, NVS_READWRITE, &h) != ESP_OK) return -1;
    esp_err_t e;
    if (len == 0) {                                   /* vide = efface le certificat */
        e = nvs_erase_key(h, key);
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;   /* deja absent = OK */
    } else if (len + 1 > MQTT_CERT_MAX) {             /* trop gros : refuse */
        nvs_close(h);
        return -2;
    } else {
        e = nvs_set_blob(h, key, pem, len + 1);       /* stocke le PEM avec son \0 */
    }
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK ? 0 : -1;
}
size_t mqtt_cert_len(const char *which) {
    const char *key = cert_key(which);
    if (!key) return 0;
    nvs_handle_t h;
    if (nvs_open(MQTT_TLS_NS, NVS_READONLY, &h) != ESP_OK) return 0;
    size_t n = 0;
    if (nvs_get_blob(h, key, NULL, &n) != ESP_OK) n = 0;
    nvs_close(h);
    return n > 1 ? n - 1 : 0;   /* longueur du PEM sans le \0 */
}
/* Libere les certificats charges (au stop ou avant un rechargement). */
static void free_tls_certs(void) {
    free(s_tls_ca);   s_tls_ca   = NULL;
    free(s_tls_cert); s_tls_cert = NULL;
    free(s_tls_key);  s_tls_key  = NULL;
}

/* Mapping des topics cloud (prefixe device_id = isolation ACL) : unite PURE cloud_topic.h/.c,
 * testee sur PC (firmware/test/cloud-topic). */
#include "cloud_topic.h"
/* Publie aussi sur le cloud si actif, avec le topic réécrit. Ne touche jamais le client local. */
static int cloud_pub(const char *local_topic, const char *payload, int qos, int retain) {
    if (!s_mqtt_cloud) return MQTT_PUB_OFFLINE;
    char ct[MQTT_TOPIC_MAX];
    if (!cloud_topic_from_local(local_topic, s_cloud_id, s_cloud_base, ct, sizeof(ct))) return MQTT_PUB_OFFLINE;   /* reste local */
    return outbox_send(&s_out_cloud, ct, payload, qos, retain);
}

#if CONFIG_HEAP_TRACING_STANDALONE
#include <esp_heap_caps.h>
#include "shutters.h"
/* Build de diagnostic : compteurs releves au plus bas de chaque etape (memstage), lus sans verrou : files d'envoi
 * (octets, messages) locale puis cloud, file differee des volets (octets), reserve TLS libre, plus grand bloc. */
static void diag_ctx(uint32_t c[MEMPROBE_CTX_N]) {
    tls_pool_stats_t tp; tls_pool_stats(&tp);
    c[0] = (uint32_t)s_out_local.bytes; c[1] = (uint32_t)s_out_local.count;
    c[2] = (uint32_t)s_out_cloud.bytes; c[3] = (uint32_t)s_out_cloud.count;
    c[4] = shutters_pub_bytes(); c[5] = tp.free_now;
    c[6] = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
}
/* Taille de la file d'esp-mqtt d'une connexion, -1 si absente : le client ne peut pas etre detruit pendant la
 * lecture (o->use, comme outbox_drained), l'arret du cloud pouvant courir en meme temps (tache mqtt_cloud_ctl). */
static int diag_client_outbox(outbox_t *o) {
    if (!o->use) return -1;
    xSemaphoreTake(o->use, portMAX_DELAY);
    esp_mqtt_client_handle_t c = *o->client;
    int n = c ? esp_mqtt_client_get_outbox_size(c) : -1;
    xSemaphoreGive(o->use);
    return n;
}
void mqtt_diag_outbox_log(void) {
    ESP_LOGW(TAG, "MEMOUTBOX esp-mqtt local=%d cloud=%d file local=%u cloud=%u",
             diag_client_outbox(&s_out_local), diag_client_outbox(&s_out_cloud),
             (unsigned)s_out_local.bytes, (unsigned)s_out_cloud.bytes);
}
#else
void mqtt_diag_outbox_log(void) {}
#endif
int mqtt_bridge_start(const char *broker_uri, const char *client_id, const char *user, const char *pass) {
#if CONFIG_HEAP_TRACING_STANDALONE
    memprobe_set_ctx(diag_ctx);
#endif
    strncpy(s_client_id, client_id, sizeof(s_client_id) - 1);
    snprintf(s_avail_topic, sizeof(s_avail_topic), TOPIC_BASE "/%s/status", client_id);
    /* Le client MQTT exige une URI avec schema (mqtt://host[:port]). Si l'utilisateur a saisi
     * une IP nue, on prefixe mqtt:// automatiquement (sinon "Error parse uri" -> jamais connecte). */
    if (broker_uri && *broker_uri && !strstr(broker_uri, "://"))
        snprintf(s_uri, sizeof(s_uri), "mqtt://%s", broker_uri);
    else
        snprintf(s_uri, sizeof(s_uri), "%s", broker_uri ? broker_uri : "");
    esp_mqtt_client_config_t cfg = {
        .task.stack_size = MQTT_TASK_STACK,
        .outbox.limit = OUTBOX_BUDGET,   /* file interne d'esp-mqtt (QoS 1 en attente d'accuse) bornee aussi */
        .broker.address.uri = s_uri,
        .credentials.client_id = client_id,
        .credentials.username = user,
        .credentials.authentication.password = pass,
        /* Last Will : le broker publie "offline" (retain) si le boitier tombe sans se
         * deconnecter proprement -> HA grise les entites. On republie "online" a la connexion. */
        .session.last_will.topic = s_avail_topic,
        .session.last_will.msg = PRESENCE_OFFLINE,
        .session.last_will.msg_len = sizeof(PRESENCE_OFFLINE) - 1,
        .session.last_will.qos = 1,
        .session.last_will.retain = 1,
    };
    /* Reconnexion espacee (voir retry_cb). Sans minuterie, on garde celle d'esp-mqtt. */
    if (!s_retry_timer) {
        const esp_timer_create_args_t ta = { .callback = retry_cb, .name = "mqtt_retry" };
        if (esp_timer_create(&ta, &s_retry_timer) != ESP_OK) s_retry_timer = NULL;
    }
    s_retry_ms = MQTT_RETRY_MIN_MS;
    s_connected = false;
    cfg.network.disable_auto_reconnect = s_retry_timer != NULL;
    /* TLS (mqtts://) : on verifie le broker et, si fournis, on presente un certificat
     * client (TLS mutuel). Les PEM vivent en NVS, charges ici sur le tas et gardes
     * vivants jusqu'au stop (esp-mqtt peut les referencer apres l'init). */
    free_tls_certs();
    s_local_tls = mqtt_uri_is_tls(s_uri);
    if (s_local_tls) {
        s_tls_ca   = read_cert_nvs("ca");
        s_tls_cert = read_cert_nvs("cert");
        s_tls_key  = read_cert_nvs("key");
        if (s_tls_ca) cfg.broker.verification.certificate = s_tls_ca;          /* autorite du broker */
        else          cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;  /* broker public */
        /* On ne leve le controle du nom (CN) que pour un broker en IP ET avec un CA prive
         * fourni : l'utilisateur maitrise alors l'emission, le risque se limite a ses propres
         * certificats. Avec le bundle public on garde le controle : il echoue sur une IP (aucun
         * CA public n'emet pour une IP privee), et c'est voulu, sinon n'importe quel certificat
         * public usurperait le broker. */
        bool skip_cn = mqtt_tls_skip_cn(s_uri, s_tls_ca != NULL);
        cfg.broker.verification.skip_cert_common_name_check = skip_cn;
        if (s_tls_cert && s_tls_key) {   /* TLS mutuel : certificat + cle du client */
            cfg.credentials.authentication.certificate = s_tls_cert;
            cfg.credentials.authentication.key         = s_tls_key;
        }
        ESP_LOGI(TAG, "TLS actif : CA=%s, cert client=%s, skip_cn=%d",
                 s_tls_ca ? "fourni" : "bundle", (s_tls_cert && s_tls_key) ? "oui" : "non",
                 (int)skip_cn);
    }
    s_mqtt = esp_mqtt_client_init(&cfg);
    esp_mqtt_client_register_event(s_mqtt, ESP_EVENT_ANY_ID, mqtt_event_cb, NULL);
    outbox_open(&s_out_local);
    esp_mqtt_client_start(s_mqtt);
    ESP_LOGI(TAG, "MQTT started, broker=%s", broker_uri);
    return 0;
}

void mqtt_bridge_stop(void) {
    if (s_retry_timer) esp_timer_stop(s_retry_timer);   /* plus de relance d'un client detruit */
    /* retire de sa file AVANT l'arret : une publication en cours se termine, la suivante ne part plus */
    esp_mqtt_client_handle_t c = outbox_detach(&s_out_local);
    if (c) { esp_mqtt_client_stop(c); esp_mqtt_client_destroy(c); }
    mqtt_rx_release(&s_rx_local);   /* client detruit, sa tache aussi : plus aucun morceau ne peut arriver */
    turn_give(&s_turn_local);   /* arrete en pleine attente ou poignee de main */
    free_tls_certs();
}

int mqtt_bridge_set_handlers(const mqtt_handlers_t *h) { s_hdl = *h; return 0; }

int mqtt_pub_state(const char *device, const char *json) {
    char topic[64]; snprintf(topic, sizeof(topic), TOPIC_BASE "/%s/state", device);
    cloud_pub(topic, json, 1, 1);            /* cloud (si actif), topic préfixé device_id */
    return outbox_send(&s_out_local, topic, json, 1, 1);
}

int mqtt_pub_cloud(const char *topic, const char *payload, int qos, int retain) {
    return cloud_pub(topic, payload, qos, retain);
}

/* Publie sur une connexion, DIRECTEMENT (hors file), en QoS 0 : esp-mqtt envoie la charge par morceaux de son
 * tampon depuis le texte, sans copie. Le client ne peut pas etre detruit pendant ce temps (o->use), et la file de
 * la connexion n'est pas touchee. A n'appeler que depuis une tache qui ne tient le verrou d'aucun client. */
static int direct_pub(outbox_t *o, const char *topic, const char *payload) {
    if (!o->use) return MQTT_PUB_OFFLINE;
    xSemaphoreTake(o->use, portMAX_DELAY);
    esp_mqtt_client_handle_t c = *o->client;
    int rc = MQTT_PUB_OFFLINE;
    if (c && *o->connected) rc = esp_mqtt_client_publish(c, topic, payload, 0, 0, 1) < 0 ? MQTT_PUB_LOST : MQTT_PUB_QUEUED;
    xSemaphoreGive(o->use);
    if (rc == MQTT_PUB_LOST) ESP_LOGW(TAG, "%s : message direct perdu (%s)", o->task_name, topic);
    return rc;
}

int mqtt_pub_retained_direct(const char *topic, const char *payload, bool cloud_only) {
    int cloud = MQTT_PUB_OFFLINE;
    char ct[MQTT_TOPIC_MAX];
    if (s_mqtt_cloud && cloud_topic_from_local(topic, s_cloud_id, s_cloud_base, ct, sizeof(ct)))
        cloud = direct_pub(&s_out_cloud, ct, payload);
    int local = cloud_only ? MQTT_PUB_OFFLINE : direct_pub(&s_out_local, topic, payload);
    return cloud == MQTT_PUB_LOST || local == MQTT_PUB_LOST ? MQTT_PUB_LOST : local == MQTT_PUB_QUEUED ? local : cloud;
}

static int64_t s_cloud_connected_at_us = 0;
uint32_t mqtt_cloud_connected_age_ms(void) {
    if (!s_cloud_connected || !s_cloud_connected_at_us) return UINT32_MAX;
    int64_t ms = (esp_timer_get_time() - s_cloud_connected_at_us) / 1000;
    return ms > (int64_t)(UINT32_MAX - 1) ? UINT32_MAX - 1 : (uint32_t)ms;
}

int mqtt_pub_raw(const char *topic, const char *payload, int qos, int retain) {
    int cloud = cloud_pub(topic, payload, qos, retain);  /* cloud (si actif) ; "homeassistant/..." reste local */
    int local = outbox_send(&s_out_local, topic, payload, qos, retain);
    return cloud == MQTT_PUB_LOST ? MQTT_PUB_LOST : local;
}

/* Cause du dernier redemarrage, en mot stable (le portail la traduit) : ce que dit esp_reset_reason. */
static const char *reset_word(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON:  return "poweron";
        case ESP_RST_EXT:      return "external";
        case ESP_RST_SW:       return "software";
        case ESP_RST_PANIC:    return "panic";
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:      return "watchdog";
        case ESP_RST_DEEPSLEEP:return "deepsleep";
        case ESP_RST_BROWNOUT: return "brownout";
        default:               return "unknown";
    }
}

/* Hote:port du broker local, SANS identifiants (mqtt://user:pass@hote:1883 -> hote:1883) : affiche
 * en lecture seule dans le portail. */
static void broker_host(char *out, size_t cap) {
    const char *p = strstr(s_uri, "://");
    p = p ? p + 3 : s_uri;
    const char *at = strrchr(p, '@');
    if (at) p = at + 1;
    strlcpy(out, p, cap);   /* affichage seulement : tronque si trop long, sans consequence */
}

/* Etat systeme publie au portail et a HA : version, cible, memoire, et pour information le reseau
 * (SSID, IP), le broker local et la cause du dernier redemarrage. Le SSID et l'hote viennent de
 * l'utilisateur : echappes pour JSON. */
static void system_status_json(char *buf, size_t len) {
    char ip[20] = "", ssid_js[3 * 33 + 8] = "\"\"", host[96] = "", host_js[3 * 96 + 8] = "\"\"";
    wifi_bridge_get_ip(ip, sizeof(ip));
    wifi_ap_record_t ap;
    if (wifi_bridge_is_connected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) json_string((const char *)ap.ssid, ssid_js, sizeof(ssid_js));
    broker_host(host, sizeof(host));
    json_string(host, host_js, sizeof(host_js));
    snprintf(buf, len, "{\"fw\":\"%s\",\"target\":\"" TARGET_NAME "\",\"free_heap\":%u,"
             "\"ssid\":%s,\"ip\":\"%s\",\"mqtt\":%s,\"reset\":\"%s\"}",
             esp_app_get_description()->version, (unsigned)esp_get_free_heap_size(),
             ssid_js, ip, host_js, reset_word(esp_reset_reason()));
}

/* Etat de la version pour le portail : en essai (pas encore validee), version precedente et retour
 * possible. Sujet a part (system/ota) : update/state est lu par l'entite update de HA, qu'on laisse
 * a son format. */
static void ota_state_json(char *buf, size_t len) {
    ota_rb_info_t rb; ota_rb_info(&rb);
    char prev[3 * 32 + 8] = "\"\"";
    json_string(rb.previous, prev, sizeof(prev));
    snprintf(buf, len, "{\"trial\":%s,\"previous\":%s,\"rollback\":%s}",
             rb.on_trial ? "true" : "false", prev, rb.rb_possible ? "true" : "false");
}

int mqtt_pub_system_status(void) {
    char payload[640];
    ota_state_json(payload, sizeof(payload));
    cloud_pub(TOPIC_BASE "/system/ota", payload, 0, 1);
    outbox_send(&s_out_local, TOPIC_BASE "/system/ota", payload, 1, 1);
    system_status_json(payload, sizeof(payload));
    cloud_pub(TOPIC_BASE "/system/status", payload, 0, 1);
    return outbox_send(&s_out_local, TOPIC_BASE "/system/status", payload, 1, 1);
}

/* Sauvegarde demandee par le portail (backup/get) : la meme que /api/backup, publiee sur backup/data,
 * SUR LE CLOUD SEULEMENT et sans retenue (elle porte les trames de reference des telecommandes : rien
 * ne doit la garder sur un broker ; le portail la remet au navigateur qui l'attend et n'en garde rien).
 * Publication DIRECTE, hors file d'envoi : la file est bornee a OUTBOX_BUDGET (6 Ko) et une sauvegarde
 * de 24 volets n'y entrerait jamais. En QoS 0, esp-mqtt envoie la charge par morceaux depuis le texte,
 * sans copie : la seule memoire en jeu est le texte JSON, comme pour /api/backup. */
#define BACKUP_GET_PATH  TOPIC_BASE "/backup/get"
#define BACKUP_DATA_PATH TOPIC_BASE "/backup/data"
/* Ordre du portail : le boitier a ete retire de son compte. Retenu (un boitier hors ligne le recoit a sa
 * reconnexion) : on l'efface en l'executant. Meme chemin que le plugin (cloud-plugin, UNPAIR). */
#define CLOUD_FORGET_PATH TOPIC_BASE "/cloud/forget"
/* Nom donne au boitier sur le portail (retenu) : affiche dans l'onglet Cloud, pour reconnaitre le boitier. */
#define CLOUD_NAME_PATH   TOPIC_BASE "/cloud/name"
static void cloud_backup_reply(void) {
    if (!s_hdl.export_backup || !s_mqtt_cloud) return;
    char ct[MQTT_TOPIC_MAX];
    if (!cloud_topic_from_local(BACKUP_DATA_PATH, s_cloud_id, s_cloud_base, ct, sizeof(ct))) return;
    char *js = s_hdl.export_backup();
    if (!js) { ESP_LOGW(TAG, "sauvegarde demandee par le portail : memoire insuffisante"); return; }
    int id = esp_mqtt_client_publish(s_mqtt_cloud, ct, js, 0, 0, 0);
    ESP_LOGI(TAG, "sauvegarde envoyee au portail (%u o, %s)", (unsigned)strlen(js), id < 0 ? "echec" : "ok");
    free(js);
}

/* ── Client CLOUD : évènements (LWT + abonnements device-préfixés), démarrage mTLS, arrêt ── */
static void mqtt_cloud_event_cb(void *arg, esp_event_base_t base, int32_t id, void *event_data) {
    (void)arg; (void)base; (void)id;
    esp_mqtt_event_handle_t evt = event_data;
    if (mqtt_event_proves_network(evt->event_id)) wifi_bridge_note_traffic();
    switch (evt->event_id) {
        case MQTT_EVENT_BEFORE_CONNECT:
            memstage("C-avant-connexion");
            memprobe("cloud-avant-connexion");
            turn_take(&s_turn_cloud);
            break;
        case MQTT_EVENT_CONNECTED: {
            turn_give(&s_turn_cloud);
            memstage("C-connecte");
            memprobe("cloud-connecte");
            s_cloud_connected_at_us = esp_timer_get_time();   /* la verification GitHub laisse passer la pointe */
            s_cloud_connected = true;
            esp_mqtt_client_publish(s_mqtt_cloud, s_cloud_avail, PRESENCE_ONLINE, 0, 1, 1);
            /* La version part aussi a la connexion du cloud : sinon elle ne partait qu'a celle du
             * broker local, et un cloud connecte apres lui ne la recevait jamais (vu dans QEMU). */
            { char st[256]; system_status_json(st, sizeof(st)); cloud_pub(TOPIC_BASE "/system/status", st, 0, 1); }
            /* abonnements regroupes (mqtt_subs.h) : presence (testament d'une ancienne session), commandes communes au
             * local, puis celles du portail seul. Le prefixe = le device_id (segment d'isolation de l'ACL). */
            {
                char pre[sizeof(s_cloud_base) + 1];
                snprintf(pre, sizeof(pre), "%s/", s_cloud_base);
                subscribe_all(s_mqtt_cloud, pre, "status", SUBS_CLOUD_ONLY, SUBS_CLOUD_ONLY_N);
            }
            ESP_LOGI(TAG, "cloud connecté, base=%s", s_cloud_base);
            if (s_hdl.on_cloud_connected) s_hdl.on_cloud_connected();   /* -> republie description + etat */
            break;
        }
        case MQTT_EVENT_DISCONNECTED:
            memstage("C-deconnecte");
            turn_give(&s_turn_cloud);
            if (s_cloud_connected) s_cloud_drops++;
            s_cloud_connected = false;
            mqtt_rx_release(&s_rx_cloud);   /* un message coupe par la deconnexion ne s'achevera pas : rend sa memoire */
            break;
        case MQTT_EVENT_DATA: {
            if (is_own_offline(evt->topic, evt->topic_len, evt->data, evt->data_len, s_cloud_avail)) {
                ESP_LOGW(TAG, "presence cloud ecrasee par un ancien testament : republiee");
                esp_mqtt_client_publish(s_mqtt_cloud, s_cloud_avail, PRESENCE_ONLINE, 0, 1, 1);
                break;
            }
            /* comme en local : un message en morceaux est reassemble, puis traite comme un seul */
            const char *ctopic = evt->topic, *cdata = evt->data; int ctlen = evt->topic_len, cdlen = evt->data_len;
            mqtt_rx_rc_t rx = mqtt_rx_feed(&s_rx_cloud, evt->topic, evt->topic_len, evt->data, evt->data_len,
                                           evt->current_data_offset, evt->total_data_len, MQTT_RX_MAX);
            if (rx == MQTT_RX_DROP) { ESP_LOGW(TAG, "cloud : message en morceaux ignore (plus de %d o, ou incomplet)", MQTT_RX_MAX); break; }
            if (rx == MQTT_RX_WAIT) break;
            if (rx == MQTT_RX_DONE) { ctopic = s_rx_cloud.topic; ctlen = (int)strlen(s_rx_cloud.topic); cdata = s_rx_cloud.buf; cdlen = s_rx_cloud.total; }
            char lt[MQTT_TOPIC_MAX];
            bool mapped = local_topic_from_cloud(ctopic, ctlen, s_cloud_base, lt, sizeof(lt));
            if (rx == MQTT_RX_DONE && mapped && strncmp(lt, TOPIC_BASE "/" SCHED_TOPIC_ROOT, strlen(TOPIC_BASE "/" SCHED_TOPIC_ROOT))) {
                /* seuls les horaires ont besoin d'un message long : le reste garde son chemin d'origine, en un morceau */
                mapped = false;
            }
            if (!mapped) { if (rx == MQTT_RX_DONE) mqtt_rx_release(&s_rx_cloud); break; }
            if (rx == MQTT_RX_DONE) {
                handle_incoming(lt, (int)strlen(lt), cdata, cdlen);
                mqtt_rx_release(&s_rx_cloud);
                break;
            }
            /* une demande de sauvegarde retenue sur le broker se rejouerait a chaque connexion : ignoree */
            if (!strcmp(lt, BACKUP_GET_PATH)) { if (!evt->retain) cloud_backup_reply(); break; }
            if (!strcmp(lt, CLOUD_NAME_PATH)) {
                if (evt->data_len <= 0 || evt->data_len >= CLOUD_NAME_MAX) break;
                char nm[CLOUD_NAME_MAX], old[CLOUD_NAME_MAX] = "";
                memcpy(nm, evt->data, (size_t)evt->data_len); nm[evt->data_len] = 0;
                nvs_handle_t h;
                if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) {
                    size_t sz = sizeof old;
                    /* n'ecrit que s'il change : le retenu revient a chaque connexion, la flash s'use */
                    if (nvs_get_str(h, CLOUD_NAME_NVS_KEY, old, &sz) != ESP_OK || strcmp(old, nm)) {
                        nvs_set_str(h, CLOUD_NAME_NVS_KEY, nm); nvs_commit(h);
                        ESP_LOGI(TAG, "nom sur le portail : %s", nm);
                    }
                    nvs_close(h);
                }
                break;
            }
            if (!strcmp(lt, CLOUD_FORGET_PATH)) {
                if (evt->data_len <= 0) break;   /* notre propre effacement du retenu, qui revient */
                ESP_LOGW(TAG, "retire du compte sur le portail : le cloud s'oublie");
                char ct[128]; snprintf(ct, sizeof(ct), "%s/cloud/forget", s_cloud_base);
                esp_mqtt_client_publish(s_mqtt_cloud, ct, "", 0, 1, 1);   /* efface l'ordre retenu (part avant l'annonce) */
                mqtt_cloud_forget_all();
                break;
            }
            handle_incoming(lt, (int)strlen(lt), evt->data, evt->data_len);
            break;
        }
        case MQTT_EVENT_ERROR:
            turn_give(&s_turn_cloud);
            memprobe("cloud-erreur");
            s_cloud_errors++;
            if (evt->error_handle && evt->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT)
                ESP_LOGE(TAG, "cloud TLS : tls_stack=0x%x cert_flags=0x%08x",
                         (unsigned)evt->error_handle->esp_tls_stack_err,
                         (unsigned)evt->error_handle->esp_tls_cert_verify_flags);
            else
                ESP_LOGE(TAG, "cloud MQTT error");
            break;
        default: break;
    }
}

void mqtt_cloud_forget_all(void) {
    mqtt_cloud_request_forget();   /* le client garde ses certificats en memoire : les effacer ici ne le gene pas */
    mqtt_cert_write("cloud_ca", ""); mqtt_cert_write("cloud_cert", ""); mqtt_cert_write("cloud_key", "");
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "cloud_uri"); nvs_erase_key(h, "cloud_dev"); nvs_erase_key(h, "cloud_on");
        nvs_erase_key(h, CLOUD_NAME_NVS_KEY);
        nvs_commit(h); nvs_close(h);
    }
}

void mqtt_cloud_stop(void) {
    /* retire de sa file AVANT l'arret : une publication en cours se termine, la suivante ne part plus */
    esp_mqtt_client_handle_t c = outbox_detach(&s_out_cloud);
    if (c) { esp_mqtt_client_stop(c); esp_mqtt_client_destroy(c); }
    mqtt_rx_release(&s_rx_cloud);   /* client detruit, sa tache aussi : plus aucun morceau ne peut arriver */
    turn_give(&s_turn_cloud);   /* arrete en pleine attente ou poignee de main */
    free(s_cloud_ca);   s_cloud_ca   = NULL;
    free(s_cloud_cert); s_cloud_cert = NULL;
    free(s_cloud_key);  s_cloud_key  = NULL;
    s_cloud_connected = false;
}

/* ── Demarrer ou arreter le cloud HORS du serveur web ──
 * esp_mqtt_client_stop attend la fin de la tache du client ; appele depuis un gestionnaire HTTP,
 * il figeait le serveur web (constate le 2026-11-13 avec POST /api/cloud/toggle). Le serveur web
 * depose la demande ici et repond tout de suite ; une tache dediee l'execute. */
typedef enum { CLOUD_CTL_START, CLOUD_CTL_STOP, CLOUD_CTL_FORGET, CLOUD_CTL_PAUSE } cloud_ctl_op_t;
typedef struct { cloud_ctl_op_t op; char uri[160]; char dev[40]; } cloud_ctl_t;
#define CLOUD_CTL_DEPTH 4
#define CLOUD_CTL_STACK 4096   /* demarrage : lecture des certificats et configuration TLS */
static QueueHandle_t s_cloud_ctl_q = NULL;
static volatile bool s_cloud_restarting = false;   /* reprise demandee apres une pause, pas encore executee */

/* Annonce « disabled » (retenue, QoS 1), puis deconnexion PROPRE : un DISCONNECT annule le testament
 * « offline », qui sinon ecraserait l'annonce. Le delai laisse partir les deux paquets avant l'arret du
 * client (esp_mqtt_client_stop ferme la socket sans attendre). Sans connexion, rien a annoncer : le
 * portail voit deja le boitier hors ligne. */
#define CLOUD_BYE_MS 500
static void cloud_announce_leave(const char *presence) {
    if (!s_mqtt_cloud || !s_cloud_connected) return;
    esp_mqtt_client_publish(s_mqtt_cloud, s_cloud_avail, presence, 0, 1, 1);
    esp_mqtt_client_disconnect(s_mqtt_cloud);
    vTaskDelay(pdMS_TO_TICKS(CLOUD_BYE_MS));
    ESP_LOGI(TAG, "cloud coupe sur le boitier : annonce « %s » au portail", presence);
}

/* La file arrive en ARGUMENT, pas par s_cloud_ctl_q : la tache demarre des sa creation, sur l'autre
 * coeur, avant que cloud_ctl_post ait range la file dans la variable. Elle attendait alors une file
 * nulle, et l'assertion de FreeRTOS faisait planter le boitier a la premiere coupure du cloud
 * (trace capturee le 2026-11-15 sur l'ATOM : xQueueReceive <- cloud_ctl_task). */
static void cloud_ctl_task(void *arg) {
    QueueHandle_t q = (QueueHandle_t)arg;
    cloud_ctl_t c;
    for (;;) {
        if (xQueueReceive(q, &c, portMAX_DELAY) != pdTRUE) continue;
        if (c.op == CLOUD_CTL_START) { mqtt_cloud_start(c.uri, c.dev); s_cloud_restarting = false; }   /* arrete l'ancien client d'abord (sans annonce) */
        else if (c.op == CLOUD_CTL_PAUSE) mqtt_cloud_stop();          /* pause (mise a jour) : ni annonce, ni reglage touche */
        else {   /* coupe voulue : le portail le sait (desactive : grise ; oublie : retire du compte) */
            cloud_announce_leave(c.op == CLOUD_CTL_FORGET ? PRESENCE_FORGOTTEN : PRESENCE_DISABLED);
            mqtt_cloud_stop();
        }
    }
}

static bool cloud_ctl_post(const cloud_ctl_t *c) {
    if (!s_cloud_ctl_q) {
        QueueHandle_t q = xQueueCreate(CLOUD_CTL_DEPTH, sizeof(cloud_ctl_t));
        if (!q) return false;
        if (xTaskCreate(cloud_ctl_task, "mqtt_cloud_ctl", CLOUD_CTL_STACK, q, OUTBOX_PRIO, NULL) != pdPASS) {
            vQueueDelete(q); return false;
        }
        s_cloud_ctl_q = q;
    }
    return xQueueSend(s_cloud_ctl_q, c, 0) == pdTRUE;
}

bool mqtt_cloud_request_start(const char *cloud_uri, const char *device_id) {
    if (!cloud_uri || !*cloud_uri || !device_id || !*device_id) return false;
    cloud_ctl_t c = { .op = CLOUD_CTL_START };
    strlcpy(c.uri, cloud_uri, sizeof(c.uri));
    strlcpy(c.dev, device_id, sizeof(c.dev));
    return cloud_ctl_post(&c);
}

bool mqtt_cloud_request_stop(void) {
    cloud_ctl_t c = { .op = CLOUD_CTL_STOP };
    return cloud_ctl_post(&c);
}

bool mqtt_cloud_request_forget(void) {
    cloud_ctl_t c = { .op = CLOUD_CTL_FORGET };
    return cloud_ctl_post(&c);
}

/* ── Pause du cloud pendant une mise a jour ──
 * Mesure du 2026-11-16 sur l'ATOM : avec le cloud actif, la memoire descendait jusqu'a 16 o et l'envoi
 * de l'image s'interrompait (420 Ko, puis 31 Ko, puis 1,15 Mo sur 1,3 Mo). La liaison TLS du cloud
 * libere ~25 Ko : on la met en pause le temps de la mise a jour. Rien n'est enregistre (le cloud reste
 * « active ») et rien n'est annonce : apres le redemarrage il repart seul ; si la mise a jour echoue,
 * mqtt_cloud_resume le relance aussitot. */
#define CLOUD_PAUSE_WAIT_MS 3000   /* arret du client : la tache se termine, la memoire revient */
#define CLOUD_PAUSE_STEP_MS 100
static cloud_hold_t s_cloud_hold;            /* sous s_cloud_hold_mux */
static portMUX_TYPE s_cloud_hold_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_pause_uri[160], s_pause_dev[40];

static bool cloud_hold_leave(void) {
    portENTER_CRITICAL(&s_cloud_hold_mux);
    const bool last = cloud_hold_give(&s_cloud_hold);
    portEXIT_CRITICAL(&s_cloud_hold_mux);
    return last;
}

bool mqtt_cloud_pause(void) {
    portENTER_CRITICAL(&s_cloud_hold_mux);
    /* Rien a tenir : pas de cloud, ni en marche, ni en pause, ni en train de reprendre. */
    const bool wanted = s_mqtt_cloud || s_cloud_restarting || cloud_hold_active(&s_cloud_hold);
    const bool first = wanted && cloud_hold_take(&s_cloud_hold);
    portEXIT_CRITICAL(&s_cloud_hold_mux);
    if (!wanted) return false;
    if (first) {
        strlcpy(s_pause_uri, s_curi_saved, sizeof(s_pause_uri));
        strlcpy(s_pause_dev, s_cloud_id, sizeof(s_pause_dev));
        cloud_ctl_t c = { .op = CLOUD_CTL_PAUSE };
        if (!cloud_ctl_post(&c)) { cloud_hold_leave(); return false; }
    }
    /* Le second attend aussi : la memoire n'est rendue qu'une fois le client arrete. */
    for (int t = 0; (s_mqtt_cloud || s_cloud_restarting) && t < CLOUD_PAUSE_WAIT_MS; t += CLOUD_PAUSE_STEP_MS) vTaskDelay(pdMS_TO_TICKS(CLOUD_PAUSE_STEP_MS));
    if (first) ESP_LOGI(TAG, "cloud en pause, sa memoire sert a un telechargement (%s)", s_mqtt_cloud ? "arret en cours" : "arrete");
    return true;
}

void mqtt_cloud_resume(void) {
    if (!cloud_hold_leave()) return;
    ESP_LOGI(TAG, "le cloud reprend");
    s_cloud_restarting = true;
    if (!mqtt_cloud_request_start(s_pause_uri, s_pause_dev)) s_cloud_restarting = false;
}

tls_guest_t tls_guest_begin(void) {
    tls_guest_t guest = { .turn = tls_turn_take(TLS_TURN_WAIT_MS) };
    guest.paused = mqtt_cloud_pause();   /* false : pas de cloud, rien a relancer */
    return guest;
}
void tls_guest_end(tls_guest_t guest) {
    if (guest.paused) mqtt_cloud_resume();
    if (guest.turn) tls_turn_give();
}


int mqtt_cloud_start(const char *cloud_uri, const char *device_id) {
    if (!cloud_uri || !*cloud_uri || !device_id || !*device_id) return -1;   /* vide => cloud désactivé */
    mqtt_cloud_stop();
    strncpy(s_cloud_id, device_id, sizeof(s_cloud_id) - 1); s_cloud_id[sizeof(s_cloud_id) - 1] = 0;
    snprintf(s_cloud_base,  sizeof(s_cloud_base),  "openprofalux/%s", s_cloud_id);
    snprintf(s_cloud_avail, sizeof(s_cloud_avail), "%s/status", s_cloud_base);
    static char s_curi[160];
    snprintf(s_curi, sizeof(s_curi), "%s", cloud_uri);
    strlcpy(s_curi_saved, cloud_uri, sizeof(s_curi_saved));   /* pour reprendre apres une pause */
    esp_mqtt_client_config_t cfg = {
        .task.stack_size = MQTT_TASK_STACK,
        .outbox.limit = OUTBOX_BUDGET,   /* file interne d'esp-mqtt (QoS 1 en attente d'accuse) bornee aussi */
        .broker.address.uri = s_curi,
        .credentials.client_id = s_cloud_id,
        .session.keepalive = CLOUD_KEEPALIVE_S,
        .session.last_will.topic = s_cloud_avail,
        .session.last_will.msg = PRESENCE_OFFLINE,
        .session.last_will.msg_len = sizeof(PRESENCE_OFFLINE) - 1,
        .session.last_will.qos = 1,
        .session.last_will.retain = 1,
    };
    s_cloud_ca   = read_cert_nvs("cloud_ca");
    s_cloud_cert = read_cert_nvs("cloud_cert");
    s_cloud_key  = read_cert_nvs("cloud_key");
    /* ⚠️ Le broker ISNO exige le TLS mutuel : sans certificat client, chaque tentative finit en
     * « Protocol error », toutes les 16 s, sans fin (vu le 2026-12-01 : 241 essais d'un boitier
     * dont l'appairage n'avait rien pu ecrire). On ne demarre pas, et on le dit. */
    if (!s_cloud_cert || !s_cloud_key) {
        ESP_LOGE(TAG, "cloud non demarre : certificat client absent (appairage a refaire)");
        free(s_cloud_ca); free(s_cloud_cert); free(s_cloud_key);
        s_cloud_ca = s_cloud_cert = s_cloud_key = NULL;
        return -2;
    }
    if (s_cloud_ca) cfg.broker.verification.certificate = s_cloud_ca;         /* CA ISNO privée */
    else            cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    if (s_cloud_cert && s_cloud_key) {                                         /* mTLS : cert client */
        cfg.credentials.authentication.certificate = s_cloud_cert;
        cfg.credentials.authentication.key         = s_cloud_key;
    }
    s_cloud_connected = false;
    s_mqtt_cloud = esp_mqtt_client_init(&cfg);
    esp_mqtt_client_register_event(s_mqtt_cloud, ESP_EVENT_ANY_ID, mqtt_cloud_event_cb, NULL);
    outbox_open(&s_out_cloud);
    esp_mqtt_client_start(s_mqtt_cloud);
    ESP_LOGI(TAG, "cloud MQTT started, uri=%s base=%s mTLS=%s",
             s_curi, s_cloud_base, (s_cloud_cert && s_cloud_key) ? "oui" : "non");
    return 0;
}

bool mqtt_cloud_is_connected(void) { return s_cloud_connected; }

