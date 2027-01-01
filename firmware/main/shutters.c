/*
 * shutters.c : modele cover OpenProfalux (clone/replay + position time-based).
 * Config persistee en NVS, un document JSON par volet (voir cfg_store.h). Le
 * dataset de trames et le ring RF vivent en SPIFFS (shutters_spiffs_label).
 */
#include "shutters.h"
#include "box_state.h"   /* box_note_command, box_note_frame : ce dont le boitier se souvient */
#include "tx_te.h"
#include "cfg_store.h"
#include "cfg_model.h"
#include "click.h"          /* carte Click du mikroBUS : annonces HA */
#include "remote_battery.h"
#include "pfx_enrol.h"
#include "pfx_keys.h"   /* pfx_key_for_serial : predicat "serial = identite 0x067 valide ?" */
#include "virt_counter.h"   /* compteur des telecommandes virtuelles a la restauration */
#include "pos_share.h"      /* position partagee entre boitiers */
#include "esp_mac.h"
#include "io/io_backup.h"  /* identites io dans la sauvegarde */
#include "mqtt_uri.h"
#include "io/io_store.h"   /* io_store_get_profile : destination + charge utile captees, pour la fiche d'un appareil io */
#include "io/io_pair.h"    /* io_man_name : marque (Somfy/Velux) d'un volet io depuis le man_id capte du 0x30 */
#include "sched_task.h"
#include "mdns_name.h"       /* DEVICE_NAME_DEFAULT, DEVICE_LABEL_DEFAULT */
#include "sched_text.h"     /* horaires vers HA et le portail : libelles, topics, commandes */
#include "json_out.h"       /* JSON_OUT_BAD : textes des horaires ecrits au fil de l'eau */
#include "cloud_topic.h"    /* OPF_ROOT, la racine des topics du boitier */
#include "cover_attrs.h"    /* description d'un appareil pour le portail cloud (attrs) */
#include "status_led_target.h"   /* eclat de reception sur la LED d'etat (bleu fixe) */
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "memprobe.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_spiffs.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "cJSON.h"
#include "cc1101.h"
#include "radio.h"
#include "io/io_send.h"
#include "rx_confirm.h"   /* rx_press_newer */
#include "rx_decoders.h"
#include "somfy_rts.h"   /* boutons Somfy par defaut du suivi de position */
#include "esp_random.h"   /* base des appuis CAME (shutters_on_rx_proto) */
#include "somfy_tx.h"
#include "bubendorff_tx.h"
#include "hardware_config.h"
#include "mqtt_bridge.h"
#include "ota.h"
#include "launcher_update.h"
#include "ha_update.h"
#include "esp_app_desc.h"   /* esp_app_get_description()->version = version installee */
#include "esp_wifi.h"
#include "wifi_bridge.h"
#include "esp_netif.h"

#include <esp_heap_caps.h>   /* plus grand bloc libre (shutters_size_from_ram) */
#include <esp_system.h>      /* esp_get_free_heap_size */

static const char *TAG = "shutters";
#define TICK_MS 150
#define SH_HOPS_MAX 1024   /* plafond du set de hops distincts par serial (12 Ko/serial) */
#define SH_HOPS_MIN   32   /* plancher : de quoi reconnaitre une telecommande meme a court de RAM */

/* volet_t et remote_t : definis dans cfg_model.h (modele persistant + serialisation). */
/* proto : decodeur qui a lu la trame (rx_decoder_t, 0 = KeeLoq) ; radio : index de la radio de la
 * carte. Seules les trames KeeLoq se rejouent, s'adoptent et nourrissent les telecommandes. */
typedef struct { uint32_t t; char serial[SH_SERIAL_LEN]; uint8_t button; uint32_t hop; int8_t rssi; uint8_t proto, radio; } rfrec_t;
/* LEGER (pas de bits stockes) : les 66 bits sont RECONSTRUITS a la demande depuis serial+bouton+hop
 * (build_frame_bits) pour le rejeu et l'adoption -> permet un ring de 1000 sans exploser la RAM. */

static volet_t  s_volets[SH_MAX_VOLETS];
static int      s_nvolets = 0;
static remote_t s_remotes[SH_MAX_REMOTES];
static int      s_nremotes = 0;
/* Ring RF et sets de hops : leur taille se DEDUIT de la RAM libre, mesuree quand tout tourne
 * (shutters_size_from_ram, au premier battement). Avant, ring de 1000 fixe (24 Ko) et sets de
 * 1024 hops par telecommande : mesure le 2026-11-13, l'ATOM tombait a 16 o libres au plus bas
 * sous l'usage (cloud + capture permanente), alors qu'une Super a de la marge. */
#define RF_RING_MAX  1000     /* plafond : trames a l'affichage (paginees) ; l'export /api/frames = l'ensemble du dataset */
#define RF_RING_BOOT   64     /* avant le calcul : les trames recues au demarrage seulement */
/* Memoire laissee au reste du firmware quand ring et sets ont pris leur part : pics du serveur web,
 * rafales MQTT, verification GitHub. A valider avec min_heap, publie avec le battement.
 * 16 Ko ne suffisaient pas a la verification GitHub (toutes les 6 h, et au demarrage) : trace figee
 * au creux, 8 demarrages sur 8 le 2026-11-17 sur l'ATOM, cloud actif. Hors reserve TLS, elle tient
 * ~5 Ko (client HTTP, contexte esp_tls) et les tampons Wi-Fi et TCP de la chaine de certificats de
 * GitHub (~10 Ko) : le libre tombait de 12 a 17 Ko a 0,9 a 3 Ko. Tant que la verification passait
 * avant le premier battement (ce calcul), elle trouvait la memoire du ring pas encore prise ; la
 * verification de 6 h, elle, tombait deja sur le plancher. 24 Ko : le pic de GitHub plus ~8 Ko. */
#define WORK_FLOOR_BYTES (24 * 1024)
/* Telecommandes en plus de celles connues au calcul, pour qu'un ajout ait encore sa place. */
#define HOPS_SPARE_REMOTES 2
#define STATUS_RF_SHOW 20     /* nb de trames recentes mises dans /api/status (leger, poll 3 s) ; l'onglet RF pagine via /api/rf */
static rfrec_t *s_rf = NULL;
static int      s_rf_n = 0;            /* taille du ring : RF_RING_BOOT, puis deduite de la RAM */
static bool     s_ring_sized = false;  /* taille calculee, ring recharge depuis la flash */
static uint16_t s_hops_cap = SH_HOPS_MAX;   /* plafond des sets de hops, deduit de la RAM */
static int      s_rfhead = 0;
static SemaphoreHandle_t s_lock;
static char     s_device[32] = "op";   /* nom appareil (prefixe topics HA) */
/* Identifiant de l'appareil HA qui regroupe toutes les entites du boitier (valeur sur le fil, stable). */
#define HA_DEVICE_IDENTIFIER DEVICE_NAME_DEFAULT
/* Nom de l'appareil dans Home Assistant : celui choisi, ou DEVICE_LABEL_DEFAULT pour le nom par defaut. */
static const char *ha_device_label(void) {
    return (!s_device[0] || !strcmp(s_device, DEVICE_NAME_DEFAULT)) ? DEVICE_LABEL_DEFAULT : s_device;
}
static bool     s_mqtt_ready = false;   /* true apres shutters_mqtt_announce() */
static bool     s_log_frames = false;   /* publie toutes les trames captees en MQTT */
static bool     s_mqtt_obey  = true;    /* la carte obeit-elle aux ordres cover MQTT (emission) ? defaut oui */
/* La config persistante, telle que cfg_model.c la lit et l'ecrit. */
static const cfg_model_t s_model = { &s_log_frames, s_remotes, &s_nremotes, s_volets, &s_nvolets };
static bool     s_frames_dirty = false; /* dataset modifie -> a resauvegarder (SPIFFS) */
static bool     s_ring_dirty = false;    /* ring RF modifie -> a resauvegarder (SPIFFS) */
static bool     s_pos_dirty = false;     /* position d'un volet a changer/figer -> sauver la cfg (retenir la position au reboot) */
#define FRAMES_MAX 256                  /* hops distincts persistes (4 Ko, en SPIFFS). Le gros dataset slide s'accumule cote MQTT/HA. */

#define LOCK()   xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)

/* ── Liste des telecommandes (SH_MAX_REMOTES places) ── Appeles sous LOCK. */
static char s_remote_refused[SH_SERIAL_LEN];   /* derniere telecommande refusee, liste pleine ("" = aucune) */

/* Telecommandes IGNOREES (bouton UI) : une trame confirmee ne les enregistre plus. Le suivi
 * de position d'un volet n'en depend pas (il passe par les serials du volet). NVS cfg/rem_ignore,
 * CSV. Appeles sous LOCK, sauf ignore_load (boot). */
#define SH_MAX_IGNORED 32
static char s_ignored[SH_MAX_IGNORED][SH_SERIAL_LEN];
static int  s_nignored = 0;

static bool ignored(const char *shex) {
    for (int i = 0; i < s_nignored; i++) if (!strcmp(s_ignored[i], shex)) return true;
    return false;
}
static void ignore_save(void) {
    char csv[SH_MAX_IGNORED * SH_SERIAL_LEN + 1] = "";
    for (int i = 0; i < s_nignored; i++) {
        if (i) strlcat(csv, ",", sizeof(csv));
        strlcat(csv, s_ignored[i], sizeof(csv));
    }
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "rem_ignore", csv); nvs_commit(h); nvs_close(h);
}
static void ignore_load(void) {
    char csv[SH_MAX_IGNORED * SH_SERIAL_LEN + 1] = ""; size_t sz = sizeof(csv);
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_str(h, "rem_ignore", csv, &sz) != ESP_OK) csv[0] = 0;
    nvs_close(h);
    s_nignored = 0;
    for (char *p = csv, *t; s_nignored < SH_MAX_IGNORED && (t = strsep(&p, ",")); )
        if (*t) strlcpy(s_ignored[s_nignored++], t, SH_SERIAL_LEN);
}

static remote_t *remote_find(const char *shex) {
    for (int i = 0; i < s_nremotes; i++) if (!strcmp(s_remotes[i].serial, shex)) return &s_remotes[i];
    return NULL;
}
/* Trouve ou ajoute (sans nom). Liste pleine : refuse, le journalise et le signale a l'UI
 * (/api/status remote_refused) au lieu de l'ignorer en silence (issue #39, zone 5 perdue). */
static remote_t *remote_add(const char *shex) {
    remote_t *rm = remote_find(shex);
    if (rm) return rm;
    if (s_nremotes >= SH_MAX_REMOTES) {
        if (strcmp(s_remote_refused, shex)) {
            ESP_LOGW(TAG, "liste des telecommandes pleine (%d) : %s non enregistree, supprimez-en une inutile",
                     SH_MAX_REMOTES, shex);
            strlcpy(s_remote_refused, shex, SH_SERIAL_LEN);
        }
        return NULL;
    }
    rm = &s_remotes[s_nremotes++];
    memset(rm, 0, sizeof(*rm));
    strlcpy(rm->serial, shex, SH_SERIAL_LEN);
    return rm;
}
/* Serial (0x%07X) d'une trame stockee : bits[32..59], LSB en tete. "" si trame absente. */
static void bits_serial_hex(const char *bits, char *out) {
    out[0] = 0;
    if ((int)strlen(bits) < 60) return;
    uint32_t ser = 0;
    for (int i = 0; i < 28; i++) if (bits[32 + i] == '1') ser |= (1u << i);
    snprintf(out, SH_SERIAL_LEN, "0x%07X", (unsigned)ser);
}
/* Volet qui utilise cette telecommande (serial de suivi, identite virtuelle, ou commande
 * apprise), NULL si aucun. */
static const char *remote_user(const char *shex) {
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *v = &s_volets[i];
        for (int j = 0; j < v->n_serials; j++) if (!strcmp(v->serials[j], shex)) return v->id;
        if (v->virt) {
            char vx[SH_SERIAL_LEN]; snprintf(vx, sizeof(vx), "0x%07X", (unsigned)v->virt_serial);
            if (!strcmp(vx, shex)) return v->id;
        }
        const char *cmds[3] = { v->up, v->down, v->stop };
        for (int k = 0; k < 3; k++) {
            char cx[SH_SERIAL_LEN]; bits_serial_hex(cmds[k], cx);
            if (cx[0] && !strcmp(cx, shex)) return v->id;
        }
    }
    return NULL;
}
/* Retire la telecommande d'index i (et son jeu de trames). */
static void remote_remove(int i) {
    free(s_remotes[i].hops);
    memmove(&s_remotes[i], &s_remotes[i + 1], (size_t)(s_nremotes - i - 1) * sizeof(remote_t));
    s_nremotes--;
    memset(&s_remotes[s_nremotes], 0, sizeof(remote_t));
    s_remote_refused[0] = 0;   /* une place s'est liberee */
}

/* ── Publication MQTT DIFFEREE (anti-deadlock) ──────────────────────────────
 * REGLE ABSOLUE : ne JAMAIS appeler mqtt_pub_raw sous le LOCK. Un handler MQTT
 * entrant (cover/set, set_position...) reprend ce meme LOCK ; publier sous LOCK
 * peut bloquer (outbox pleine, ou la tache MQTT est justement bloquee) -> attente
 * mutuelle = deadlock (httpd/tick/commandes tous figes). On EMPILE le message sous
 * LOCK (malloc seulement, jamais bloquant) puis on PUBLIE apres le UNLOCK via
 * pub_flush(). Voir aussi shutters_on_rx (meme principe, deja applique). */
typedef struct pubmsg { struct pubmsg *next; int qos, retain; bool cloud_only; char *topic; char *payload; } pubmsg_t;
/* Republication a la connexion du cloud : vers le cloud SEUL (le broker local a deja tout, retenu),
 * et espacee. Mesure du 2026-11-16 sur l'ATOM (build memtrace) : tout publie d'un coup vers les deux
 * brokers, pendant que le cloud deversait ses retenus, la memoire chutait de 14 a 20 Ko en une
 * seconde (tampons Wi-Fi et dechiffrement TLS). Pose sous LOCK par shutters_cloud_resync. */
static bool s_pub_cloud_only = false;
#define CLOUD_RESYNC_GAP_MS 30   /* entre deux messages de la republication : les accuses suivent */
static pubmsg_t *s_pub_head, *s_pub_tail;   /* file simple, touchee UNIQUEMENT sous LOCK */
/* File BORNEE, comme celle de mqtt_bridge.c : un message retenu (etat, attributs, annonce) ne
 * vaut que par sa derniere valeur, il remplace donc celui du meme topic encore en attente ; le
 * reste s'empile dans la limite de PUB_DEFER_BUDGET octets, puis est compte perdu (publie avec
 * le battement). Sans borne, un chemin qui empile sans vider (pub_flush) faisait grossir la
 * liste au rythme du volet ou de l'ecoute RF. */
#define PUB_DEFER_BUDGET 6144
static size_t   s_pub_bytes;
static uint32_t s_pub_dropped;
uint32_t shutters_pub_dropped(void) { return s_pub_dropped; }
uint32_t shutters_pub_bytes(void) { return (uint32_t)s_pub_bytes; }

/* Empile une publication. Appele SOUS LOCK. Copie topic+payload sur le tas. Rend faux si le message est perdu
 * (memoire, budget) : qui doit le voir partir (les horaires) le retente. */
static bool pub_defer(const char *topic, const char *payload, int qos, int retain) {
    if (retain) {
        for (pubmsg_t *e = s_pub_head; e; e = e->next) {
            if (!e->retain || strcmp(e->topic, topic)) continue;
            char *p = strdup(payload);
            if (!p) { s_pub_dropped++; return false; }
            s_pub_bytes = s_pub_bytes - strlen(e->payload) + strlen(p);
            free(e->payload); e->payload = p; e->qos = qos;
            e->cloud_only = e->cloud_only && s_pub_cloud_only;   /* deja voulu en local : reste pour les deux */
            return true;
        }
    }
    size_t need = strlen(topic) + strlen(payload) + 2 + sizeof(pubmsg_t);
    if (s_pub_bytes + need > PUB_DEFER_BUDGET) { s_pub_dropped++; return false; }
    pubmsg_t *m = malloc(sizeof(*m));
    if (!m) { s_pub_dropped++; return false; }
    m->next = NULL; m->qos = qos; m->retain = retain; m->cloud_only = s_pub_cloud_only;
    m->topic = strdup(topic); m->payload = strdup(payload);
    if (!m->topic || !m->payload) { free(m->topic); free(m->payload); free(m); s_pub_dropped++; return false; }
    if (s_pub_tail) s_pub_tail->next = m; else s_pub_head = m;
    s_pub_tail = m;
    s_pub_bytes += need;
    return true;
}

/* Vide la file en publiant HORS LOCK. A appeler APRES chaque UNLOCK qui a empile
 * (jamais en tenant le LOCK : pub_flush reprend le LOCK pour detacher la file). Rend faux si un message s'est
 * perdu en route vers une connexion etablie (MQTT_PUB_LOST : memoire, file pleine) ; une connexion absente n'est
 * pas une perte, elle republie tout a son retour. */
static bool pub_flush(void) {
    if (!s_pub_head) return true;            /* rapide : rien a publier (course benigne) */
    LOCK(); pubmsg_t *m = s_pub_head; s_pub_head = s_pub_tail = NULL; s_pub_bytes = 0; UNLOCK();
    bool delivered = true;
    while (m) {
        pubmsg_t *n = m->next;
        int rc;
        if (m->cloud_only) { rc = mqtt_pub_cloud(m->topic, m->payload, m->qos, m->retain); vTaskDelay(pdMS_TO_TICKS(CLOUD_RESYNC_GAP_MS)); }
        else rc = mqtt_pub_raw(m->topic, m->payload, m->qos, m->retain);
        if (rc == MQTT_PUB_LOST) delivered = false;
        free(m->topic); free(m->payload); free(m);
        m = n;
    }
    return delivered;
}

static void update_io_following(void);
static void update_listening(void);   /* (defini plus bas) : allume le RX si volet appris OU option capture */

static volet_t *find_volet(const char *id) {
    for (int i = 0; i < s_nvolets; i++) if (!strcmp(s_volets[i].id, id)) return &s_volets[i];
    return NULL;
}
/* ZONE : volet appris qui a des suiveurs (voir zone_follow). Une zone n'est
 * jamais suiveuse, et un suiveur n'est jamais une zone : on ne coche que des
 * volets simples. */
static bool is_zone(const volet_t *v) { return !v->central && v->members && *v->members; }
/* Vrai si id figure dans la liste de membres csv. */
static bool in_members(const char *csv, const char *id) {
    char mid[SH_ID_LEN];
    for (const char *p = cfg_members_next(csv, mid); p; p = cfg_members_next(p, mid)) if (!strcmp(mid, id)) return true;
    return false;
}
/* Une zone (ou NULL) dont v est suiveur ; il peut en suivre plusieurs. */
static volet_t *zone_of(const volet_t *v) {
    for (int i = 0; i < s_nvolets; i++) if (is_zone(&s_volets[i]) && in_members(s_volets[i].members, v->id)) return &s_volets[i];
    return NULL;
}
static volet_t *get_or_create(const char *id) {
    volet_t *v = find_volet(id);
    if (v) return v;
    if (s_nvolets >= SH_MAX_VOLETS) return NULL;
    /* Pas de virgule dans un NOUVEAU nom : les membres d'une centrale (et l'ordre
     * d'affichage) sont des listes d'ids separes par des virgules. Coupe en deux,
     * le nom n'y designerait plus le volet, qui ne recevrait jamais les commandes
     * de sa centrale. Un volet existant qui en a une reste utilisable. */
    if (strchr(id, ',')) { ESP_LOGW(TAG, "volet '%s' refuse : virgule dans le nom", id); return NULL; }
    v = &s_volets[s_nvolets++];
    memset(v, 0, sizeof(*v));
    strlcpy(v->id, id, SH_ID_LEN);
    v->position = 50; v->target = -1; v->pub_pos = -1; v->pub_dir = -9; v->orientation = -1;
    v->order = -1;   /* non range : l'UI l'affiche a la fin, dans l'ordre de creation */
    return v;
}

/* nom volet -> slug HA-safe ([a-zA-Z0-9_-]) : espaces/accents interdits dans les topics
 * (decouverte HA ET command/state), sinon commandes/decouverte cassees. */
static void slugify(char *dst, int cap, const char *src) { cover_slug(dst, (size_t)cap, src); }   /* une seule regle : cover_attrs.c */
static volet_t *find_volet_by_slug(const char *slug) {
    char s[SH_ID_LEN];
    for (int i = 0; i < s_nvolets; i++) { slugify(s, sizeof(s), s_volets[i].id); if (!strcmp(s, slug)) return &s_volets[i]; }
    return NULL;
}

/* ── Accesseurs dataset (export des trames captees : hops distincts par telecommande) ── */
int shutters_remote_count(void) { LOCK(); int n = s_nremotes; UNLOCK(); return n; }
int shutters_remote_dump(int i, int from, char *serial, int sser, char *name, int sname, dframe_t *frames, int maxframes) {
    LOCK();
    if (i < 0 || i >= s_nremotes) { UNLOCK(); return -1; }
    strlcpy(serial, s_remotes[i].serial, sser);
    strlcpy(name, s_remotes[i].name, sname);
    int nh = s_remotes[i].nhops, m = nh - from; if (m > maxframes) m = maxframes;
    if (from >= 0 && m > 0 && s_remotes[i].hops) memcpy(frames, s_remotes[i].hops + from, (size_t)m * sizeof(dframe_t));
    UNLOCK();
    return nh < 0 ? 0 : nh;
}

/* ── Persistance JSON <-> NVS ── */
/* La serialisation et le rangement sont dans cfg_model.c / cfg_store.c. Les
 * echecs sont journalises : une NVS pleine faisait autrefois echouer TOUTES les
 * sauvegardes sans le moindre message. */
static esp_err_t save_cfg(void) {
    char key[8] = "";
    update_io_following();   /* un volet ajoute, supprime ou associe change la radio a ecouter */
    esp_err_t e = cfg_model_save(&s_model, key);
    if (e != ESP_OK)
        ESP_LOGE(TAG, "save_cfg ECHEC sur '%s' : %s (%d volets)", key, esp_err_to_name(e), s_nvolets);
    return e;
}
/* Persistance BORNEE du dataset de trames (hops distincts) : survit au reboot, mais
 * plafonnee (FRAMES_MAX). Le GROS dataset (65536) doit vivre cote HA (recorder).
 * Sauvegarde periodique (pas a chaque trame -> menage la flash).
 *
 * En SPIFFS, a cote du ring RF. Il vivait en NVS ("framesv2", jusqu'a 4 Ko) : le plus
 * gros occupant d'une NVS de 16 Ko qui saturait. Donnee NON critique (jeu de trames
 * pour la recherche) : une coupure en pleine ecriture n'en perd au pire que la fin. */
#define FRAMES_FILE "/spiffs/frames.bin"
static void save_frames(void) {
    static uint32_t buf[FRAMES_MAX * 4];   /* records {serial, hop, t, bouton} */
    int n = 0;
    LOCK();
    for (int i = 0; i < s_nremotes && n < FRAMES_MAX; i++) {
        uint32_t ser = (uint32_t)strtoul(s_remotes[i].serial, NULL, 16);
        for (int k = 0; k < s_remotes[i].nhops && n < FRAMES_MAX; k++) {
            dframe_t *d = &s_remotes[i].hops[k];
            buf[n * 4] = ser; buf[n * 4 + 1] = d->hop; buf[n * 4 + 2] = d->t; buf[n * 4 + 3] = d->button; n++;
        }
    }
    s_frames_dirty = false;
    UNLOCK();
    FILE *f = fopen(FRAMES_FILE, "wb");
    if (!f) { ESP_LOGW(TAG, "save_frames: fopen KO"); return; }
    fwrite(buf, 1, (size_t)n * 4 * sizeof(uint32_t), f);
    fclose(f);
}
/* Au boot, apres load_cfg (rattache les hops aux telecommandes). Renvoie true si
 * le dataset est en fichier : son ancienne copie NVS peut alors etre effacee. */
static bool load_frames(void) {
    /* Tampon sur le tas le temps du demarrage, plutot que 4 Ko reserves en permanence
     * pour une lecture faite une fois. Faute de memoire, rien n'est perdu : le dataset
     * reste ou il est, et sa copie NVS n'est pas effacee (on rend false). */
    const size_t cap = FRAMES_MAX * 4 * sizeof(uint32_t);
    uint32_t *buf = malloc(cap);
    if (!buf) { ESP_LOGE(TAG, "load_frames: plus de memoire, dataset laisse en place"); return false; }
    size_t sz = 0;
    /* Fichier, sinon ancienne copie NVS rangee en fichier. La copie NVS n'est
     * effacee (par cfg_store_finish_boot) qu'une fois le fichier en place. */
    bool in_file = cfg_frames_load(FRAMES_FILE, buf, cap, &sz);
    if (sz < 16) { free(buf); return in_file; }
    int n = sz / (4 * sizeof(uint32_t));
    for (int i = 0; i < n; i++) {
        char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07X", (unsigned)buf[i * 4]);
        /* Telecommandes connues seulement : seule une trame confirmee en cree une (issue #39),
         * et une telecommande supprimee ne doit pas revenir par son jeu de trames. */
        remote_t *rm = remote_find(shex);
        if (!rm) continue;
        if (rm->nhops >= rm->caphops && rm->caphops < s_hops_cap) {
            uint16_t nc = rm->caphops ? (uint16_t)(rm->caphops * 2) : 32; if (nc > s_hops_cap) nc = s_hops_cap;
            dframe_t *np = realloc(rm->hops, (size_t)nc * sizeof(dframe_t));
            if (np) { rm->hops = np; rm->caphops = nc; }
        }
        if (rm->nhops < rm->caphops) rm->hops[rm->nhops++] = (dframe_t){ .hop = buf[i * 4 + 1], .t = buf[i * 4 + 2], .button = (uint8_t)buf[i * 4 + 3] };
    }
    free(buf);
    return in_file;
}

/* Reconstruit la trame 66 bits a partir de serial(28)+bouton(4)+hop(32) : format deterministe
 * (radio.c : hop=bits[0..31], serial=bits[32..59], bouton=bits[60..63], LSB-first). Les 2 bits
 * de statut (VLOW/RPT, bits[64..65]) ne sont pas transmis -> 0 (sans effet sur le rejeu). */
static void build_frame_bits(char *out, uint32_t serial, uint8_t button, uint32_t hop) {
    for (int i = 0; i < 32; i++) out[i]      = ((hop    >> i) & 1u) ? '1' : '0';
    for (int i = 0; i < 28; i++) out[32 + i] = ((serial >> i) & 1u) ? '1' : '0';
    for (int i = 0; i < 4;  i++) out[60 + i] = ((button >> i) & 1u) ? '1' : '0';
    out[64] = '0'; out[65] = '0'; out[66] = 0;
}

/* Persistance BORNEE du ring RF en NVS : on ne stocke que les METADONNEES {serial,bouton,hop,t,rssi}
 * (16 o/trame) et on RECONSTRUIT les bits au boot -> les trames restent REJOUABLES apres reboot/flash. */
typedef struct { uint32_t serial, hop, t; uint8_t button; int8_t rssi; uint8_t proto, radio; } ringrec_t;   /* proto/radio : l'ancien bourrage (0, 0 = KeeLoq, radio 0) */
#define RING_FILE "/spiffs/rfring.bin"
/* Conversion par blocs de RING_CHUNK, meme format de fichier qu'avant (int head, puis
 * s_rf_n enregistrements) : un tampon du ring entier immobilisait 16 Ko de RAM pour
 * une sauvegarde par minute au plus. Partage sans risque : load_ring tourne au
 * demarrage, avant la tache tick_task, seule a appeler save_ring. */
#define RING_CHUNK 64
static ringrec_t s_ringchunk[RING_CHUNK];
/* La partition de fichiers, trouvee par son TYPE : notre table la nomme « storage », celle d'ISNO Launcher « spiffs ».
 * Un nom ecrit ici ne montait rien sur une carte livree avec le launcher : journal RF, trace io et copie de la
 * configuration perdus. */
const char *shutters_spiffs_label(void) {
    static const char *label = NULL;
    if (!label) {
        const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, NULL);
        if (p) label = p->label;
    }
    return label;
}
static void spiffs_mount(void) {   /* la NVS (16 Ko) ne tient pas le ring 300 -> SPIFFS (partition storage, 960 Ko) */
    esp_vfs_spiffs_conf_t c = { .base_path = "/spiffs", .partition_label = shutters_spiffs_label(), .max_files = 4, .format_if_mount_failed = true };
    esp_err_t e = esp_vfs_spiffs_register(&c);
    ESP_LOGI(TAG, "spiffs mount: %s", esp_err_to_name(e));
}
/* Le (serial, hop) est-il deja dans le ring ? (dedup : une pression = ~10 repetitions du meme hop).
 * Le hop encode le bouton -> (serial, hop) identique => meme bouton. Caller detient le LOCK (ou boot). */
static bool ring_contains_proto(const char *shex, uint32_t hop, uint8_t proto) {
    for (int k = 0; k < s_rf_n; k++)
        if (s_rf[k].serial[0] && s_rf[k].hop == hop && s_rf[k].proto == proto && !strcmp(s_rf[k].serial, shex)) return true;
    return false;
}
static bool ring_contains(const char *shex, uint32_t hop) { return ring_contains_proto(shex, hop, RX_DEC_KEELOQ); }
static void save_ring(void) {
    /* Avant le calcul, le ring ne tient que les trames du demarrage : l'ecrire effacerait celles
     * de la flash, qui n'ont pas encore ete rechargees. */
    if (!s_ring_sized) return;
    FILE *f = fopen(RING_FILE, "wb");
    if (!f) { ESP_LOGW(TAG, "save_ring: fopen KO"); return; }
    int head;
    LOCK();
    head = s_rfhead;
    s_ring_dirty = false;   /* une trame qui arrive pendant l'ecriture relancera une sauvegarde */
    UNLOCK();
    fwrite(&head, sizeof(head), 1, f);
    size_t w = 0;
    for (int i0 = 0; i0 < s_rf_n; i0 += RING_CHUNK) {
        int m = s_rf_n - i0 < RING_CHUNK ? s_rf_n - i0 : RING_CHUNK;
        LOCK();   /* par bloc : le LOCK n'est plus tenu sur les s_rf_n conversions */
        for (int j = 0; j < m; j++) {
            rfrec_t *r = &s_rf[i0 + j];
            ringrec_t *o = &s_ringchunk[j];
            o->serial = r->serial[0] ? (uint32_t)strtoul(r->serial, NULL, 16) : 0;
            o->hop = r->hop; o->t = r->t; o->button = r->button; o->rssi = r->rssi; o->proto = r->proto; o->radio = r->radio;
        }
        UNLOCK();
        w += fwrite(s_ringchunk, 1, (size_t)m * sizeof(ringrec_t), f);
    }
    fclose(f);
    ESP_LOGI(TAG, "save_ring: %d o ecrits (head=%d)", (int)w, head);
}
static void load_ring(void) {   /* boot : restaure le ring + reconstruit les bits (trames rejouables) */
    FILE *f = fopen(RING_FILE, "rb");
    if (!f) { ESP_LOGW(TAG, "load_ring: pas de fichier (rien a charger)"); return; }
    int head = 0;
    if (fread(&head, sizeof(head), 1, f) != 1) { fclose(f); return; }
    (void)head;
    size_t r = 0;
    int loaded = 0;   /* on compacte + on deduplique (nettoie d'eventuels doublons deja en SPIFFS) */
    for (int i0 = 0; i0 < s_rf_n && loaded < s_rf_n; i0 += RING_CHUNK) {
        size_t want = s_rf_n - i0 < RING_CHUNK ? (size_t)(s_rf_n - i0) : RING_CHUNK;
        size_t got = fread(s_ringchunk, sizeof(ringrec_t), want, f);   /* enregistrements entiers */
        r += got * sizeof(ringrec_t);
        for (size_t j = 0; j < got && loaded < s_rf_n; j++) {
            ringrec_t *c = &s_ringchunk[j];
            if (!c->serial && !c->hop) continue;
            char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07X", (unsigned)c->serial);
            if (ring_contains_proto(shex, c->hop, c->proto)) continue;   /* dedup (serial, hop, protocole) */
            rfrec_t *rr = &s_rf[loaded];
            strlcpy(rr->serial, shex, SH_SERIAL_LEN);
            rr->hop = c->hop; rr->t = c->t; rr->button = c->button; rr->rssi = c->rssi;
            rr->proto = c->proto; rr->radio = c->radio;
            loaded++;
        }
        if (got < want) break;
    }
    fclose(f);
    s_rfhead = loaded % s_rf_n;   /* prochaine place libre apres compactage */
    ESP_LOGI(TAG, "load_ring: %d trames rechargees/dedupliquees (%d o)", loaded, (int)r);
}

/* Repeuplement depuis MQTT (frames/log/<slot>) : remplit le slot UNIQUEMENT s'il est vide (NVS vide)
 * -> restaure affichage RF + rejeu + dataset slide. Ne republie rien. Reconcilie aussi la NVS. */
static void ring_fill_from_mqtt(int slot, const char *ser, uint8_t button, uint32_t hop, uint32_t t, int8_t rssi) {
    if (slot < 0 || slot >= s_rf_n || !ser || !ser[0]) return;
    LOCK();
    rfrec_t *r = &s_rf[slot];
    if (!r->serial[0] && !ring_contains(ser, hop)) {   /* slot vide ET pas deja present ailleurs (dedup) */
        strlcpy(r->serial, ser, SH_SERIAL_LEN);
        r->button = button; r->hop = hop; r->t = t; r->rssi = rssi;
        s_ring_dirty = true;
        remote_t *rm = remote_find(ser);   /* connues seulement (cf load_frames) */
        if (rm) {
            bool isnew = true;
            for (int i = 0; i < rm->nhops; i++) if (rm->hops[i].hop == hop) { isnew = false; break; }
            if (isnew) {
                if (rm->nhops >= rm->caphops && rm->caphops < s_hops_cap) {
                    uint16_t nc = rm->caphops ? (uint16_t)(rm->caphops * 2) : 32; if (nc > s_hops_cap) nc = s_hops_cap;
                    dframe_t *np = realloc(rm->hops, (size_t)nc * sizeof(dframe_t)); if (np) { rm->hops = np; rm->caphops = nc; }
                }
                if (rm->nhops < rm->caphops) { rm->hops[rm->nhops++] = (dframe_t){ .hop = hop, .t = t, .button = button }; s_frames_dirty = true; }
            }
        }
    }
    UNLOCK();
}

/* Remet la config a zero (libere les sets de hops avant reload/import). */
static void reset_state(void) {
    for (int i = 0; i < s_nremotes; i++) { free(s_remotes[i].hops); s_remotes[i].hops = NULL; s_remotes[i].nhops = s_remotes[i].caphops = 0; }
    for (int i = 0; i < s_nvolets; i++) cfg_volet_release(&s_volets[i]);   /* listes des centrales */
    s_nremotes = 0; s_nvolets = 0;
}
/* Migration (issue #111) : bit de repetition et RMT passent de GLOBAUX box a PAR APPAREIL. ORDRE
 * IMPERATIF : chaque appareil DEJA ENROLE herite de la valeur courante de l'ancien global AVANT que
 * le global ne disparaisse, sinon il retomberait sur le defaut et changerait de comportement. On lit
 * donc l'ancienne cle NVS "cfg" (tx_rpt/tx_rmt), pas l'etat runtime (qui n'est plus restaure au boot).
 * Une fiche deja resolue (valeur != heriter, enrolee par la nouvelle version) n'est pas touchee ;
 * idempotent (une fiche migree n'est plus en 'heriter'). */
static void migrate_tx_overrides(void) {
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t rp = 0, rm = 0;
    nvs_get_u8(h, "tx_rpt", &rp); nvs_get_u8(h, "tx_rmt", &rm);
    nvs_close(h);
    bool changed = false;
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *v = &s_volets[i];
        if (!(v->virt && (volet_proto_t)v->proto == VOLET_PROTO_PROFALUX)) continue;
        if (v->tx_rpt == TXOVR_INHERIT) { v->tx_rpt = rp ? TXOVR_ON : TXOVR_OFF; changed = true; }
        if (v->tx_rmt == TXOVR_INHERIT) { v->tx_rmt = rm ? TXOVR_ON : TXOVR_OFF; changed = true; }
    }
    if (changed) { ESP_LOGW(TAG, "migration #111 : bit de repetition/RMT (ancien global %d/%d) grave par appareil", rp, rm); save_cfg(); }
}
static cfg_layout_t load_cfg(void) {
    cfg_layout_t lay = cfg_model_load(&s_model);
    for (int i = 0; i < s_nvolets; i++)   /* DIAGNOSTIC : verifie que la calibration est bien relue */
        ESP_LOGI(TAG, "cfg volet '%s' : up=%u ms down=%u ms pos=%d",
                 s_volets[i].id, (unsigned)s_volets[i].travel_up_ms, (unsigned)s_volets[i].travel_down_ms, (int)(s_volets[i].position + 0.5f));
    migrate_tx_overrides();
    return lay;
}

/* ── RF ── */
#define PRESS_REPEATS 10   /* nb de trames par "appui" : le bit-bang peut etre preempte par le WiFi
                              (trame corrompue) ; plus de repetitions = plus de chances qu'une passe propre */
/* Params d'emission RESOLUS depuis la fiche (defini plus bas) : porteuse/TE/rpt/rmt par appareil. */
static tx_params_t tx_params_of(const volet_t *v);

/* Emet une RAFALE = 1 appui de telecommande, en UNE session TX (trames dos-a-dos, une seule
 * calibration) via l'arbitre radio. Le moteur part ensuite tout seul jusqu'au STOP/butee.
 * `v` (optionnel) porte la fiche : si present, emission PAR APPAREIL (porteuse/TE/rpt/rmt de la
 * fiche, appliques puis restaures par radio_tx_device) -> une marque clonee garde SA frequence sur
 * une radio partagee (bug terrain Eveno/Profalux). `v==NULL` = rejeu de trame RF brute sans volet. */
static void emit_press(const volet_t *v, const char *bits) {
    if (!bits || !bits[0]) return;
    /* Log de CE QU'ON EMET (serial/bouton/hop decodes de la trame), symetrique du log RX.
     * Permet de verifier qu'on rejoue bien la trame captee (et de voir le hop emis). */
    int n = (int)strlen(bits);
    if (n >= 64) {
        uint32_t hop = 0, ser = 0; uint8_t btn = 0;
        for (int i = 0; i < 32; i++) if (bits[i]      == '1') hop |= (1u << i);
        for (int i = 0; i < 28; i++) if (bits[32 + i] == '1') ser |= (1u << i);
        for (int i = 0; i < 4;  i++) if (bits[60 + i] == '1') btn |= (1u << i);
        ESP_LOGW(TAG, "TX serial=0x%07X bouton=0x%X hop=0x%08X (%d bits, rafale x%d)",
                 (unsigned)ser, btn, (unsigned)hop, n, PRESS_REPEATS);
    }
    if (v) {
        tx_params_t p = tx_params_of(v);
        radio_tx_device(bits, PRESS_REPEATS, &p);   /* par appareil : porteuse/TE/rpt/rmt de la fiche */
    } else {
        radio_tx(bits, PRESS_REPEATS);              /* trame brute sans volet (rejeu RF debug) */
    }
}

/* ── Rejeu BRUT par commande (code fixe OOK, agnostique : CAME, 433 cheap...) ──
 * Le cadre capte de chaque commande est range dans v->rejeu (JSON {f, up, stop, down} ;
 * chaque valeur = impulsions signees +us haut / -us bas). On le rejoue a l'identique, suivi
 * d'un silence inter-trame, repete. Ne touche ni au clone bit-string ni au virtuel. */
#define REJEU_MAX_PULSES 512
#define REJEU_GAP_US     12000   /* silence inter-trame, couvre le CAME (~11,5 ms) */
#define REJEU_REPEATS    8

/* Rejoue la commande `cmd` ("up"/"stop"/"down") d'un volet a rejeu brut. true si emis. */
static bool rejeu_emit(volet_t *v, const char *cmd) {
    if (!v->rejeu) return false;
    cJSON *j = cJSON_Parse(v->rejeu);
    if (!j) return false;
    /* Frequence d'emission : la fiche (editable dans Modifier, par appareil) prime sur la frequence
     * captee. Permet de faire cohabiter CAME, Profalux et Eveno sur des frequences differentes. */
    uint32_t freq = v->freq_khz ? v->freq_khz : (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "f"));
    const char *csv = cJSON_GetStringValue(cJSON_GetObjectItem(j, cmd));
    /* Portail a bouton UNIQUE (CAME & co) : la telecommande n'a qu'un bouton, le moteur enchaine
     * la sequence lui-meme (ouvre -> stop -> ferme). On ne capture donc qu'une commande ; Ouvrir /
     * Stop / Fermer du pave rejouent la meme trame. Repli : si la commande demandee n'a pas ete
     * captee, on rejoue la premiere commande presente. */
    if (!csv || !*csv)
        for (const char *const *c = (const char *[]){ "up", "stop", "down", NULL }; *c && (!csv || !*csv); c++)
            csv = cJSON_GetStringValue(cJSON_GetObjectItem(j, *c));
    bool ok = false;
    if (csv && *csv && freq) {
        static uint8_t  lvl[REJEU_MAX_PULSES + 1];
        static uint32_t us[REJEU_MAX_PULSES + 1];
        int n = 0;
        for (const char *p = csv; *p && n < REJEU_MAX_PULSES; ) {
            char *end; long d = strtol(p, &end, 10);
            if (end == p) break;
            lvl[n] = d >= 0 ? 1 : 0; us[n] = (uint32_t)(d >= 0 ? d : -d); n++;
            p = end; if (*p == ',') p++;
        }
        if (n >= 2) {
            lvl[n] = 0; us[n] = REJEU_GAP_US; n++;   /* silence inter-trame */
            int r = 0;
            for (int k = 0; k < REJEU_REPEATS && r == 0; k++)
                r = radio_tx_ook_pulses(freq, lvl, us, n);
            ESP_LOGW(TAG, "REJEU brut '%s' cmd=%s : %d impulsions a %u kHz, rc=%d",
                     v->id, cmd, n - 1, (unsigned)freq, r);
            ok = (r == 0);
        }
    }
    cJSON_Delete(j);
    return ok;
}

/* Range le cadre capte (lvl/us, n impulsions) comme commande `cmd` de v, a la frequence freq. */
static int rejeu_store(volet_t *v, const char *cmd, uint32_t freq,
                       const uint8_t *lvl, const uint16_t *us, int n) {
    if (n < 2) return -1;
    char *csv = malloc((size_t)n * 9 + 1);
    if (!csv) return -1;
    int p = 0;
    for (int i = 0; i < n; i++)
        p += snprintf(csv + p, (size_t)n * 9 + 1 - p, "%s%d", i ? "," : "",
                      lvl[i] ? (int)us[i] : -(int)us[i]);
    cJSON *j = v->rejeu ? cJSON_Parse(v->rejeu) : NULL;
    if (!j) j = cJSON_CreateObject();
    cJSON_DeleteItemFromObject(j, "f");   cJSON_AddNumberToObject(j, "f", freq);
    cJSON_DeleteItemFromObject(j, cmd);   cJSON_AddStringToObject(j, cmd, csv);
    char *out = cJSON_PrintUnformatted(j);
    cJSON_Delete(j); free(csv);
    if (!out) return -1;
    free(v->rejeu); v->rejeu = out;   /* out = heap cJSON, libere par cfg_volet_release */
    return 0;
}
/* Rejoue TELLE QUELLE une trame captee (identifiee par serial+hop dans l'anneau RF).
 * Sert au bouton "rejouer" du debug RF : on renvoie la trame brute, sans passer par un volet. */
int shutters_replay_frame(const char *serial, uint32_t hop) {
    if (!serial || !serial[0]) return -1;
    char bits[SH_BITS_LEN] = {0};
    LOCK();
    for (int k = 0; k < s_rf_n; k++) {
        rfrec_t *r = &s_rf[k];
        if (r->serial[0] && r->proto == RX_DEC_KEELOQ && !strcmp(r->serial, serial) && r->hop == hop) {   /* reconstruit les 66 bits a la demande */
            build_frame_bits(bits, (uint32_t)strtoul(serial, NULL, 16), r->button, hop); break;
        }
    }
    UNLOCK();
    if (!bits[0]) return -2;   /* plus dans l'anneau (ecrasee) */
    emit_press(NULL, bits);    /* trame brute du debug RF : pas de volet, repli global */
    return 0;
}
/* Page de /api/rf, triee par date (recentes d'abord). Sous UN seul LOCK : on trie les
 * (date, place) des trames presentes (8 o chacune, sur le tas le temps de l'appel) et
 * on ne copie que la page. Avant, l'appelant copiait les s_rf_n trames dans un tableau
 * statique de 24 Ko (un LOCK par trame), le triait, et n'en renvoyait que 100 au plus.
 * Meme ordre qu'avant, egalites comprises : memes trames, dans le meme ordre de depart
 * (k = 0 la plus recente), meme qsort et meme comparaison (la date seule). */
typedef struct { uint32_t t; uint16_t idx; } rfkey_t;
static int rfkey_cmp(const void *a, const void *b) {   /* t decroissant */
    uint32_t ta = ((const rfkey_t *)a)->t, tb = ((const rfkey_t *)b)->t;
    return (tb > ta) - (tb < ta);
}
int shutters_rf_page(int offset, int limit, shutters_rf_item_t *out, int *nout) {
    *nout = 0;
    /* La capacite se relit SOUS LOCK : au premier battement, shutters_size_from_ram agrandit
     * l'anneau. Lue avant, elle laissait la boucle ecrire au-dela de keys (revue de la PR #127).
     * L'anneau ne fait que grandir, une seule fois : au pire un second tour. */
    rfkey_t *keys = NULL;
    int cap = 0;
    LOCK();
    while (cap < s_rf_n) {
        cap = s_rf_n;
        UNLOCK();
        free(keys);
        keys = malloc((size_t)cap * sizeof(rfkey_t));
        if (!keys) return -1;
        LOCK();
    }
    int n = 0;
    for (int k = 0; k < s_rf_n; k++) {
        int idx = (s_rfhead - 1 - k + 2 * s_rf_n) % s_rf_n;
        if (s_rf[idx].serial[0]) keys[n++] = (rfkey_t){ .t = s_rf[idx].t, .idx = (uint16_t)idx };
    }
    qsort(keys, n, sizeof(rfkey_t), rfkey_cmp);
    int c = 0;
    for (int i = offset < 0 ? 0 : offset; i < n && c < limit; i++, c++) {
        rfrec_t *r = &s_rf[keys[i].idx];
        strlcpy(out[c].serial, r->serial, sizeof(out[c].serial));
        out[c].button = r->button; out[c].hop = r->hop; out[c].t = r->t; out[c].rssi = r->rssi;
        out[c].proto = r->proto; out[c].radio = r->radio;
    }
    UNLOCK();
    free(keys);
    *nout = c;
    return n;
}
/* bouton (4 bits LSB) d'une trame captee (bits[60..63]). */
static uint8_t bits_button(const char *b) {
    uint8_t v = 0;
    if ((int)strlen(b) >= 64) for (int i = 0; i < 4; i++) if (b[60 + i] == '1') v |= (1u << i);
    return v;
}

/* Volet VIRTUEL Profalux : GENERE la trame (keeloq + compteur roulant), l'emet au TE du
 * boitier, puis avance et persiste le compteur. */
/* Un volet participe a la comptabilite d'enrolement Profalux (identites 0x067, compteurs
 * roulants) seulement s'il est virtuel ET en protocole Profalux. Un volet Somfy RTS porte une
 * adresse 24 bits dans un autre espace de noms : il ne doit ni reserver un creneau 0x067 ni
 * toucher un compteur d'enrolement Profalux, meme si son adresse coincide avec un serial 0x067. */
static inline bool is_pfx_virt(const volet_t *v) {
    return v->virt && (volet_proto_t)v->proto == VOLET_PROTO_PROFALUX;
}

/* Params d'emission RESOLUS depuis la fiche de l'appareil (etage 2, issue #111). On NE code PAS de
 * defaut ici : la source unique des defauts est profiles.json, resolue par le navigateur, qui grave
 * les valeurs concretes du profil dans la fiche a la creation (regle "une configuration, un seul
 * fichier"). Le firmware lit donc des valeurs concretes. Pour une fiche heritee (0 / TXOVR_INHERIT,
 * legacy pre-pyramide), les sentinelles (freq/te 0, rpt/rmt -1) disent a radio_tx_device de GARDER le
 * reglage radio courant : un repli invisible, pas une definition de defaut dupliquee. */
static tx_params_t tx_params_of(const volet_t *v) {
    tx_params_t p = {
        .freq_khz = v->freq_khz,
        .te_us    = v->te_us,
        .rpt = v->tx_rpt == TXOVR_ON ? 1 : v->tx_rpt == TXOVR_OFF ? 0 : -1,
        .rmt = v->tx_rmt == TXOVR_ON ? 1 : v->tx_rmt == TXOVR_OFF ? 0 : -1,
    };
    return p;
}

static bool emit_virt_profalux(volet_t *v, uint8_t button) {
    char bits[68];
    uint16_t cnt = v->virt_counter;
    if (pfx_enrol_frame(v->virt_serial, button, cnt, bits) != 0) return false;   /* rien emis */
    /* Réserve-puis-émets : on persiste le PROCHAIN compteur AVANT d'émettre. Un crash entre les
     * deux fait au pire sauter un compteur (toléré par la fenêtre KeeLoq), jamais un rejeu. */
    v->virt_counter = cnt + 1;
    /* Reservation non ecrite (NVS pleine...) : on n'emet PAS. Emettre quand meme ferait avancer le
     * moteur sur un compteur que le boitier aura oublie au prochain redemarrage, et il rejouerait
     * alors des codes deja consommes, que le moteur ignore (revue de la PR #86). */
    if (save_cfg() != ESP_OK) {
        v->virt_counter = cnt;
        ESP_LOGE(TAG, "TX VIRT annule : compteur non enregistre (flash pleine ?)");
        return false;
    }
    tx_params_t p = tx_params_of(v);
    radio_tx_device(bits, PRESS_REPEATS, &p);
    ESP_LOGW(TAG, "TX VIRT serial=0x%07X btn=0x%X cnt=%u te=%u",
             (unsigned)v->virt_serial, button, cnt, (unsigned)cc1101_get_tx_te());
    return true;
}

/* Volet VIRTUEL Somfy RTS : GENERE la trame (adresse + code roulant), puis l'emet a
 * 433,42 MHz par le module somfy_tx, sans toucher au chemin Profalux. virt_serial sert
 * d'adresse (24 bits) et virt_counter de code roulant : memes champs que la telecommande
 * virtuelle Profalux, reinterpretes par protocole. Reserve-puis-emet comme Profalux : on
 * persiste le PROCHAIN code AVANT d'emettre (au pire un code saute, jamais un rejeu). */
static bool somfy_emit_cmd(volet_t *v, somfy_rts_cmd_t cmd) {
    uint16_t code = v->virt_counter;
    somfy_rts_remote_t r = { .address = v->virt_serial & SOMFY_RTS_ADDR_MAX, .rolling_code = code };
    uint8_t frame[SOMFY_RTS_FRAME_BYTES];
    somfy_rts_remote_next(&r, cmd, frame);   /* trame + incrementation du code roulant */
    v->virt_counter = r.rolling_code;
    if (save_cfg() != ESP_OK) {   /* meme regle que emit_virt_profalux : pas d'emission sans reservation */
        v->virt_counter = code;
        ESP_LOGE(TAG, "TX SOMFY annule : code roulant non enregistre (flash pleine ?)");
        return false;
    }
    /* Format de trame PAR VOLET (fiche, issue #73) : 56 bits par defaut (rafale COURTE, comme la vraie
     * telecommande) ; 80 bits = format etendu (somfy_tx_emit80) pour les recepteurs qui l'exigent. Sur un
     * BSO a lames, c'est la DUREE de l'appui qui decide course/orientation, pas le format : la rafale
     * courte fait la course complete dans les deux cas. frame_bits 0 (defaut memset) = 56. */
    if (v->frame_bits == 80) somfy_tx_emit80(frame, cmd, SOMFY_RTS_TX_REPEATS, v->freq_khz);
    else                     somfy_tx_emit(frame, SOMFY_RTS_TX_REPEATS, v->freq_khz);
    ESP_LOGW(TAG, "TX SOMFY addr=0x%06X cmd=0x%X code=%u",
             (unsigned)(v->virt_serial & SOMFY_RTS_ADDR_MAX), cmd, (unsigned)code);
    return true;
}
static bool emit_virt_somfy(volet_t *v, uint8_t button) {
    return somfy_emit_cmd(v, somfy_tx_cmd_from_button(button));
}

/* Volet VIRTUEL Bubendorff : virt_serial porte la source, virt_seed la graine, virt_counter le code tournant.
 * Reserve-puis-emet, comme les autres. Un appui au compteur 0 presente l'emetteur au volet (bubendorff.h). */
static bool bub_emit_cmd(volet_t *v, uint16_t counter, bub_cmd_t cmd) {
    const uint16_t before = v->virt_counter;
    if (!v->virt_seed) {   /* fiche reecrite par un ancien firmware, qui ne connait pas ce champ */
        ESP_LOGE(TAG, "TX BUBENDORFF annule : '%s' a perdu sa graine, le supprimer et le creer de nouveau", v->id);
        return false;
    }
    const bub_remote_t r = { .source = v->virt_serial, .rolling_seed = v->virt_seed };
    v->virt_counter = bub_next_counter(counter);
    if (save_cfg() != ESP_OK) {
        v->virt_counter = before;
        ESP_LOGE(TAG, "TX BUBENDORFF annule : compteur non enregistre (flash pleine ?)");
        return false;
    }
    if (bub_tx_emit(&r, counter, cmd, v->freq_khz) != 0) {
        /* La presentation n'est pas partie : la garder a faire, sinon le volet ne recevrait jamais la graine.
         * Un autre compteur reste saute, ce que le volet tolere comme un appui hors de portee. */
        if (counter == 0) { v->virt_counter = 0; save_cfg(); }
        ESP_LOGE(TAG, "TX BUBENDORFF : rien n'est parti");
        return false;
    }
    ESP_LOGW(TAG, "TX BUBENDORFF source=0x%06X cmd=0x%02X compteur=%u",
             (unsigned)v->virt_serial, (unsigned)cmd, (unsigned)counter);
    return true;
}

/* Emission d'un volet virtuel, aiguillee par son protocole. Profalux/KeeLoq et Somfy RTS
 * (issue #73) sont cables ; chaque protocole porte sa propre radio, sans toucher aux
 * autres. `button` est un code PFX_BTN_*, traduit par protocole. Renvoie true si une trame a
 * ete emise : un protocole non cable (ou une trame Profalux non construite) renvoie false, pour
 * que l'appelant ne simule pas un mouvement qui n'a rien envoye au moteur. */
static bool emit_virt(volet_t *v, uint8_t button) {
    switch ((volet_proto_t)v->proto) {
    case VOLET_PROTO_PROFALUX:
        return emit_virt_profalux(v, button);
    case VOLET_PROTO_SOMFY_RTS:
        return emit_virt_somfy(v, button);
    case VOLET_PROTO_BUBENDORFF:
        return bub_emit_cmd(v, v->virt_counter, bub_tx_cmd_from_button(button));
    case VOLET_PROTO_IO: {
        const uint8_t src[3] = { (uint8_t)(v->virt_serial >> 16), (uint8_t)(v->virt_serial >> 8), (uint8_t)v->virt_serial };
        io_action_t act = button == PFX_BTN_UP ? IO_ACTION_UP : button == PFX_BTN_DOWN ? IO_ACTION_DOWN : IO_ACTION_STOP;
        return radio_io_send(src, act, v->freq_khz) == 0;
    }
    default:
        ESP_LOGW(TAG, "volet '%s' : protocole %u pas encore cable, rien emis",
                 v->id, (unsigned)v->proto);
        return false;
    }
}

static void zone_follow(volet_t *z, int dir);   /* (defini plus bas) : les suiveurs d'une zone */

/* Ce boitier vient de lancer, d'entendre ou d'arreter un mouvement : c'est sa position qui fait foi, et elle s'annonce
 * aux autres a la prochaine publication (publish_volet_state). */
static void note_led_here(volet_t *v) { v->follows = false; v->unshared = true; }

/* Demarre un mouvement (dir=+1 up / -1 down) : UNE rafale (appui), puis le moteur part seul.
 * On integre juste la position ensuite ; l'arret se fait par do_stop (rafale STOP) au bon moment. */
/* target : cible du mouvement (% de fermeture, 0 ou 100 pour une pleine course). Elle ne s'ecrit
 * qu'une fois la rafale partie : ecrite avant, une commande qui echoue (code roulant non enregistre)
 * changeait la cible d'un mouvement EN COURS, que la boucle de tick croyait alors atteinte, et le
 * suivi s'arretait pendant que le moteur continuait (revue de la PR #131). */
static bool start_move(volet_t *v, int dir, int target) {
    radio_pause_rx(true);   /* le temps de nos rafales, l'ecoute permanente ne doit pas bloquer le TX */
    bool sent;
    if (v->virt) sent = emit_virt(v, dir > 0 ? PFX_BTN_UP : PFX_BTN_DOWN);
    else if (v->rejeu) sent = rejeu_emit(v, dir > 0 ? "up" : "down");   /* rejeu brut par commande */
    else       { emit_press(v, dir > 0 ? v->up : v->down); sent = true; }   /* vraie telecommande capturee : toujours emise, par appareil */
    if (!sent) {
        /* Rien n'est parti (protocole non cable) : ne pas enclencher le suivi, sinon la boucle de
         * tick ferait avancer et publier une position que le moteur n'a jamais recue. */
        radio_pause_rx(false);
        return false;
    }
    v->target = target;
    v->dir = dir; v->own_move = true;
    note_led_here(v);
    v->last_tick_us = v->press_us = esp_timer_get_time();   /* notre ordre est plus recent que tout appui deja recu */
    zone_follow(v, dir);
    return true;
}
static bool do_stop(volet_t *v) {
    bool sent = true;
    if (v->virt) sent = emit_virt(v, PFX_BTN_STOP);
    else if (v->rejeu) rejeu_emit(v, "stop");   /* rejeu brut par commande */
    else         emit_press(v, v->stop);    /* rafale STOP = fige le moteur a la position voulue, par appareil */
    if (!sent && v->dir) {
        /* STOP non emis (code roulant non enregistre, voir emit_virt_profalux) : le moteur continue
         * jusqu'a sa butee. On l'y suit, comme un mouvement lance par la vraie telecommande, au lieu
         * de figer une position qu'il a deja depassee (revue de la PR #131). */
        v->target = v->dir > 0 ? 0 : 100; v->own_move = false;
        note_led_here(v);
        ESP_LOGE(TAG, "volet '%s' : STOP non emis, suivi jusqu'a la butee", v->id);
        /* Pas de zone_follow : les suiveurs d'une zone obeissent a SA trame, qui n'est pas partie.
         * Ils continuent donc eux aussi jusqu'a leur butee, et gardent leur suivi en cours. */
    } else {
        v->dir = 0; v->target = -1; v->own_move = false; s_pos_dirty = true;   /* fin mouvement : suivi telecommande OK + retenir la position */
        note_led_here(v);
        v->press_us = esp_timer_get_time();
        zone_follow(v, 0);
    }
    radio_pause_rx(false);  /* fin de notre commande : on reprend l'ecoute (sync + frame-log) */
    return sent;
}
/* Fin d'un ordre (shutters_cmd), rafales parties : l'ecoute permanente reprend, sauf si un STOP doit
 * partir a l'heure. start_move la coupe pour que nos rafales ne l'attendent pas ; elle restait coupee
 * jusqu'a la butee, soit toute la course (19 s), et pendant ce temps ni telecommande suivie ni niveau
 * pour les courbes de l'ecran (trou constate sur la Super le 2026-12-21). Seul un mouvement vers une
 * position INTERMEDIAIRE a un STOP chronometre (do_stop depuis tick_task) : une fenetre d'ecoute
 * en cours le retarderait (RX_WINDOW_MS) et le volet s'arreterait trop loin. Il garde donc la pause.
 * Sous LOCK. */
static bool timed_stop_pending(void) {
    for (int i = 0; i < s_nvolets; i++) {
        const volet_t *w = &s_volets[i];
        if (w->own_move && w->dir && w->target > 0 && w->target < 100) return true;
    }
    return false;
}
static void resume_listen_after_cmd(void) {
    if (!timed_stop_pending()) radio_pause_rx(false);
}
/* Sync depuis une commande EXTERNE (vraie telecommande) : suit sans emettre.
 * Le moteur part vers la butee (target) ; l'arret intermediaire vient du STOP (freeze). */
static void track_move(volet_t *v, int dir) {
    v->dir = dir; v->own_move = false; v->target = (dir > 0) ? 0 : 100;   /* monter -> fermeture 0, descendre -> 100 */
    v->last_tick_us = esp_timer_get_time();
    note_led_here(v);
}
static void rest(volet_t *v) { v->dir = 0; v->target = -1; v->own_move = false; s_pos_dirty = true; }
static void freeze(volet_t *v) { rest(v); note_led_here(v); }

/* ── Home Assistant : discovery + etat (MQTT) ── */
static void ha_state_str(const volet_t *v, char *out) {
    if      (v->dir > 0)          strcpy(out, "opening");   /* monte = ouvre */
    else if (v->dir < 0)          strcpy(out, "closing");   /* descend = ferme */
    else if (v->position <= 1)    strcpy(out, "open");      /* fermeture 0 = ouvert (haut) */
    else if (v->position >= 99)   strcpy(out, "closed");    /* fermeture 100 = ferme (bas) */
    else                          strcpy(out, "stopped");
}
/* Un volet est POSITIONNEL (position publiee, reglable depuis HA et le portail) si son etat se suit :
 * ecoute permanente active (sinon un coup de vraie telecommande desynchronise l'estimation), ni
 * centrale ni zone (leur position ne serait celle d'aucun volet), et ETALONNE (sans temps de course,
 * le pourcentage serait une supposition ; decide le 2026-11-14). Une seule regle pour la description
 * cloud, la position publiee et la decouverte HA. */
_Static_assert(COVER_DEVICES_MAX == SH_MAX_VOLETS, "COVER_DEVICES_MAX (profiles.json devices_max) doit egaler SH_MAX_VOLETS");
_Static_assert(COVER_NAME_MAX == SH_ID_LEN - 1, "COVER_NAME_MAX (profiles.json name_max) doit egaler SH_ID_LEN - 1");

/* Rang d'affichage (1..N) d'un volet range, 0 sinon : l'ordre stocke est 0-base, -1 = non range. */
static int volet_rank(const volet_t *v) { return v->order >= 0 ? v->order + 1 : 0; }

static bool volet_positional(const volet_t *v) {
    /* io et Bubendorff : l'ecoute PFX ne les entend pas, l'estimation vient de nos propres commandes ;
     * l'etalonnage reste exige comme pour les autres. */
    return (s_log_frames || v->proto == VOLET_PROTO_IO || v->proto == VOLET_PROTO_BUBENDORFF) && !v->central && !is_zone(v)
        && cover_travel_ok(v->travel_up_ms) && cover_travel_ok(v->travel_down_ms);
}

/* Publie description + position + etat du volet (retained). Appele sous LOCK. La description
 * (attrs : type, positionnel) sert au portail cloud pour choisir la carte ; elle part avec l'etat,
 * donc a chaque changement et a chaque resynchronisation. Publie des que le MQTT local OU le cloud
 * est la : un boitier pilote seulement par le cloud doit aussi montrer ses appareils. */
static void share_motion(volet_t *v, const char *slug);   /* (defini plus bas) : annonce aux autres boitiers */
static void publish_volet_state(volet_t *v) {
    if (!s_mqtt_ready && !mqtt_cloud_is_connected()) return;
    /* attrs : type, positionnel, reglages (~120 o) + le nom echappe (SH_ID_LEN octets, au pire x6 en
     * \\u00XX) + pour une centrale ou une zone, ses membres (slugs entre guillemets). STATIQUES : trop gros
     * pour la pile de la tache appelante, et on est sous LOCK (un seul appelant a la fois). */
    static char attrs[160 + 7 * SH_ID_LEN + SH_MAX_VOLETS * (SH_ID_LEN + 3)], member_slugs[SH_MEMBERS_LEN];
    char topic[96], pl[16], st[10], slug[SH_ID_LEN];
    slugify(slug, sizeof(slug), v->id);   /* topics slugifies (coherents avec la decouverte) */
    /* membres d'une centrale ou d'une zone, en SLUGS : l'identifiant de l'appareil dans le portail */
    const cover_role_t role = v->central ? COVER_ROLE_CENTRAL : is_zone(v) ? COVER_ROLE_ZONE : COVER_ROLE_SIMPLE;
    member_slugs[0] = 0;
    if (role != COVER_ROLE_SIMPLE) {
        char mid[SH_ID_LEN], ms[SH_ID_LEN]; size_t w = 0;
        for (const char *p = cfg_members_next(v->members, mid); p; p = cfg_members_next(p, mid)) {
            slugify(ms, sizeof(ms), mid);
            int k = snprintf(member_slugs + w, sizeof(member_slugs) - w, "%s%s", w ? "," : "", ms);
            if (k < 0 || (size_t)k >= sizeof(member_slugs) - w) break;   /* ne peut pas arriver : meme borne que members */
            w += (size_t)k;
        }
    }
    /* identifiant stable : un volet cree a l'instant, pas encore enregistre, le recoit ici */
    if (!v->uid[0]) cfg_model_ensure_uids(&s_model);
    /* positionnel = position publiee (meme regle que ci-dessous et que la decouverte HA) */
    const cover_attrs_t ca = { .type = v->type, .positional = volet_positional(v), .name = v->id, .up_ms = v->travel_up_ms,
                               .down_ms = v->travel_down_ms, .rank = volet_rank(v), .orientation = v->orientation,
                               .role = role, .members = member_slugs, .uid = v->uid };
    if (cover_attrs_json(&ca, attrs, sizeof(attrs)) > 0) {
        snprintf(topic, sizeof(topic), "openprofalux/cover/%s/attrs", slug);
        pub_defer(topic, attrs, 1, 1);
    }
    /* Un autre boitier mene ce volet et publie deja sa position sur le broker local : la notre, calculee a cote, ferait
     * sauter la valeur de Home Assistant. Le cloud, propre a chaque boitier, la recoit toujours. */
    const bool cloud_only = s_pub_cloud_only;
    if (v->follows) s_pub_cloud_only = true;
    if (volet_positional(v)) {   /* position publiee seulement si elle se suit (meme regle que la decouverte) */
        snprintf(topic, sizeof(topic), "openprofalux/cover/%s/position", slug);
        snprintf(pl, sizeof(pl), "%d", 100 - (int)(v->position + 0.5f));   /* HA = % d'OUVERTURE (100=ouvert) ; interne = fermeture */
        pub_defer(topic, pl, 0, 1);
    }
    ha_state_str(v, st);
    snprintf(topic, sizeof(topic), "openprofalux/cover/%s/state", slug);
    pub_defer(topic, st, 0, 1);
    s_pub_cloud_only = cloud_only;
    share_motion(v, slug);
    v->pub_pos = (int)(v->position + 0.5f); v->pub_dir = v->dir;
}
/* ZONE : un volet appris dont la trame fait bouger plusieurs volets a la fois
 * (telecommande de piece). Ses suiveurs (members) reproduisent ses mouvements
 * SANS emettre : sa trame les a deja actionnes. Chacun integre sa position avec
 * ses propres temps de course et s'arrete a sa propre butee ; un STOP de la zone
 * les fige tous. dir = +1 monte, -1 descend, 0 STOP. Un suivi ne se propage pas
 * plus loin : un suiveur n'est jamais une zone (shutters_set_followers). Appele sous LOCK. */
static void zone_follow(volet_t *z, int dir) {
    if (z->central || !z->members) return;
    char mid[SH_ID_LEN];
    for (const char *p = cfg_members_next(z->members, mid); p; p = cfg_members_next(p, mid)) {
        volet_t *m = find_volet(mid);
        if (!m || m == z || m->central || is_zone(m)) continue;   /* volets simples seulement */
        if (!rx_press_newer(&m->press_us, z->press_us)) continue;   /* il a obei depuis a un appui plus recent */
        /* Seuls les suiveurs qui changent d'etat sont publies : un STOP arrive en rafale. */
        if (dir == 0) { if (m->dir == 0) continue; freeze(m); }
        else { if (m->dir == dir) continue; track_move(m, dir); }   /* deja en route dans ce sens (suivi ou notre commande) : inchange */
        publish_volet_state(m);
    }
}
/* Publie la config HA discovery d'un cover (retained). Appele sous LOCK. */
/* ── Pile des telecommandes (bit VLOW) : un binary_sensor HA par telecommande NOMMEE ──
 * ON = pile faible. Etat retenu sur openprofalux/remote/<serial>/battery, publie des qu'une
 * trame complete a ete vue depuis le demarrage. Appele sous LOCK (publication differee). */
static const char *remote_slug(const char *serial) {
    return (serial[0] == '0' && (serial[1] == 'x' || serial[1] == 'X')) ? serial + 2 : serial;
}
static void publish_batt_state(remote_t *r) {
    /* local OU cloud : un boitier relie au seul cloud publie aussi la pile (cf. publish_volet_state) */
    if ((!s_mqtt_ready && !mqtt_cloud_is_connected()) || !r->name[0] || !r->batt.known) return;
    char topic[64];
    snprintf(topic, sizeof(topic), "openprofalux/remote/%s/battery", remote_slug(r->serial));
    pub_defer(topic, r->batt.low ? "ON" : "OFF", 0, 1);
}
static void announce_batt(remote_t *r) {
    if (!s_mqtt_ready) return;
    const char *sl = remote_slug(r->serial);
    char topic[96], uid[48], st[64];
    snprintf(topic, sizeof(topic), "homeassistant/binary_sensor/openprofalux_remote_%s_battery/config", sl);
    if (!r->name[0]) { pub_defer(topic, "", 1, 1); return; }   /* sans nom : pas d'entite (retire l'ancienne) */
    snprintf(uid, sizeof(uid), "openprofalux_remote_%s_battery", sl);
    snprintf(st, sizeof(st), "openprofalux/remote/%s/battery", sl);
    char name[SH_ID_LEN + 8]; snprintf(name, sizeof(name), "Pile %s", r->name);
    char avail[64]; snprintf(avail, sizeof(avail), "openprofalux/%s/status", s_device);
    const char *devname = ha_device_label();
    cJSON *o = cJSON_CreateObject();   /* cJSON : un nom avec guillemets ne casse pas le JSON */
    cJSON_AddStringToObject(o, "name", name);
    cJSON_AddStringToObject(o, "unique_id", uid);
    cJSON_AddStringToObject(o, "object_id", uid);
    cJSON_AddStringToObject(o, "device_class", "battery");
    cJSON_AddStringToObject(o, "entity_category", "diagnostic");
    cJSON_AddStringToObject(o, "state_topic", st);
    cJSON_AddStringToObject(o, "payload_on", "ON");
    cJSON_AddStringToObject(o, "payload_off", "OFF");
    cJSON_AddStringToObject(o, "availability_topic", avail);
    cJSON_AddStringToObject(o, "payload_available", "online");
    cJSON_AddStringToObject(o, "payload_not_available", "offline");
    cJSON *dv = cJSON_AddObjectToObject(o, "device");
    cJSON *ids = cJSON_AddArrayToObject(dv, "identifiers"); cJSON_AddItemToArray(ids, cJSON_CreateString(HA_DEVICE_IDENTIFIER));
    cJSON_AddStringToObject(dv, "name", devname);
    cJSON_AddStringToObject(dv, "manufacturer", "isno.fr");
    cJSON_AddStringToObject(dv, "model", "OpenProfalux");
    char *pl = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (pl) { pub_defer(topic, pl, 1, 1); free(pl); }
    publish_batt_state(r);
}

static void announce_one(volet_t *v) {
    if (!s_mqtt_ready) return;
    char topic[160], *pl = malloc(1536);
    if (!pl) return;
    /* configuration_url = UI web du boitier (via son IP) pour "Visiter l'appareil" dans HA ;
     * repli sur la page projet si l'IP n'est pas connue. */
    char cu[52];
    esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip;
    if (nif && esp_netif_get_ip_info(nif, &ip) == ESP_OK && ip.ip.addr)
        snprintf(cu, sizeof(cu), "http://" IPSTR, IP2STR(&ip.ip));
    else
        strlcpy(cu, "https://www.isno.fr/projets/openprofalux", sizeof(cu));
    /* Position exposee a HA UNIQUEMENT si l'ecoute permanente est active (comme dans l'UI web) :
     * sinon un coup de vraie telecommande desynchronise l'estimation, un % faux est pire qu'aucun.
     * Sans l'option, le cover reste pilotable (ouvrir/fermer/stop) mais sans position. */
    /* slug HA-safe : le nom du volet peut avoir espaces/accents (ex "Chambre Parent"),
     * INTERDITS dans les topics (decouverte ET command/state). On slugifie PARTOUT et on
     * resout le volet par slug a la reception (find_volet_by_slug). */
    char slug[SH_ID_LEN]; slugify(slug, sizeof(slug), v->id);
    const char *devname = ha_device_label();
    /* Position seulement si ecoute permanente (sinon % non fiable) */
    char pos[240] = "";
    /* Ni centrale ni zone n'ont de position (juste ouvrir/fermer/stop) : la leur ne
     * serait celle d'aucun volet, et un seul STOP arrete des volets de vitesses differentes. */
    if (volet_positional(v))
        snprintf(pos, sizeof(pos),
            "\"position_topic\":\"openprofalux/cover/%s/position\","
            "\"set_position_topic\":\"openprofalux/cover/%s/set_position\","
            "\"position_open\":100,\"position_closed\":0,", slug, slug);
    snprintf(topic, sizeof(topic), "homeassistant/cover/openprofalux_%s/config", slug);
    /* Cles en TOUTES LETTRES (alignees sur OpenXtraflame) ; device PARTAGE (un seul appareil
     * "OpenProfalux" regroupe tous les volets) ; topics command/state SLUGIFIES.
     * optimistic : HA en deduit assumed_state, et son interface laisse alors Ouvrir et Fermer
     * toujours actifs. Sans lui, un volet que HA croit ferme n'a plus de bouton Fermer : une
     * commande ratee, ou une position mal suivie, ne se rattrapait qu'en le remontant d'abord.
     * C'est le cas reel : le moteur ne renvoie rien, l'etat est suppose. HA continue de lire
     * state_topic ; il affiche juste l'etat vise des l'envoi, avant celui du boitier. */
    snprintf(pl, 1536,
        "{\"name\":\"%s\",\"unique_id\":\"openprofalux_%s\",\"object_id\":\"openprofalux_%s\",\"device_class\":\"shutter\","
        "\"command_topic\":\"openprofalux/cover/%s/set\","
        "\"payload_open\":\"OPEN\",\"payload_close\":\"CLOSE\",\"payload_stop\":\"STOP\",\"optimistic\":true,"
        "%s"
        "\"state_topic\":\"openprofalux/cover/%s/state\","
        "\"availability_topic\":\"openprofalux/%s/status\",\"payload_available\":\"online\",\"payload_not_available\":\"offline\","
        "\"device\":{\"identifiers\":[\"openprofalux\"],\"name\":\"%s\","
        "\"manufacturer\":\"isno.fr\",\"model\":\"OpenProfalux\",\"configuration_url\":\"%s\"}}",
        v->id, slug, slug, slug, pos, slug, s_device, devname, cu);
    pub_defer(topic, pl, 1, 1);
    free(pl);
    publish_volet_state(v);
}

/* Entites HA supplementaires (une seule fois, sous le meme appareil), une par lot (pub_bulk : chacune attend que
 * la precedente soit partie et accusee) :
 * - un SWITCH "Ecoute RF permanente" (on/off depuis HA), et son etat,
 * - un CAPTEUR "Derniere trame RF" (voir les trames passer dans HA),
 * - l'entite update (firmware). */
enum { EXTRA_LISTEN, EXTRA_LAST_FRAME, EXTRA_UPDATE, EXTRA_COUNT };
static const int s_extras_n = EXTRA_COUNT;
static void announce_update(void);   /* (defini plus bas) : entite update HA */
static void announce_extra_at(int i) {
    if (!s_mqtt_ready) return;
    if (i == EXTRA_UPDATE) { announce_update(); return; }
    const char *devname = ha_device_label();
    char dev[320];
    snprintf(dev, sizeof(dev),
        "\"availability_topic\":\"openprofalux/%s/status\",\"payload_available\":\"online\",\"payload_not_available\":\"offline\","
        "\"device\":{\"identifiers\":[\"openprofalux\"],\"name\":\"%s\",\"manufacturer\":\"isno.fr\",\"model\":\"OpenProfalux\"}",
        s_device, devname);
    char *pl = malloc(700); if (!pl) return;
    if (i == EXTRA_LISTEN) {
        snprintf(pl, 700,
            "{\"name\":\"Ecoute RF permanente\",\"unique_id\":\"openprofalux_listen\",\"object_id\":\"openprofalux_listen\","
            "\"command_topic\":\"openprofalux/listen/set\",\"state_topic\":\"openprofalux/listen/state\","
            "\"payload_on\":\"ON\",\"payload_off\":\"OFF\",\"icon\":\"mdi:radio-tower\",%s}", dev);
        pub_defer("homeassistant/switch/openprofalux_listen/config", pl, 1, 1);
        pub_defer("openprofalux/listen/state", s_log_frames ? "ON" : "OFF", 0, 1);
    } else {
        snprintf(pl, 700,
            "{\"name\":\"Derniere trame RF\",\"unique_id\":\"openprofalux_last_frame\",\"object_id\":\"openprofalux_last_frame\","
            "\"state_topic\":\"openprofalux/frames/last\",\"value_template\":\"{{ value_json.hop }}\","
            "\"json_attributes_topic\":\"openprofalux/frames/last\",\"icon\":\"mdi:remote\",%s}", dev);
        pub_defer("homeassistant/sensor/openprofalux_last_frame/config", pl, 1, 1);
    }
    free(pl);
}

/* Efface la decouverte HA d'un cover : payload retenu vide sur le topic de config (HA
 * retire alors l'entite) + ses topics d'etat/position/attrs. Sans ca, un volet supprime reste
 * affiche dans Home Assistant (le discovery retenu survit) et sur le portail cloud (attrs retenu,
 * relu a chaque redemarrage du portail). Pas de condition sur la liaison locale : le cloud peut
 * etre connecte sans elle (pub_flush publie sur chaque liaison connectee). Sous LOCK. */
static void clear_one(volet_t *v) {
    char topic[96], slug[SH_ID_LEN];
    slugify(slug, sizeof(slug), v->id);
    snprintf(topic, sizeof(topic), "homeassistant/cover/openprofalux_%s/config", slug);
    pub_defer(topic, "", 0, 1);   /* vide + retenu -> HA retire l'entite */
    snprintf(topic, sizeof(topic), "openprofalux/cover/%s/state", slug);
    pub_defer(topic, "", 0, 1);
    snprintf(topic, sizeof(topic), "openprofalux/cover/%s/position", slug);
    pub_defer(topic, "", 0, 1);
    snprintf(topic, sizeof(topic), "openprofalux/cover/%s/attrs", slug);
    pub_defer(topic, "", 0, 1);   /* vide = appareil retire pour le portail (fait gone) */
    snprintf(topic, sizeof(topic), "openprofalux/motion/%s", slug);
    pub_defer(topic, "", 0, 1);
}

/* ── API commande ── */
int shutters_delete_volet(const char *id) {
    if (!id || !*id) return -1;
    LOCK();
    int idx = -1;
    for (int i = 0; i < s_nvolets; i++) if (!strcmp(s_volets[i].id, id)) { idx = i; break; }
    if (idx < 0) { UNLOCK(); return -1; }
    /* Volet virtuel : son compteur roulant (le seul a jour, il avance a chaque commande) doit
     * survivre au volet, sinon un re-enrolement du meme moteur repart en retard (issue #45). */
    bool pfx_virt = is_pfx_virt(&s_volets[idx]);   /* seul l'enrolement Profalux tient un compteur */
    uint32_t vser = s_volets[idx].virt_serial; uint16_t vcnt = s_volets[idx].virt_counter;
    const bool io_virt = s_volets[idx].virt && s_volets[idx].proto == VOLET_PROTO_IO;
    clear_one(&s_volets[idx]);         /* retire l'entite HA (discovery retenu) AVANT de perdre le volet */
    cfg_model_remove(&s_model, idx);   /* libere la liste d'une centrale */
    save_cfg();
    update_listening();   /* plus aucun volet -> coupe l'ecoute permanente */
    UNLOCK();
    pub_flush();          /* pousse l'effacement MQTT hors LOCK */
    if (pfx_virt) pfx_enrol_note_counter(vser, vcnt);   /* table d'enrolement, hors LOCK */
    if (io_virt) {   /* son identite ne sert plus : la memoire est partagee avec les compteurs Profalux et RTS */
        const uint8_t src3[3] = { (uint8_t)(vser >> 16), (uint8_t)(vser >> 8), (uint8_t)vser };
        if (!radio_io_forget(src3)) ESP_LOGE(TAG, "identite io de '%s' non effacee", id);
    }
    ESP_LOGW(TAG, "volet '%s' supprime", id);
    return 0;
}

int shutters_cmd(const char *id, const char *cmd, int value) {
    LOCK();
    volet_t *v = find_volet(id);
    if (!v) { ESP_LOGW(TAG, "CMD '%s' : volet '%s' introuvable", cmd, id ? id : "(null)"); UNLOCK(); return -1; }
    ESP_LOGW(TAG, "CMD %s '%s' (up=%dc stop=%dc down=%dc)", cmd, id,
             (int)strlen(v->up), (int)strlen(v->stop), (int)strlen(v->down));
    if (v->central) {   /* centrale : diffuse la commande a chaque volet membre (CSV) */
        char mid[SH_ID_LEN];
        for (const char *p = cfg_members_next(v->members, mid); p; p = cfg_members_next(p, mid)) {
            volet_t *m = find_volet(mid);
            if (!m || m == v || m->central) continue;
            if      (!strcmp(cmd, "up"))   start_move(m, +1, 0);
            else if (!strcmp(cmd, "down")) start_move(m, -1, 100);
            else if (!strcmp(cmd, "stop")) { do_stop(m); }
            publish_volet_state(m);
        }
        if (!strcmp(cmd, "up")) v->position = 0; else if (!strcmp(cmd, "down")) v->position = 100;
        v->dir = 0;
        publish_volet_state(v);
        UNLOCK(); pub_flush();
        return 0;
    }
    if (!strcmp(cmd, "prog")) {   /* appairage : Somfy RTS emet PROG, Bubendorff se presente (compteur 0) */
        const bool somfy = v->virt && (volet_proto_t)v->proto == VOLET_PROTO_SOMFY_RTS;
        const bool bub = v->virt && (volet_proto_t)v->proto == VOLET_PROTO_BUBENDORFF;
        if (!somfy && !bub) {
            ESP_LOGW(TAG, "CMD prog refusee : '%s' n'est ni un volet Somfy ni un volet Bubendorff virtuel", id);
            UNLOCK(); return -1;
        }
        radio_pause_rx(true);
        bool sent = bub ? bub_emit_cmd(v, 0, BUB_CMD_UP) : somfy_emit_cmd(v, SOMFY_RTS_CMD_PROG);
        radio_pause_rx(false);
        UNLOCK();
        return sent ? 0 : -1;
    }
    if (!strcmp(cmd, "pos") && is_zone(v)) {   /* zone : pas de position (voir announce_one) */
        ESP_LOGW(TAG, "CMD pos refusee : '%s' est une zone", id);
        UNLOCK(); return -1;
    }
    bool sent = true;
    /* position = % de FERMETURE (0 = ouvert/haut, 100 = ferme/bas). */
    if (!strcmp(cmd, "up"))        sent = start_move(v, +1, 0);     /* ouvrir : monter vers 0 */
    else if (!strcmp(cmd, "down")) sent = start_move(v, -1, 100);   /* fermer : descendre vers 100 */
    else if (!strcmp(cmd, "stop")) { sent = do_stop(v); }
    else if (!strcmp(cmd, "pos"))  {   /* value = % de fermeture voulu */
        if (value < 0) value = 0;
        if (value > 100) value = 100;
        if (value > v->position + 1)      sent = start_move(v, -1, value);   /* plus ferme -> descendre */
        else if (value < v->position - 1) sent = start_move(v, +1, value);   /* plus ouvert -> monter */
        else { v->target = value; v->dir = 0; }   /* rien ne part au moteur : rien a annoncer */
    }
    int rc = ((v->proto == VOLET_PROTO_IO || v->proto == VOLET_PROTO_BUBENDORFF) && !sent) ? -1 : 0;
    resume_listen_after_cmd();   /* rafales parties : l'ecoute reprend, sauf STOP chronometre en attente */
    publish_volet_state(v);
    UNLOCK();
    pub_flush();
    return rc;
}

/* ── Synchro inter-cartes : compteur roulant PARTAGE + verrou d'emission, par MQTT.
 * Deux cartes qui portent la MEME identite virtuelle (meme serial) doivent avancer le MEME compteur,
 * que l'ordre vienne de HA ou de l'UI de l'une d'elles, et ne jamais emettre en meme temps.
 *   openprofalux/counter/<serial>  retained : le compteur ; a la reception on garde le MAX (vc_keep).
 *                                  Publie apres chaque ordre, et apres une connexion si le broker est en
 *                                  retard ou l'a perdu (counters_share).
 *   openprofalux/busy/<serial>     1/0      : verrou ; un busy recu arme un refus local ~3 s (auto-
 *                                             expire si la carte emettrice plante : jamais de blocage).
 * Les publications se font HORS LOCK (mqtt_pub_raw direct, JAMAIS sous le LOCK, voir pub_defer). ── */
#define SYNC_LOCK_MS   2500u   /* duree max d'une emission (Bubendorff : 1,8 s) : verrou local tenu au plus ce temps */
#define SYNC_STALE_MS  3000u   /* un busy recu plus vieux que ca est ignore (carte emettrice plantee) */
static uint32_t s_busy_until[SH_MAX_VOLETS];   /* ms (esp_timer) jusqu'a laquelle le serial est verrouille ; 0 = libre */
static bool     s_self_emit[SH_MAX_VOLETS];    /* on emet soi-meme ce serial -> ignorer l'echo de notre busy */
static inline uint32_t sync_now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static void sync_topic(char *out, size_t cap, const char *kind, uint32_t serial) {
    snprintf(out, cap, "openprofalux/%s/%07lX", kind, (unsigned long)serial);
}
static void sync_pub_counter(uint32_t serial, uint16_t cnt) {
    char t[48], p[8]; sync_topic(t, sizeof t, "counter", serial);
    snprintf(p, sizeof p, "%u", cnt);
    mqtt_pub_raw(t, p, 0, 1);              /* retained : une carte au boot reprend le niveau */
}
/* A la connexion, le broker rend les compteurs retenus. S'il a tout oublie (redemarre sans persistance), ou si
 * des ordres sont partis d'ici pendant la coupure, les autres boitiers resteraient en retard et le moteur
 * ignorerait leur prochain ordre. On laisse donc aux retenus le temps d'arriver, puis on publie ceux qu'il n'a pas. */
#define COUNTER_SHARE_DELAY_MS 5000u
static int64_t s_counters_at_us;   /* echeance ; 0 = rien a publier. Sous LOCK */
static bool counter_shared(const volet_t *v) { return v->virt && v->proto != VOLET_PROTO_IO; }
/* Connexion au broker : tous sont a publier, sauf ceux qu'il va rendre a jour. Appele sous LOCK. */
static void counters_expect(void) {
    for (int i = 0; i < s_nvolets; i++) s_volets[i].counter_due = counter_shared(&s_volets[i]);
    s_counters_at_us = esp_timer_get_time() + COUNTER_SHARE_DELAY_MS * 1000LL;
}
/* Le broker a rendu ce compteur : a jour, il n'est plus a publier ; en retard, il l'est de nouveau. C'est aussi
 * notre propre message qui revient : lui seul prouve que le broker l'a recu. Appele sous LOCK. */
static void counter_heard(volet_t *v, uint16_t broker) {
    v->counter_due = vc_ahead(v->virt_counter, broker);
    if (v->counter_due && !s_counters_at_us) s_counters_at_us = esp_timer_get_time() + COUNTER_SHARE_DELAY_MS * 1000LL;
}
/* Appele sous LOCK, par tick_task. Republie a chaque delai tant que le broker n'a pas rendu le bon compteur : un
 * message perdu en route, ou ecrase par celui d'un boitier en retard, est ainsi rattrape. */
static void counters_share(void) {
    if (!s_counters_at_us || !s_mqtt_ready || esp_timer_get_time() < s_counters_at_us) return;
    bool left = false;
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *v = &s_volets[i];
        if (!v->counter_due) continue;
        char t[48], p[8]; sync_topic(t, sizeof t, "counter", v->virt_serial);
        snprintf(p, sizeof p, "%u", v->virt_counter);
        pub_defer(t, p, 0, 1);
        left = true;
    }
    s_counters_at_us = left ? esp_timer_get_time() + COUNTER_SHARE_DELAY_MS * 1000LL : 0;
}
static void sync_pub_busy(uint32_t serial, bool on) {
    char t[48]; sync_topic(t, sizeof t, "busy", serial);
    mqtt_pub_raw(t, on ? "1" : "0", 0, 0);
}
/* Index du volet VIRTUEL de ce serial, ou -1. Lecture sous LOCK (tableau partage). */
static int sync_idx_by_serial(uint32_t serial) {
    int idx = -1; LOCK();
    for (int i = 0; i < s_nvolets; i++)
        if (s_volets[i].virt && s_volets[i].proto != VOLET_PROTO_IO && s_volets[i].virt_serial == serial) { idx = i; break; }
    UNLOCK(); return idx;
}

/* Position partagee (pos_share.h) : openprofalux/motion/<slug>, local seulement. */
#define MOTION_TOPIC "openprofalux/motion/"
static const char *motion_id(void) {
    static char id[POS_SHARE_ID_LEN];
    if (!id[0]) { uint8_t mac[6] = {0}; esp_read_mac(mac, ESP_MAC_WIFI_STA); snprintf(id, sizeof id, "%02X%02X%02X", mac[3], mac[4], mac[5]); }
    return id;
}
/* Annonce un mouvement ou un arret d'ici. Sans broker local, il reste a annoncer : au retour de la connexion il
 * l'emportera sur la position retenue, plus ancienne. Appele sous LOCK. */
static void share_motion(volet_t *v, const char *slug) {
    if (!v->unshared || !s_mqtt_ready || v->central || is_zone(v)) return;
    pos_share_msg_t m = { .dir = v->dir, .closed = (int)(v->position * (POS_SHARE_CLOSED / 100.0f) + 0.5f) };
    strlcpy(m.from, motion_id(), sizeof m.from);
    char topic[96], text[POS_SHARE_TEXT_LEN];
    snprintf(topic, sizeof topic, MOTION_TOPIC "%s", slug);
    const bool cloud_only = s_pub_cloud_only;
    s_pub_cloud_only = false;
    if (pos_share_format(&m, text, sizeof text) && pub_defer(topic, text, 0, m.dir == 0)) v->unshared = false;
    s_pub_cloud_only = cloud_only;
}
/* Un boitier annonce un mouvement. Rien n'est emis vers le moteur : il a deja obei. */
static void motion_received(const char *slug, const char *data, int len) {
    pos_share_msg_t m;
    if (len <= 0 || !pos_share_parse(data, (size_t)len, &m)) return;
    const bool self = !strcmp(m.from, motion_id());
    LOCK();
    volet_t *v = find_volet_by_slug(slug);
    if (v && !v->central && !is_zone(v)) {
        const pos_share_local_t l = { .dir = v->dir, .own_move = v->own_move, .follows = v->follows, .unsent = v->unshared,
                                      .just_sent = esp_timer_get_time() - v->press_us < POS_SHARE_GUARD_US };
        const pos_share_act_t act = pos_share_decide(&l, self, mqtt_rx_retained(), m.dir);
        const float closed = m.closed / (POS_SHARE_CLOSED / 100.0f);
        const bool changed = v->dir || (int)(closed + 0.5f) != (int)(v->position + 0.5f);
        if (act != POS_SHARE_IGNORE) { v->position = closed; v->last_tick_us = v->press_us = esp_timer_get_time(); }
        if (act == POS_SHARE_MOVE) {
            track_move(v, m.dir);
            v->follows = true; v->unshared = false;
            publish_volet_state(v);
        } else if (act == POS_SHARE_STOP) {
            if (changed) {
                rest(v);
                v->follows = false;   /* publie une fois en local aussi : notre ancienne valeur a pu y partir a la connexion */
                publish_volet_state(v);
            }
            v->follows = !self;
        }
        /* Un ordre d'ici vers une position intermediaire garde l'ecoute coupee jusqu'a son STOP : repris par l'autre
         * boitier, il n'en aura pas. */
        if (act == POS_SHARE_MOVE || act == POS_SHARE_STOP) resume_listen_after_cmd();
    }
    UNLOCK();
    pub_flush();
}

/* Pilotage AVEC synchro : a appeler a la place de shutters_cmd pour un ordre HA ou UI. Pose le
 * verrou (busy=1) AVANT d'emettre, puis publie le compteur et leve le verrou APRES. Refuse
 * (SH_CMD_BUSY) si une emission du meme serial est deja en cours ici ou sur l'autre carte. */
int shutters_cmd_synced(const char *id, const char *cmd, int value) {
    memtrace_window("volet", 6000, false);
    uint32_t serial = 0; int idx = -1;
    LOCK();
    volet_t *v = find_volet(id);
    if (v && v->virt && v->proto != VOLET_PROTO_IO) { serial = v->virt_serial; idx = (int)(v - s_volets); }
    UNLOCK();
    if (idx >= 0 && !s_self_emit[idx] && s_busy_until[idx] && sync_now_ms() < s_busy_until[idx])
        return SH_CMD_BUSY;                              /* une emission de ce serial est deja en cours */
    if (idx >= 0) { s_self_emit[idx] = true; s_busy_until[idx] = sync_now_ms() + SYNC_LOCK_MS; sync_pub_busy(serial, true); }
    memprobe("volet-avant-cmd");
    int rc = shutters_cmd(id, cmd, value);               /* prend le LOCK, emet, avance virt_counter */
    memprobe("volet-apres-cmd");
    if (rc == 0) box_note_command(id, cmd, value);   /* dernier ordre envoye */
    if (idx >= 0) {
        uint16_t cnt = 0;
        LOCK(); if (idx < s_nvolets && s_volets[idx].virt) cnt = s_volets[idx].virt_counter; UNLOCK();
        sync_pub_counter(serial, cnt);
        sync_pub_busy(serial, false);
        s_busy_until[idx] = 0; s_self_emit[idx] = false;
    }
    memprobe("volet-apres-sync");
    return rc;
}

/* ── Telecommandes connues, pour le portail cloud (docs/CLOUD.md, point 7) ──
 *   openprofalux/remote/<slug>/info  {"serial":"0x0000813","name":"...","used_by":"Chambre Parents"} (retenu)
 *   openprofalux/ignored/<slug>      {"serial":"0x0000813"} (retenu)
 * Message vide retenu = retiree (supprimee, ignoree, reacceptee). Plutot que d'appeler la publication a
 * chaque endroit qui change la liste ou ses volets (on en oublierait), la tache compare toutes les
 * REMOTES_SYNC_MS une empreinte de l'ensemble et ne republie que si elle a change. Sous LOCK. */
#define REMOTES_SYNC_MS 5000
#define REMOTE_SERIAL_DIGITS 7   /* serial d'une telecommande : 0x + 7 chiffres hexa (0x%07X), son slug = les chiffres */
static char     s_pub_remotes[SH_MAX_REMOTES][SH_SERIAL_LEN], s_pub_ignored[SH_MAX_IGNORED][SH_SERIAL_LEN];
static int      s_npub_remotes, s_npub_ignored;
static uint32_t s_remotes_sig;
static bool     s_remotes_force = true;

static uint32_t fnv(uint32_t h, const char *p) { for (; p && *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; } return (h ^ 0xff) * 16777619u; }

static void remotes_sync(void) {
    if (!s_mqtt_ready && !mqtt_cloud_is_connected()) return;   /* rien publie : on reessaiera */
    uint32_t h = 2166136261u;
    for (int i = 0; i < s_nremotes; i++) { h = fnv(h, s_remotes[i].serial); h = fnv(h, s_remotes[i].name); h = fnv(h, remote_user(s_remotes[i].serial)); }
    h = fnv(h, "|");
    for (int i = 0; i < s_nignored; i++) h = fnv(h, s_ignored[i]);
    if (!s_remotes_force && h == s_remotes_sig) return;
    s_remotes_force = false; s_remotes_sig = h;
    char topic[64];
    for (int i = 0; i < s_npub_remotes; i++) if (!remote_find(s_pub_remotes[i])) {
        snprintf(topic, sizeof(topic), "openprofalux/remote/%s/info", remote_slug(s_pub_remotes[i]));
        pub_defer(topic, "", 0, 1);
    }
    for (int i = 0; i < s_npub_ignored; i++) if (!ignored(s_pub_ignored[i])) {
        snprintf(topic, sizeof(topic), "openprofalux/ignored/%s", remote_slug(s_pub_ignored[i]));
        pub_defer(topic, "", 0, 1);
    }
    s_npub_remotes = 0;
    for (int i = 0; i < s_nremotes; i++) {
        const remote_t *r = &s_remotes[i];
        cJSON *o = cJSON_CreateObject();   /* cJSON : un nom avec guillemets ne casse pas le JSON */
        if (!o) continue;
        cJSON_AddStringToObject(o, "serial", r->serial);
        if (r->name[0]) cJSON_AddStringToObject(o, "name", r->name);
        const char *user = remote_user(r->serial);
        if (user) cJSON_AddStringToObject(o, "used_by", user);
        char *js = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        if (!js) continue;
        snprintf(topic, sizeof(topic), "openprofalux/remote/%s/info", remote_slug(r->serial));
        pub_defer(topic, js, 0, 1);
        free(js);
        strlcpy(s_pub_remotes[s_npub_remotes++], r->serial, SH_SERIAL_LEN);
    }
    s_npub_ignored = 0;
    for (int i = 0; i < s_nignored; i++) {
        char pl[48];
        snprintf(pl, sizeof(pl), "{\"serial\":\"%.*s\"}", SH_SERIAL_LEN - 1, s_ignored[i]);   /* serial normalise 0x%07X : rien a echapper */
        snprintf(topic, sizeof(topic), "openprofalux/ignored/%s", remote_slug(s_ignored[i]));
        pub_defer(topic, pl, 0, 1);
        strlcpy(s_pub_ignored[s_npub_ignored++], s_ignored[i], SH_SERIAL_LEN);
    }
}

static void bulk_spawn(void);   /* (defini plus bas) : annonces et republication demandees */
static void sched_retry_poll(void);   /* (defini plus bas) : nouvel essai des horaires */

/* ── Tache : suivi position + streaming du maintien ── */
static void tick_task(void *arg) {
    (void)arg;
    int save_ticks = 0, remotes_ticks = 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        bulk_spawn();     /* demande restee en attente faute de memoire : reessai (non bloquant) */
        sched_retry_poll();   /* publication des horaires perdue : nouvel essai a l'echeance */
        LOCK();
        int64_t now = esp_timer_get_time();
        for (int i = 0; i < s_nvolets; i++) {
            volet_t *v = &s_volets[i];
            if (v->dir == 0) continue;
            uint32_t travel = v->dir > 0 ? v->travel_up_ms : v->travel_down_ms;
            if (travel < 500) travel = 18000;   /* defaut si non calibre */
            float dms = (now - v->last_tick_us) / 1000.0f;
            v->last_tick_us = now;
            /* Convention : position = % de FERMETURE. 0 = ouvert (haut), 100 = ferme (bas).
             * Monter (dir=+1) DIMINUE la position ; descendre (dir=-1) l'augmente -> d'ou le -=. */
            v->position -= v->dir * (dms / travel) * 100.0f;
            if (v->position < 0) v->position = 0;
            if (v->position > 100) v->position = 100;
            /* cible atteinte ou butee -> stop (monter -> vers 0 ; descendre -> vers 100) */
            int reached = (v->dir > 0 && (v->position <= 0   || (v->target >= 0 && v->position <= v->target)))
                       || (v->dir < 0 && (v->position >= 100 || (v->target >= 0 && v->position >= v->target)));
            if (reached) {
                /* Butee calculee ici, sans l'annoncer. La publier en local evite que Home Assistant reste sur
                 * « ouverture » si l'autre boitier s'est tu en route. */
                if (v->follows) { rest(v); v->follows = false; }
                else if (!v->own_move) freeze(v);                                /* mouvement externe : on fige le suivi */
                else if (v->target > 0 && v->target < 100) do_stop(v);      /* notre commande vers une position INTERMEDIAIRE : STOP pour figer */
                else { v->dir = 0; v->target = -1; v->own_move = false; s_pos_dirty = true; note_led_here(v); radio_pause_rx(false); } /* pleine course : butee, own_move false, retenir la position */
            }
            /* sinon mouvement en cours : le moteur (le notre, lance par une rafale, ou l'externe)
             * tourne tout seul jusqu'au STOP / butee ; on integre juste la position sans re-emettre */
            /* publie l'etat HA quand la position (entiere) ou la direction change */
            if (reached || (int)(v->position + 0.5f) != v->pub_pos || v->dir != v->pub_dir)
                publish_volet_state(v);
        }
        if (++remotes_ticks * TICK_MS >= REMOTES_SYNC_MS) { remotes_ticks = 0; remotes_sync(); }   /* telecommandes connues (portail) */
        counters_share();   /* compteurs que le broker n'a pas rendus a la connexion */
        UNLOCK();
        pub_flush();   /* publie les changements de position/etat HORS LOCK */
        if (s_pos_dirty) { s_pos_dirty = false; LOCK(); save_cfg(); UNLOCK(); }   /* fige la nouvelle position en NVS (retenue au reboot) */
        /* sauvegarde periodique du dataset et du ring en SPIFFS (hors LOCK ; menage la flash : ~60 s si modifie) */
        if (++save_ticks * TICK_MS >= 60000) {
            save_ticks = 0;
            if (s_frames_dirty) save_frames();
            if (s_ring_dirty)   save_ring();   /* trames recentes rejouables persistees */
        }
    }
}

/* ── Apprentissage / calibration / nommage ── */
int shutters_learn_assign(const char *id, const char *action, const char *bits) {
    if (!id || !*id || !bits) return -1;
    LOCK();
    volet_t *v = get_or_create(id);
    if (!v) { UNLOCK(); return -1; }
    uint8_t btn = bits_button(bits);
    if      (!strcmp(action, "up"))   { strlcpy(v->up, bits, SH_BITS_LEN);   v->up_btn = btn; }
    else if (!strcmp(action, "down")) { strlcpy(v->down, bits, SH_BITS_LEN); v->down_btn = btn; }
    else if (!strcmp(action, "stop")) { strlcpy(v->stop, bits, SH_BITS_LEN); v->stop_btn = btn; }
    else { UNLOCK(); return -1; }
    /* memorise le serial de cette telecommande pour ce volet (sync position) */
    uint32_t ser = 0; if ((int)strlen(bits) >= 60) for (int i = 0; i < 28; i++) if (bits[32 + i] == '1') ser |= (1u << i);
    char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07X", (unsigned)ser);
    bool has = false;
    for (int i = 0; i < v->n_serials; i++) if (!strcmp(v->serials[i], shex)) { has = true; break; }
    if (!has && v->n_serials < SH_MAX_SERIALS) strlcpy(v->serials[v->n_serials++], shex, SH_SERIAL_LEN);
    save_cfg();
    announce_one(v);       /* (re)publie le cover HA des qu'il est appris */
    update_listening();    /* 1er volet appris -> allume l'ecoute pour le suivi de position */
    UNLOCK();
    pub_flush();
    return 0;
}

/* true si un volet virtuel utilise deja ce serial 0x067 (evite les conflits d'allocation de slot). */
bool shutters_virt_serial_used(uint32_t serial) {
    for (int i = 0; i < s_nvolets; i++)
        if (is_pfx_virt(&s_volets[i]) && s_volets[i].virt_serial == serial) return true;
    return false;
}
/* true si une télécommande ENTENDUE sur l'air (registre des captées, dont celles d'une passerelle tierce) porte
 * déjà ce serial. L'allocateur d'identité virtuelle l'exclut : il ne propose jamais une identité
 * déjà occupée par un tiers, sinon deux moteurs suivraient le même code roulant (collision KeeLoq)
 * et le moteur finirait par refuser nos émissions restées en arrière du compteur. Comparaison
 * numérique pour rester indépendant du format de la chaîne stockée. */
bool shutters_heard_serial_used(uint32_t serial) {
    for (int i = 0; i < s_nremotes; i++)
        if ((uint32_t)strtoul(s_remotes[i].serial, NULL, 16) == serial) return true;
    return false;
}
/* true si l'utilisateur a ignore cette telecommande (celle d'un voisin, le plus souvent). */
bool shutters_remote_ignored(uint32_t serial) {
    char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07X", (unsigned)serial);
    LOCK();
    bool on = ignored(shex);
    UNLOCK();
    return on;
}
/* Pour l'ecoute permanente (radio_set_known_serial) : true si ce serial est celui d'une
 * telecommande deja enregistree (et non ignoree). Appele par la tache radio, hors LOCK. */
static bool known_remote_serial(uint32_t serial) {
    char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07X", (unsigned)serial);
    LOCK();
    bool known = !ignored(shex) && shutters_heard_serial_used(serial);
    UNLOCK();
    return known;
}
bool shutters_virt_name_for_serial(uint32_t serial, char *out, size_t cap) {
    if (cap) out[0] = 0;
    for (int i = 0; i < s_nvolets; i++)
        if (is_pfx_virt(&s_volets[i]) && s_volets[i].virt_serial == serial) { strlcpy(out, s_volets[i].id, cap); return true; }
    return false;
}
/* Compteur roulant courant du volet virtuel Profalux de ce serial (0 si aucun). Sert a
 * resynchroniser l'identite d'enrolement sur la valeur reellement emise (toujours devant le moteur). */
uint16_t shutters_virt_counter_for_serial(uint32_t serial) {
    for (int i = 0; i < s_nvolets; i++)
        if (is_pfx_virt(&s_volets[i]) && s_volets[i].virt_serial == serial) return s_volets[i].virt_counter;
    return 0;
}

/* Un portail n'a rien a faire dans un horaire (l'ouvrir en ton absence). La regle est dans l'unite pure
 * (sched_target_kind, testee) : elle suit l'ordre partout ou il va (membres d'une centrale, suiveurs d'une
 * zone). Ici, on lui donne les volets, sous le verrou : les chaines de la table restent les leurs. */
sched_target_kind_t shutters_target_kind(const char *id) {
    sched_device_t devs[SH_MAX_VOLETS];
    LOCK();
    int n = s_nvolets;
    for (int i = 0; i < n; i++)
        devs[i] = (sched_device_t){ s_volets[i].id, s_volets[i].central, s_volets[i].type == TYPE_VOLET, s_volets[i].members };
    sched_target_kind_t k = sched_target_kind(devs, n, id);
    UNLOCK();
    return k;
}

/* Cree (ou convertit) un volet VIRTUEL a partir d'une identite 0x067 enrolee : il apparait
 * dans l'onglet Volets + en cover HA, et pilote le moteur par generation (compteur roulant). */
int shutters_create_virtual(const char *id, uint32_t serial, uint16_t counter) {
    if (!id || !*id) return -1;
    LOCK();
    volet_t *v = get_or_create(id);
    if (!v) { UNLOCK(); return -1; }
    v->virt = true;
    v->proto = VOLET_PROTO_PROFALUX;   /* seul generateur cable aujourd'hui */
    v->virt_serial = serial;
    v->virt_counter = counter;
    /* L'identite d'emission 0x067 NE VA PAS dans `serials` (= l'ensemble des VRAIES telecommandes
     * qui pilotent le moteur, pour le suivi de position). L'y melanger bloquait l'ajout d'une vraie
     * telecommande (garde-fou anti-melange). L'identite virtuelle est exposee a part (virt_serial). */
    char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07X", (unsigned)serial);
    /* Nomme quand meme l'identite virtuelle -> l'UI l'affiche par son NOM. */
    remote_t *rm = remote_add(shex);
    if (rm) strlcpy(rm->name, id, SH_ID_LEN);
    save_cfg();
    announce_one(v);
    UNLOCK();
    pub_flush();
    ESP_LOGW(TAG, "volet virtuel '%s' cree : identite 0x%07X cnt=%u",
             id, (unsigned)serial, counter);
    return 0;
}

/* Cree (ou convertit) un volet VIRTUEL Somfy RTS : contrairement au Profalux, pas de capture
 * d'identite, on choisit une adresse 24 bits. Le code roulant part a 1 et se persiste comme
 * le Profalux. L'appairage reel (commande PROG) se declenche ensuite depuis l'UI. */
sh_create_t shutters_create_virtual_somfy(const char *id, uint32_t address) {
    if (!id || !*id || !address || address > SOMFY_RTS_ADDR_MAX) return SH_CREATE_INVALID;
    if (strlen(id) >= SH_ID_LEN) return SH_CREATE_NAME_TOO_LONG;
    /* Une adresse Somfy ne doit JAMAIS ressembler a une identite Profalux 0x067 valide. Sinon un
     * ancien firmware (d'avant le champ `proto`) qui restaure ce volet le prendrait pour un volet
     * virtuel Profalux et emettrait une vraie trame 0x067 sur 868, pouvant commander un moteur
     * Profalux du meme foyer mixte. On refuse ces adresses a la source : le cas devient impossible,
     * y compris sur les firmwares deja deployes. */
    if (pfx_key_for_serial(address, NULL, NULL)) {
        ESP_LOGW(TAG, "volet Somfy '%s' refuse : adresse 0x%06X ressemble a une identite Profalux 0x067",
                 id, (unsigned)address);
        return SH_CREATE_INVALID;
    }
    LOCK();
    volet_t *v = find_volet(id);
    if (v) {
        bool same = v->virt && v->proto == VOLET_PROTO_SOMFY_RTS && v->virt_serial == address;
        UNLOCK();
        if (!same) ESP_LOGW(TAG, "volet Somfy '%s' refuse : nom deja pris", id);
        return same ? SH_CREATED : SH_CREATE_NAME_TAKEN;
    }
    v = get_or_create(id);
    if (!v) { UNLOCK(); return SH_CREATE_INVALID; }
    v->virt = true;
    v->proto = VOLET_PROTO_SOMFY_RTS;
    v->virt_serial = address;
    v->virt_counter = 1;
    save_cfg();
    announce_one(v);
    UNLOCK();
    pub_flush();
    ESP_LOGW(TAG, "volet Somfy '%s' cree : adresse 0x%06X", id, (unsigned)address);
    return SH_CREATED;
}

/* true si un volet virtuel porte deja cette identite : le compteur partage entre boitiers (MQTT) n'est
 * range que par elle, deux volets de protocoles differents s'y melangeraient. Appele sous LOCK. */
static bool virt_serial_taken(uint32_t serial) {
    for (int i = 0; i < s_nvolets; i++)
        if (s_volets[i].virt && s_volets[i].virt_serial == serial) return true;
    return false;
}

sh_create_t shutters_create_virtual_bubendorff(const char *id) {
    if (!id || !*id) return SH_CREATE_INVALID;
    if (strlen(id) >= SH_ID_LEN) return SH_CREATE_NAME_TOO_LONG;
    /* Sans radio a cette frequence, radio_tx_ook_pulses detournerait la radio active hors de sa bande. */
    if (cc1101_radio_for_khz(BUB_FREQ_KHZ) < 0) return SH_CREATE_NO_RADIO;
    LOCK();
    volet_t *v = find_volet(id);
    if (v) {   /* le meme volet, redemande (page rechargee pendant l'enrolement) : garde tel quel */
        const bool same = v->virt && v->proto == VOLET_PROTO_BUBENDORFF;
        UNLOCK();
        return same ? SH_CREATED : SH_CREATE_NAME_TAKEN;
    }
    v = get_or_create(id);
    if (!v) { UNLOCK(); return SH_CREATE_INVALID; }
    uint32_t source;
    /* Jamais une identite Profalux valide : un ancien firmware qui relirait cette fiche l'emettrait (meme regle que Somfy). */
    do source = BUB_SOURCE_PREFIX | (esp_random() & BUB_SOURCE_MASK);
    while (!(source & BUB_SOURCE_MASK) || virt_serial_taken(source) || pfx_key_for_serial(source, NULL, NULL));
    uint32_t seed;
    do seed = esp_random(); while (!seed);
    v->virt = true;
    v->proto = VOLET_PROTO_BUBENDORFF;
    v->virt_serial = source;
    v->virt_seed = seed;
    v->virt_counter = 0;   /* le premier appui presente l'emetteur */
    if (save_cfg() != ESP_OK) {
        cfg_model_remove(&s_model, (int)(v - s_volets));
        UNLOCK();
        return SH_CREATE_NOT_SAVED;
    }
    announce_one(v);
    UNLOCK();
    pub_flush();
    ESP_LOGW(TAG, "volet Bubendorff '%s' cree : source 0x%06X", id, (unsigned)source);
    return SH_CREATED;
}

/* Ne convertit jamais un appareil existant d'un autre protocole. */
bool shutters_has_room(void) {
    LOCK();
    const bool room = s_nvolets < SH_MAX_VOLETS;
    UNLOCK();
    return room;
}
int shutters_create_io_volet(const char *id, uint32_t src) {
    if (!id || !*id || strlen(id) >= SH_ID_LEN || src > 0xFFFFFF || !(src >> 16)) return -1;
    LOCK();
    volet_t *v = find_volet(id);
    if (v && (!v->virt || v->proto != VOLET_PROTO_IO || v->virt_serial != src)) {
        UNLOCK(); return -1;
    }
    bool created = v == NULL;
    if (!v) v = get_or_create(id);
    if (!v) { UNLOCK(); return -1; }
    v->virt = true;
    v->proto = VOLET_PROTO_IO;
    v->virt_serial = src;
    v->virt_counter = 0;   /* io_store est l'unique proprietaire du compteur io. */
    esp_err_t e = save_cfg();
    if (e == ESP_OK) announce_one(v);
    else if (created) cfg_model_remove(&s_model, (int)(v - s_volets));
    UNLOCK();
    pub_flush();
    return e == ESP_OK ? 0 : -1;
}

/* Cree (ou convertit) un appareil a REJEU BRUT : ni clone bit-string, ni virtuel. Les cadres
 * par commande arrivent ensuite par shutters_rejeu_capture. `type` = dev_type_t (portail/volet). */
int shutters_create_rejeu(const char *id, uint8_t type) {
    if (!id || !*id) return -1;
    LOCK();
    volet_t *v = get_or_create(id);
    if (!v) { UNLOCK(); return -1; }
    v->virt = false;
    v->type = type;
    save_cfg();
    announce_one(v);
    UNLOCK();
    pub_flush();
    ESP_LOGW(TAG, "appareil rejeu brut '%s' cree (type %u)", id, type);
    return 0;
}

/* Corrige le type (dev_type_t) d'un appareil DEJA cree, sans reenroler ni recapturer : l'id,
 * l'identite, le compteur et les captures restent. Sert a reparer un type mal attribue. */
int shutters_set_type(const char *id, uint8_t type) {
    if (!id || !*id || type > TYPE_PORTAIL) return -1;   /* borne sur dev_type_t declare */
    LOCK();
    volet_t *v = find_volet(id);
    if (!v) { UNLOCK(); return -1; }
    v->type = type;
    save_cfg();
    announce_one(v);   /* republie l'entite (un libelle HA peut dependre du type) */
    UNLOCK();
    pub_flush();
    ESP_LOGW(TAG, "appareil '%s' : type change en %u", id, type);
    return 0;
}

/* Capture le cadre OOK brut d'UNE commande (cmd = "up"/"stop"/"down") sur la radio `radio` et
 * le range dans l'appareil. La capture (~15 s, mutex radio) se fait HORS du LOCK shutters ; le
 * rangement + sauvegarde sous LOCK. Rend le nombre d'impulsions (>0), <=0 si rien / erreur. */
int shutters_rejeu_capture(const char *id, const char *cmd, int radio, uint32_t freq_khz) {
    if (!id || !*id || !cmd || !*cmd) return -1;
    static uint8_t  lvl[REJEU_MAX_PULSES];
    static uint16_t us[REJEU_MAX_PULSES];
    int8_t rssi = 0;
    int n = radio_capture_raw_on_freq(radio, freq_khz, 15000, lvl, us, REJEU_MAX_PULSES, &rssi);
    if (n < 2) { ESP_LOGW(TAG, "rejeu capture '%s' cmd=%s : rien (rc=%d)", id, cmd, n); return n <= 0 ? n : -1; }
    const char *band = NULL; uint32_t carrier = 0, cur = 0, low = 0, high = 0; uint8_t pn = 0, ver = 0;
    cc1101_radio_info(radio, &band, &carrier, &cur, &low, &high, &pn, &ver);
    uint32_t freq = freq_khz ? freq_khz : (cur ? cur : carrier);   /* freq du profil de marque si fournie, sinon porteuse de la radio */
    LOCK();
    volet_t *v = find_volet(id);
    int rc = v ? rejeu_store(v, cmd, freq, lvl, us, n) : -1;
    if (rc == 0) save_cfg();
    UNLOCK();
    if (rc != 0) return -1;
    ESP_LOGW(TAG, "rejeu capture '%s' cmd=%s : %d impulsions a %u kHz, RSSI %d dBm", id, cmd, n, (unsigned)freq, rssi);
    return n;
}

/* ZONE : fixe les suiveurs d'un volet appris (CSV d'ids, "" = plus aucun).
 * Suiveurs : des volets simples existants, ni la zone elle-meme, ni une centrale,
 * ni une autre zone. Une zone ne peut pas non plus etre elle-meme suiveuse.
 * *why recoit la raison d'un refus. */
int shutters_set_followers(const char *id, const char *members_csv, const char **why) {
    const char *err = NULL;
    if (!id || !*id) { if (why) *why = "volet inconnu"; return -1; }
    LOCK();
    volet_t *v = find_volet(id), *z;
    char mid[SH_ID_LEN];
    bool any = false;
    if (!v) err = "volet inconnu";
    else if (v->central) err = "une centrale ne peut pas etre une zone";
    else for (const char *p = cfg_members_next(members_csv, mid); p && !err; p = cfg_members_next(p, mid)) {
        volet_t *m = find_volet(mid);
        if (!m) err = "suiveur inconnu";
        else if (m == v) err = "une zone ne peut pas se suivre elle-meme";
        else if (m->central) err = "une centrale ne peut pas etre suiveuse";
        else if (is_zone(m)) err = "une zone ne peut pas etre suiveuse";
        any = true;
    }
    if (!err && any && (z = zone_of(v)) && z != v) err = "ce volet suit une zone, il ne peut pas en etre une";
    if (!err && cfg_volet_set_members(v, members_csv) != 0) err = "trop de suiveurs";
    if (err) {
        UNLOCK();
        ESP_LOGW(TAG, "zone '%s' refusee : %s", id, err);
        if (why) *why = err;
        return -1;
    }
    save_cfg();
    announce_one(v);   /* zone <-> volet simple : la position apparait ou disparait dans HA */
    ESP_LOGW(TAG, "zone '%s' : suiveurs=[%s]", id, v->members ? v->members : "");
    UNLOCK();
    pub_flush();
    return 0;
}

/* Change les MEMBRES d'une centrale existante (portail cloud) : chacun existe, n'est ni elle-meme ni une
 * centrale (une centrale ne diffuse pas a une autre). Rien d'autre ne change (position, nom...). *why
 * recoit la raison d'un refus. */
int shutters_set_central_members(const char *id, const char *members_csv, const char **why) {
    const char *err = NULL;
    LOCK();
    volet_t *v = id ? find_volet(id) : NULL;
    char mid[SH_ID_LEN];
    if (!v || !v->central) err = "centrale inconnue";
    else for (const char *p = cfg_members_next(members_csv, mid); p && !err; p = cfg_members_next(p, mid)) {
        volet_t *m = find_volet(mid);
        if (!m) err = "membre inconnu";
        else if (m == v) err = "une centrale ne peut pas se contenir";
        else if (m->central) err = "une centrale ne peut pas etre membre";
    }
    if (!err && cfg_volet_set_members(v, members_csv) != 0) err = "trop de membres";
    if (err) {
        UNLOCK();
        ESP_LOGW(TAG, "centrale '%s' refusee : %s", id ? id : "?", err);
        if (why) *why = err;
        return -1;
    }
    save_cfg();
    ESP_LOGW(TAG, "centrale '%s' : membres=[%s]", id, v->members ? v->members : "");
    UNLOCK();
    return 0;
}

/* Cree/convertit une CENTRALE : commande diffusee a un groupe de volets (members_csv = "id1,id2,..."). */
int shutters_create_central(const char *id, const char *members_csv) {
    if (!id || !*id) return -1;
    LOCK();
    int before = s_nvolets;
    volet_t *v = get_or_create(id);
    if (!v) { UNLOCK(); return -1; }
    /* Liste refusee plutot que tronquee (trop longue, ou plus de memoire) : un
     * membre coupe ne recevrait plus rien. Rien ne change, pas meme un volet cree. */
    if (cfg_volet_set_members(v, members_csv) != 0) {
        if (s_nvolets > before) cfg_model_remove(&s_model, s_nvolets - 1);
        UNLOCK();
        ESP_LOGE(TAG, "centrale '%s' refusee : liste de membres de %u o (plus de %d, ou plus de memoire)",
                 id, members_csv ? (unsigned)strlen(members_csv) : 0u, SH_MEMBERS_LEN - 1);
        return -1;
    }
    v->central = true; v->virt = false;
    v->position = 50; v->dir = 0; v->target = -1;
    save_cfg();
    announce_one(v);
    ESP_LOGW(TAG, "centrale '%s' creee : membres=[%s]", id, v->members ? v->members : "");
    UNLOCK();
    pub_flush();
    return 0;
}

/* Champs (bits + bouton) d'une action pour un volet. NULL si action inconnue. */
static char *action_bits(volet_t *v, const char *a, uint8_t **btn) {
    if (!strcmp(a, "up"))   { *btn = &v->up_btn;   return v->up; }
    if (!strcmp(a, "stop")) { *btn = &v->stop_btn; return v->stop; }
    if (!strcmp(a, "down")) { *btn = &v->down_btn; return v->down; }
    return NULL;
}

/* Permute deux commandes apprises (corrige une trame rangee dans le mauvais slot,
 * sans avoir a re-presser la telecommande). Si la cible est vide, revient a un deplacement. */
int shutters_reassign(const char *id, const char *from, const char *to) {
    if (!id || !from || !to) return -1;
    if (!strcmp(from, to)) return 0;
    LOCK();
    volet_t *v = find_volet(id);
    if (!v) { UNLOCK(); return -1; }
    uint8_t *fb, *tb; char *fbits = action_bits(v, from, &fb), *tbits = action_bits(v, to, &tb);
    if (!fbits || !tbits) { UNLOCK(); return -1; }
    char tmp[SH_BITS_LEN]; uint8_t tmpb;
    strlcpy(tmp, tbits, SH_BITS_LEN); tmpb = *tb;
    strlcpy(tbits, fbits, SH_BITS_LEN); *tb = *fb;
    strlcpy(fbits, tmp, SH_BITS_LEN); *fb = tmpb;
    save_cfg();
    announce_one(v);
    UNLOCK();
    pub_flush();
    ESP_LOGW(TAG, "reaffectation '%s' %s <-> %s", id, from, to);
    return 0;
}

int shutters_adopt(const char *id, const char *action, const char *serial, uint32_t hop) {
    if (!id || !action || !serial) return -1;
    char bits[SH_BITS_LEN] = {0};
    LOCK();
    for (int k = 0; k < s_rf_n; k++) {
        rfrec_t *r = &s_rf[k];
        if (r->serial[0] && r->proto == RX_DEC_KEELOQ && !strcmp(r->serial, serial) && r->hop == hop) {   /* reconstruit les 66 bits */
            build_frame_bits(bits, (uint32_t)strtoul(serial, NULL, 16), r->button, hop); break;
        }
    }
    UNLOCK();
    if (!bits[0]) return -1;
    return shutters_learn_assign(id, action, bits);   /* prend son propre LOCK */
}

/* Affecte a un volet les commandes d'une telecommande deja captee : pour chaque commande, la trame la plus
 * recente de ce serial dans le journal RF (boutons PFX_BTN_*). Les commandes absentes du journal restent a
 * apprendre. *learned recoit "up,stop,down" (celles trouvees). Coeur commun de la creation et de
 * l'association : une seule lecture du journal. */
static int assign_from_journal(const char *id, const char *serial, char *learned, size_t cap, const char **why) {
    char bits[PFX_MOVE_COUNT][SH_BITS_LEN] = {{0}};
    LOCK();
    /* du plus recent au plus ancien : s_rfhead est la prochaine place libre de l'anneau */
    for (int k = 1; k <= s_rf_n; k++) {
        rfrec_t *r = &s_rf[(s_rfhead - k + s_rf_n) % s_rf_n];
        if (!r->serial[0] || r->proto != RX_DEC_KEELOQ || strcmp(r->serial, serial)) continue;
        for (int c = 0; c < PFX_MOVE_COUNT; c++)
            if (!bits[c][0] && r->button == PFX_MOVES[c].button)
                build_frame_bits(bits[c], (uint32_t)strtoul(serial, NULL, 16), r->button, r->hop);
    }
    UNLOCK();
    if (!bits[0][0] && !bits[1][0] && !bits[2][0]) { *why = "aucune trame ▲ ■ ▼ de cette telecommande dans le journal RF"; return -1; }
    for (int c = 0; c < PFX_MOVE_COUNT; c++) {
        if (!bits[c][0]) continue;
        if (shutters_learn_assign(id, PFX_MOVES[c].action, bits[c]) != 0) { *why = "affectation au volet impossible"; return -1; }
        if (cap) { if (learned[0]) strlcat(learned, ",", cap); strlcat(learned, PFX_MOVES[c].action, cap); }
    }
    return 0;
}

/* Cree un volet a partir d'une telecommande deja captee (Telecommandes > Liste). Refuse un nom deja pris :
 * on ne reecrit pas un volet existant. */
int shutters_create_volet_from_remote(const char *id, const char *serial, char *learned, size_t cap, const char **why) {
    *why = NULL; if (cap) learned[0] = 0;
    if (!id || !*id) { *why = "nom manquant"; return -1; }
    if (!serial || !*serial) { *why = "serial manquant"; return -1; }
    LOCK();
    bool taken = find_volet(id) != NULL;
    UNLOCK();
    if (taken) { *why = "un volet porte deja ce nom"; return -1; }
    if (assign_from_journal(id, serial, learned, cap, why) != 0) return -1;
    LOCK();
    remote_t *rm = remote_find(serial);
    if (rm && !rm->name[0]) { strlcpy(rm->name, id, SH_ID_LEN); save_cfg(); }   /* nomme la telecommande comme le volet */
    UNLOCK();
    ESP_LOGW(TAG, "volet '%s' cree depuis la telecommande %s (journal RF) : %s", id, serial, learned);
    return 0;
}

/* Associe une telecommande deja captee a un volet enrole EXISTANT (telecommande virtuelle Profalux), pour
 * suivre sa position quand la vraie telecommande le manoeuvre (issue #159). Le volet continue d'emettre
 * avec son identite virtuelle : les trames rangees ne servent qu'au suivi. Refuse un volet clone ou
 * rejoue, dont elles remplaceraient les commandes emises. */
int shutters_attach_remote(const char *id, const char *serial, char *learned, size_t cap, const char **why) {
    *why = NULL; if (cap) learned[0] = 0;
    if (!id || !*id) { *why = "volet manquant"; return -1; }
    if (!serial || !*serial) { *why = "serial manquant"; return -1; }
    LOCK();
    volet_t *v = find_volet(id);
    bool known = v != NULL, enrolled = v && is_pfx_virt(v);
    UNLOCK();
    if (!known) { *why = "volet inconnu"; return -1; }
    if (!enrolled) { *why = "ce volet n'est pas une telecommande virtuelle Profalux"; return -1; }
    if (assign_from_journal(id, serial, learned, cap, why) != 0) return -1;
    ESP_LOGW(TAG, "telecommande %s associee au volet '%s' (journal RF) : %s", serial, id, learned);
    return 0;
}

int shutters_calibrate(const char *id, uint32_t up_ms, uint32_t down_ms) {
    LOCK();
    volet_t *v = find_volet(id);
    if (!v) { UNLOCK(); return -1; }
    v->travel_up_ms = up_ms; v->travel_down_ms = down_ms;
    save_cfg();
    UNLOCK();
    return 0;
}
int shutters_set_orientation(const char *id, int orientation) {
    LOCK();
    volet_t *v = find_volet(id);
    if (!v) { UNLOCK(); return -1; }
    v->orientation = (orientation < 0) ? -1 : (orientation % 360);   /* azimut facade (-1 = non defini) */
    save_cfg();
    UNLOCK();
    return 0;
}

/* Ecrit les parametres d'emission PAR APPAREIL dans la fiche (etage 2, issue #111). Appele au save
 * d'un enrolement (valeurs resolues depuis le profil) et a l'edition du panneau avance. Sentinelles :
 * freq_khz/te_us a 0 = heriter du defaut ; tx_rpt/tx_rmt = tx_override_t (0 heriter, 1 off, 2 on).
 * marque=NULL laisse la provenance inchangee. Une valeur < 0 ou > plafond est ignoree (garde l'actuelle). */
int shutters_set_tx_params(const char *id, uint32_t freq_khz, uint32_t te_us,
                           int rpt, int rmt, int frame_bits, const char *marque) {
    LOCK();
    volet_t *v = find_volet(id);
    if (!v) { UNLOCK(); return -1; }
    v->freq_khz = freq_khz;                                  /* 0 = heriter */
    v->te_us    = (te_us && !tx_te_accepted(te_us)) ? v->te_us : te_us;   /* hors plage HCS300 : on garde */
    if (rpt >= TXOVR_INHERIT && rpt <= TXOVR_ON) v->tx_rpt = (uint8_t)rpt;
    if (rmt >= TXOVR_INHERIT && rmt <= TXOVR_ON) v->tx_rmt = (uint8_t)rmt;
    if (frame_bits == 56 || frame_bits == 80) v->frame_bits = (uint8_t)frame_bits;   /* Somfy ; autre = inchange */
    if (marque) strlcpy(v->marque, marque, SH_ID_LEN);
    save_cfg();
    UNLOCK();
    return 0;
}

/* Edition PAR APPAREIL du profil io capte (panneau avance : voir ET modifier les releves). On repart de
 * la cle deja persistee (jamais reecrite) et du compteur courant ; seul le profil (cibles, charges utiles,
 * basse conso, fabricant, statut) est remplace par les valeurs editees. L'appelant a deja valide/parse le
 * hexa. Rend 0, -1 si volet introuvable/non io, -2 si pas de cle (volet pas encore appaire). */
int shutters_set_io_profile(const char *id, const io_profile_t *p) {
    if (!p) return -1;
    LOCK();
    volet_t *v = find_volet(id);
    if (!v || v->proto != VOLET_PROTO_IO) { UNLOCK(); return -1; }
    uint32_t serial = v->virt_serial;
    UNLOCK();
    uint8_t src3[3] = { (uint8_t)(serial >> 16), (uint8_t)(serial >> 8), (uint8_t)serial };
    uint8_t key[16];
    if (!io_store_get_key(src3, key)) return -2;         /* pas encore appaire : rien a editer */
    memset(key, 0, sizeof key);
    return radio_io_set_profile(src3, p) ? 0 : -1;       /* sous le mutex radio : un ordre peut partir en meme temps */
}

/* Renomme un volet : change son id ET met a jour toutes les references (membres de centrale, suiveurs
 * de zone). L'id sert d'identifiant partout, dont le slug MQTT/Home Assistant : on retire l'ancienne
 * entite HA (ancien slug) et on publie la nouvelle. Cote HA, une NOUVELLE entite apparait, l'ancienne
 * devient indisponible : c'est inherent au renommage d'un nom qui sert d'identifiant. */
int shutters_rename_volet(const char *old_id, const char *new_id) {
    if (!old_id || !new_id || !new_id[0]) return -1;
    if (strchr(new_id, ','))        return -2;   /* virgule = separateur de membres */
    if (strlen(new_id) >= SH_ID_LEN) return -5;   /* refuse plutot que tronquer en silence */
    LOCK();
    volet_t *v = find_volet(old_id);
    if (!v)                      { UNLOCK(); return -3; }
    if (!strcmp(old_id, new_id)) { UNLOCK(); return 0; }   /* inchange */
    if (find_volet(new_id))      { UNLOCK(); return -4; }   /* collision */
    clear_one(v);   /* retire l'ancienne entite HA (ancien slug) AVANT de changer l'id */
    /* Remplace old_id par new_id dans toutes les listes de membres (centrales ET zones). */
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *c = &s_volets[i];
        if (!c->members || !in_members(c->members, old_id)) continue;
        char buf[SH_MEMBERS_LEN]; int p = 0; char mid[SH_ID_LEN]; bool ok = true;
        for (const char *q = cfg_members_next(c->members, mid); q; q = cfg_members_next(q, mid)) {
            const char *use = strcmp(mid, old_id) ? mid : new_id;
            int w = snprintf(buf + p, sizeof(buf) - (size_t)p, "%s%s", p ? "," : "", use);
            if (w < 0 || p + w >= (int)sizeof(buf)) { ok = false; break; }
            p += w;
        }
        if (ok) cfg_volet_set_members(c, buf);
    }
    strlcpy(v->id, new_id, SH_ID_LEN);
    /* L'IDENTITE affichee = le nom du remote. Elle doit suivre le volet : on renomme le/les remotes
     * qui portaient l'ancien nom (identite virtuelle, ou telecommandes clonees nommees comme lui).
     * Un remote nomme autrement (choisi a la main) n'est PAS touche. */
    char shex[SH_SERIAL_LEN];
    if (v->virt) {
        /* L'identite virtuelle EST le volet : son nom suit TOUJOURS (sans garde), meme s'il avait
         * derive (ancien renommage sous un firmware qui ne la mettait pas a jour). */
        snprintf(shex, sizeof(shex), "0x%07X", (unsigned)v->virt_serial);
        remote_t *rm = remote_find(shex);
        if (rm) { strlcpy(rm->name, new_id, SH_ID_LEN); announce_batt(rm); }
    }
    for (int si = 0; si < v->n_serials; si++) {
        remote_t *rm = remote_find(v->serials[si]);
        if (rm && !strcmp(rm->name, old_id)) { strlcpy(rm->name, new_id, SH_ID_LEN); announce_batt(rm); }
    }
    announce_one(v);   /* publie la nouvelle entite HA (nouveau slug) */
    save_cfg();
    UNLOCK();
    pub_flush();       /* pousse retrait + annonce MQTT hors LOCK */
    return 0;
}
/* Applique un ordre d'affichage : ids_csv = liste d'ids separes par des virgules,
 * dans l'ordre voulu. Chaque volet nomme recoit son rang ; ceux qui ne sont pas
 * dans la liste passent a -1 (affiches en fin, dans leur ordre de creation).
 *
 * N'affecte QUE l'affichage de l'UI web : aucun impact sur la radio, le pilotage,
 * la position ou la decouverte Home Assistant. Une seule ecriture NVS, a la
 * demande de l'utilisateur (jamais pendant un mouvement). */
int shutters_set_order(const char *ids_csv) {
    if (!ids_csv) return -1;
    /* Copie de travail (strtok_r modifie sa chaine) a la taille de la liste :
     * un tampon fixe de 384 octets la tronquait au-dela. Sur
     * le tas : rien de plus sur la pile de la tache HTTP. */
    char *buf = strdup(ids_csv);
    if (!buf) return -1;
    LOCK();
    for (int i = 0; i < s_nvolets; i++) s_volets[i].order = -1;   /* remise a plat */
    int rank = 0;
    char *sv = NULL;
    for (char *tok = strtok_r(buf, ",", &sv); tok; tok = strtok_r(NULL, ",", &sv)) {
        while (*tok == ' ') tok++;
        volet_t *v = find_volet(tok);
        if (v) v->order = rank++;
    }
    save_cfg();
    UNLOCK();
    free(buf);
    ESP_LOGI(TAG, "ordre d'affichage mis a jour (%d volets ranges)", rank);
    return 0;
}

/* Place un volet au rang `rank` (1..N) de l'ordre d'affichage et renumerote les autres, dans l'ordre
 * qu'ils avaient (les non ranges a la suite, dans leur ordre de creation). Portail : un rang par
 * appareil, plutot que la liste entiere de l'interface locale. */
int shutters_set_rank(const char *id, int rank) {
    if (rank < 1) return -1;
    LOCK();
    volet_t *target = find_volet(id);
    if (!target) { UNLOCK(); return -1; }
    int idx[SH_MAX_VOLETS], n = 0;
    for (int i = 0; i < s_nvolets; i++) if (&s_volets[i] != target) idx[n++] = i;
    /* tri stable par ordre actuel (non ranges en fin) : insertion, n <= SH_MAX_VOLETS */
    for (int a = 1; a < n; a++) {
        int k = idx[a], b = a - 1;
        int ok = s_volets[k].order < 0 ? 1 << 20 : s_volets[k].order;
        while (b >= 0) {
            int ob = s_volets[idx[b]].order < 0 ? 1 << 20 : s_volets[idx[b]].order;
            if (ob <= ok) break;
            idx[b + 1] = idx[b]; b--;
        }
        idx[b + 1] = k;
    }
    int pos = rank - 1 > n ? n : rank - 1;
    int r = 0;
    for (int i = 0; i <= n; i++) {
        if (i == pos) target->order = r++;
        if (i < n) s_volets[idx[i]].order = r++;
    }
    save_cfg();
    UNLOCK();
    ESP_LOGI(TAG, "'%s' au rang %d", id, pos + 1);
    return 0;
}

int shutters_remote_name(const char *serial, const char *name) {
    if (!serial || !*serial) return -1;
    LOCK();
    remote_t *rm = remote_add(serial);
    if (rm) { strlcpy(rm->name, name, SH_ID_LEN); save_cfg(); announce_batt(rm); }   /* nommee : capteur pile annonce ; nom vide : entite retiree */
    UNLOCK();
    pub_flush();
    return rm ? 0 : -1;   /* -1 : liste pleine */
}

/* Supprime une telecommande de la liste (bouton UI). Refuse si un volet s'en sert : il faut
 * d'abord supprimer ou reapprendre ce volet. Elle reviendra si elle est de nouveau captee. */
int shutters_delete_remote(const char *serial, const char **why) {
    *why = NULL;
    if (!serial || !*serial) { *why = "serial manquant"; return -1; }
    LOCK();
    int idx = -1;
    for (int i = 0; i < s_nremotes; i++) if (!strcmp(s_remotes[i].serial, serial)) { idx = i; break; }
    const char *user = idx >= 0 ? remote_user(serial) : NULL;
    static char msg[SH_ID_LEN + 40];
    if (idx < 0) *why = "telecommande inconnue";
    else if (user) { snprintf(msg, sizeof(msg), "utilisee par le volet %s", user); *why = msg; }
    else { remote_remove(idx); save_cfg(); s_frames_dirty = true; }
    UNLOCK();
    if (*why) return -1;
    save_frames();   /* tout de suite : sinon son jeu de trames la recreerait au prochain boot */
    ESP_LOGW(TAG, "telecommande %s supprimee", serial);
    return 0;
}

/* Ignore une telecommande : la retire de la liste (refuse si un volet s'en sert, comme la
 * suppression) et n'enregistre plus ses trames. Un serial absent de la liste (saisi a la main)
 * est simplement ajoute aux ignorees. Serial normalise en 0x%07X. */
int shutters_ignore_remote(const char *serial, const char **why) {
    *why = NULL;
    char *end = NULL;
    unsigned long v = serial ? strtoul(serial, &end, 16) : 0;
    if (!serial || !*serial || *end || v == 0 || v > 0xFFFFFFFUL) { *why = "serial invalide (0x + 7 chiffres hexa)"; return -1; }
    char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07lX", v);
    LOCK();
    const char *user = remote_user(shex);
    static char msg[SH_ID_LEN + 40];
    if (user) { snprintf(msg, sizeof(msg), "utilisee par le volet %s", user); *why = msg; }
    else if (!ignored(shex) && s_nignored >= SH_MAX_IGNORED) *why = "liste des telecommandes ignorees pleine";
    else {
        if (!ignored(shex)) { strlcpy(s_ignored[s_nignored++], shex, SH_SERIAL_LEN); ignore_save(); }
        for (int i = 0; i < s_nremotes; i++) if (!strcmp(s_remotes[i].serial, shex)) {
            remote_remove(i); save_cfg(); s_frames_dirty = true; break;
        }
    }
    UNLOCK();
    if (*why) return -1;
    save_frames();
    ESP_LOGW(TAG, "telecommande %s ignoree", shex);
    return 0;
}
int shutters_unignore_remote(const char *serial) {
    int rc = -1;
    LOCK();
    for (int i = 0; i < s_nignored; i++) if (!strcasecmp(s_ignored[i], serial ? serial : "")) {
        memmove(s_ignored[i], s_ignored[i + 1], (size_t)(s_nignored - i - 1) * SH_SERIAL_LEN);
        s_nignored--; ignore_save(); rc = 0; break;
    }
    UNLOCK();
    if (rc == 0) ESP_LOGI(TAG, "telecommande %s n'est plus ignoree", serial);
    return rc;
}

/* Purge UNIQUE (cle NVS cfg/rem_purge) des telecommandes sans nom qu'aucun volet n'utilise :
 * les fantomes enregistres avant la confirmation des trames (issue #39). Une vraie telecommande
 * purgee revient d'elle-meme a son prochain appui. Au boot, apres load_cfg/load_frames. */
static void purge_ghost_remotes_once(void) {
    nvs_handle_t h; uint8_t done = 0;
    if (nvs_open("cfg", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_get_u8(h, "rem_purge", &done);
    if (!done) {
        int n = 0;
        for (int i = 0; i < s_nremotes; ) {
            if (!s_remotes[i].name[0] && !remote_user(s_remotes[i].serial)) {
                ESP_LOGW(TAG, "purge : telecommande %s sans nom ni volet retiree", s_remotes[i].serial);
                remote_remove(i); n++;
            } else i++;
        }
        if (n) { save_cfg(); save_frames(); }
        nvs_set_u8(h, "rem_purge", 1); nvs_commit(h);
        ESP_LOGI(TAG, "purge unique des telecommandes fantomes : %d retiree(s)", n);
    }
    nvs_close(h);
}

/* ══ FONCTION 1 : Dataset slide (option MQTT "capture toutes les trames") ══
 * Publie un hop UNIQUEMENT s'il n'est pas deja dans le set enregistre de ce serial.
 * Sert a collecter les 65536 hops distincts pour l'attaque slide-MITM. Appele sous LOCK. */
static void dataset_log_frame(const char *shex, uint8_t button, uint32_t hop, int8_t rssi, uint32_t t) {
    remote_t *rm = NULL;
    for (int i = 0; i < s_nremotes; i++) if (!strcmp(s_remotes[i].serial, shex)) { rm = &s_remotes[i]; break; }
    if (!rm) return;
    bool is_new = true;
    if (rm->nhops && rm->last_hop == hop) is_new = false;                      /* fast-path maintien */
    else for (int i = 0; i < rm->nhops; i++) if (rm->hops[i].hop == hop) { is_new = false; break; }
    rm->last_hop = hop;
    if (!is_new) return;                                                       /* deja enregistre -> rien */
    /* ajoute au set (croissance bornee a s_hops_cap) */
    if (rm->nhops >= rm->caphops && rm->caphops < s_hops_cap) {
        uint16_t nc = rm->caphops ? (uint16_t)(rm->caphops * 2) : 32;
        if (nc > s_hops_cap) nc = s_hops_cap;
        dframe_t *np = realloc(rm->hops, (size_t)nc * sizeof(dframe_t));
        if (np) { rm->hops = np; rm->caphops = nc; }
    }
    if (rm->nhops < rm->caphops) { rm->hops[rm->nhops++] = (dframe_t){ .hop = hop, .t = t, .button = button }; s_frames_dirty = true; }
    /* Plus de publication frames/<serial> ni /count : une seule structure MQTT = l'anneau frames/log/<n>.
     * Le dataset slide (hops distincts) reste construit ici en RAM/NVS pour l'export /api/frames. */
}

/* ══ FONCTION 2 : Suivi de position via telecommandes ENREGISTREES ══
 * Independante de l'option MQTT : des qu'un volet a appris ce serial+bouton, on suit
 * sa position quand la VRAIE telecommande l'actionne. Appele sous LOCK.
 * def_up/def_down/def_stop : les boutons du PROTOCOLE de la trame (Somfy : SOMFY_RTS_CMD_*), pris quand
 * le volet ne declare pas les siens ; 0 = aucun (KeeLoq : les boutons appris sur le volet seulement).
 * moved : le volet que l'appui a mis en mouvement, pour l'ecran du mikroBUS (id vide si aucun ;
 * action BOX_ACTION_OPEN ou _CLOSE). Une telecommande GENERALE en bouge plusieurs : regle
 * simple, l'ecran montre le PREMIER mis en mouvement, dans l'ordre de la configuration. */
typedef struct { char id[SH_ID_LEN]; box_action_t action; } moved_t;
static void note_moved(moved_t *moved, const volet_t *v, box_action_t action) {
    if (moved->id[0]) return;   /* le premier garde l'ecran */
    strlcpy(moved->id, v->id, sizeof moved->id);
    moved->action = action;
}
/* Un ordre de la vraie telecommande sur UN volet : +1 monter, -1 descendre, 0 stop. Commun a tous les protocoles.
 * maybe_echo : la trame peut etre la notre (un volet clone rejoue le serial de sa telecommande). */
static void track_remote_order(volet_t *v, int dir, bool maybe_echo, moved_t *moved) {
    /* Un appui isole (murale Eveno) est livre en differe : plus ancien que le dernier applique a ce
     * volet, il relancerait le suivi d'un moteur deja arrete (revue Codex de la PR #196). */
    if (!rx_press_newer(&v->press_us, radio_last_rx_press_us())) return;
    /* Profalux = appui + stop : ▲/▼ lance le moteur vers la butee, STOP le fige.
     * On demarre le suivi au 1er appui (repetitions du burst ignorees), on fige au STOP. */
    if (dir == 0) {
        /* Toujours, meme si la zone est deja a l'arret : un suiveur plus lent qu'elle roule
         * encore quand elle a atteint sa butee estimee, et le STOP de la piece l'arrete aussi.
         * zone_follow ne fige que les suiveurs en mouvement : les repetitions sont sans effet. */
        zone_follow(v, 0);
        /* Publie ici : tick_task ne regarde plus un volet arrete, l'etat resterait sur « ouverture ». */
        if (v->dir != 0) { freeze(v); publish_volet_state(v); }
        return;
    }
    /* v->own_move : notre propre echo (meme serial rejoue) -> ignore. */
    if ((v->own_move && maybe_echo) || v->dir == dir) return;
    if (dir > 0) { track_move(v, +1); zone_follow(v, +1); note_moved(moved, v, BOX_ACTION_OPEN); }
    else         { track_move(v, -1); zone_follow(v, -1); note_moved(moved, v, BOX_ACTION_CLOSE); }
}
static bool has_serial(const volet_t *v, const char *shex) {
    for (int j = 0; j < v->n_serials; j++) if (!strcmp(v->serials[j], shex)) return true;
    return false;
}
static void track_shutter_position(const char *shex, uint8_t button, uint8_t def_up, uint8_t def_down, uint8_t def_stop,
                                   moved_t *moved) {
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *v = &s_volets[i];
        if (v->proto == VOLET_PROTO_IO || !has_serial(v, shex)) continue;   /* une adresse io n'est pas un serial : track_io_position */
        const uint8_t up_btn = v->up_btn ? v->up_btn : def_up;
        const uint8_t down_btn = v->down_btn ? v->down_btn : def_down;
        const uint8_t stop_btn = v->stop_btn ? v->stop_btn : def_stop;
        if      (stop_btn && button == stop_btn) track_remote_order(v, 0, true, moved);
        else if (up_btn && button == up_btn)     track_remote_order(v, +1, true, moved);
        else if (down_btn && button == down_btn) track_remote_order(v, -1, true, moved);
        /* PAS de break : un meme serial (telecommande GENERALE) peut piloter plusieurs volets
         * -> on met a jour l'etat de TOUS les volets qui portent ce serial (sync HA correcte). */
    }
}

static void io_src_of(uint32_t serial, uint8_t src[3]);
/* Trame io entendue par l'ecoute permanente : la telecommande d'origine d'un volet io (associee a l'appairage ou par
 * shutters_io_attach) fait suivre sa position. L'action se lit dans le profil du volet. Toute autre trame (balise
 * d'un moteur, telecommande d'un voisin) est ignoree. */
static void shutters_on_rx_io(const uint8_t *frame, int n, int8_t rssi) {
    uint8_t src[3];
    if (!io_frame_src(frame, n, src)) return;
    char shex[SH_SERIAL_LEN];
    snprintf(shex, sizeof shex, "0x%07X", (unsigned)((src[0] << 16) | (src[1] << 8) | src[2]));
    static const int DIR_OF[IO_ACTION_COUNT] = { [IO_ACTION_UP] = +1, [IO_ACTION_STOP] = 0, [IO_ACTION_DOWN] = -1 };
    moved_t moved = { .id = "" };
    LOCK();
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *v = &s_volets[i];
        if (v->proto != VOLET_PROTO_IO || !has_serial(v, shex)) continue;
        uint8_t own[3]; io_profile_t p;
        io_src_of(v->virt_serial, own);
        const int action = io_store_get_profile(own, &p) ? io_command_action(frame, n, &p) : -1;
        if (action < 0) continue;
        ESP_LOGI(TAG, "RX io %s action=%d rssi=%d dBm -> '%s'", shex, action, rssi, v->id);
        /* Le boitier emet avec sa propre adresse : cet appui n'est jamais notre echo, il inverse aussi notre course. */
        track_remote_order(v, DIR_OF[action], false, &moved);
    }
    UNLOCK();
    if (moved.id[0]) box_note_remote(moved.id, moved.action);
    pub_flush();
}

/* Associe (ou dissocie) l'adresse d'une vraie telecommande io a un volet io, pour le suivi seulement : le volet
 * continue d'emettre avec son identite. */
static int io_remote_edit(const char *id, uint32_t src, bool attach, const char **why) {
    char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof shex, "0x%07X", (unsigned)src);
    int rc = -1; *why = NULL;
    LOCK();
    volet_t *v = find_volet(id);
    if (!v || v->proto != VOLET_PROTO_IO) *why = "ce volet n'est pas un volet io";
    else if (attach && src == v->virt_serial) *why = "c'est l'adresse du boitier, pas celle d'une telecommande";
    else if (attach && !has_serial(v, shex) && v->n_serials >= SH_MAX_SERIALS) *why = "trop de telecommandes associees a ce volet";
    else {
        const int before = v->n_serials;
        if (!attach) v->n_serials = 0;
        else if (!has_serial(v, shex)) strlcpy(v->serials[v->n_serials++], shex, SH_SERIAL_LEN);
        if (save_cfg() == ESP_OK) rc = 0;
        else { v->n_serials = before; update_io_following(); *why = "enregistrement impossible"; }   /* save_cfg avait deja choisi la radio */
    }
    UNLOCK();
    if (rc == 0) ESP_LOGW(TAG, "volet io '%s' : %s", id, attach ? shex : "telecommandes d'origine oubliees");
    return rc;
}
int shutters_io_attach(const char *id, uint32_t src, const char **why) { return io_remote_edit(id, src, true, why); }
int shutters_io_detach(const char *id, const char **why) { return io_remote_edit(id, 0, false, why); }
bool shutters_is_io(const char *id) {
    LOCK();
    const volet_t *v = find_volet(id);
    const bool io = v && v->proto == VOLET_PROTO_IO;
    UNLOCK();
    return io;
}

/* Ce que l'ecran du mikroBUS dit d'une trame recue. Le nom du volet et le sens du bouton ne se
 * savent que si un volet appris porte cette telecommande : le premier trouve, dans l'ordre de la
 * configuration, les donne (meme regle que track_shutter_position). La marque ne sert que si
 * aucun volet ne la porte : elle reste alors vide, et l'ecran dit le protocole. Sous LOCK. */
static void describe_frame(const char *shex, uint8_t button, int8_t rssi, box_proto_t proto, box_frame_t *f) {
    memset(f, 0, sizeof *f);
    f->has = true;
    f->radio = (uint8_t)radio_last_rx_radio();
    f->proto = proto;
    f->button = button;
    f->rssi_dbm = rssi;
    for (int i = 0; i < s_nvolets; i++) {
        const volet_t *v = &s_volets[i];
        bool mine = false;
        for (int j = 0; j < v->n_serials && !mine; j++) mine = !strcmp(v->serials[j], shex);
        if (!mine) continue;
        strlcpy(f->name, v->id, sizeof f->name);
        if (v->up_btn && button == v->up_btn)          f->action = BOX_ACTION_OPEN;
        else if (v->down_btn && button == v->down_btn) f->action = BOX_ACTION_CLOSE;
        else if (v->stop_btn && button == v->stop_btn) f->action = BOX_ACTION_STOP;
        return;
    }
}

int shutters_motion(const char *id, int *closed_pct, int *dir) {
    if (!id) return -1;
    LOCK();
    volet_t *v = find_volet(id);
    if (v) {
        /* Une centrale ou une zone n'a pas de position propre (elle bouge un groupe) */
        if (closed_pct) *closed_pct = (v->central || is_zone(v)) ? -1 : (int)(v->position + 0.5f);
        if (dir) *dir = v->dir;
    }
    UNLOCK();
    return v ? 0 : -1;
}

/* ── RX : chaque trame recue -> journal + les 2 fonctions ci-dessus ── */
void shutters_on_rx(const char *bits, uint32_t serial, uint8_t button, int8_t rssi, uint32_t hop) {
    /* te : TE de la trame, mesure sur sa periode de bit / 3 (cc1101_last_te, mis a jour au decodage
     * qui vient de la produire). Permet de relever le TE de chaque telecommande sans console. */
    ESP_LOGI(TAG, "RX serial=0x%07X bouton=0x%X hop=0x%08X rssi=%d dBm te=%d us",
             (unsigned)serial, button, (unsigned)hop, rssi, cc1101_last_te());
    bool do_pub = false; int pub_slot = -1; char pub_lf[128];   /* publie APRES UNLOCK (anti-deadlock) */
    LOCK();
    char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07X", (unsigned)serial);
    /* Les 66 bits ne sont pas stockes (reconstruits a la demande pour le rejeu/adoption) ; seul
     * le bit 64 (VLOW, pile faible) est exploite, une fois par appui, ci-dessous. */
    /* DEDUP : meme (serial, hop) deja vu -> repetition d'un meme appui, on n'ajoute rien (ni ring ni MQTT). */
    if (!ring_contains(shex, hop)) {
        /* Nouvel appui confirme : un bref creux de la LED d'etat le montre sans ecran (bleu fixe
         * seulement, une fois par fenetre de garde ; status_led.h). Non bloquant : un drapeau
         * atomique, la tache de la LED decide. Aucun effet sur une carte sans LED RGB. */
        status_led_rx_flash();
        int slot = s_rfhead;   /* emplacement -> topic MQTT recuperable frames/log/<slot> */
        rfrec_t *r = &s_rf[s_rfhead];
        time_t now = time(NULL);
        uint32_t t = (now > 1600000000) ? (uint32_t)now : 0;   /* epoch si SNTP synchro, sinon 0 */
        r->t = t; r->button = button; r->hop = hop; r->rssi = rssi;
        r->proto = RX_DEC_KEELOQ; r->radio = (uint8_t)radio_last_rx_radio();
        strlcpy(r->serial, shex, SH_SERIAL_LEN);
        s_rfhead = (s_rfhead + 1) % s_rf_n;
        s_ring_dirty = true;
        /* auto-enregistre le serial vu (nom vide) */
        if (!ignored(shex)) remote_add(shex);   /* trame confirmee (radio.c) ; liste pleine -> signale a l'UI ; ignoree -> rien */
        /* Pile : une fois par appui (nouveau hop), sur trame COMPLETE uniquement (bit 64 = VLOW). */
        if (bits && strlen(bits) >= 66) {
            for (int i = 0; i < s_nremotes; i++) if (!strcmp(s_remotes[i].serial, shex)) {
                remote_t *rm = &s_remotes[i];
                rm->batt_t = t;
                if (batt_on_press(&rm->batt, bits[64] == '1')) {
                    if (rm->batt.low) ESP_LOGW(TAG, "pile FAIBLE : telecommande %s (%s)", shex, rm->name);
                    publish_batt_state(rm);   /* differe, publie apres UNLOCK */
                }
                break;
            }
        }
        if (s_log_frames && s_mqtt_ready) {
            dataset_log_frame(shex, button, hop, rssi, t);  /* dataset slide (dedup par hop, bouton+t) */
            /* On PREPARE le payload ici, mais on PUBLIE hors du LOCK (voir plus bas). */
            snprintf(pub_lf, sizeof(pub_lf), "{\"serial\":\"%s\",\"button\":\"0x%X\",\"hop\":\"0x%08X\",\"rssi\":%d,\"t\":%u}",
                     shex, button, (unsigned)hop, rssi, (unsigned)t);
            pub_slot = slot; do_pub = true;
        }
    }
    moved_t moved = { .id = "" };
    track_shutter_position(shex, button, 0, 0, 0, &moved);   /* toujours (idempotent sur les repetitions) */
    box_frame_t df;
    describe_frame(shex, button, rssi, BOX_PROTO_KEELOQ, &df);
    UNLOCK();
    box_note_frame(&df);   /* derniere trame recue (hors du LOCK) */
    /* Un volet mis en mouvement par sa telecommande : l'ecran le montre comme apres un ordre */
    if (moved.id[0]) box_note_remote(moved.id, moved.action);
    pub_flush();   /* etat pile eventuel (empile sous LOCK) */
    /* DEADLOCK FIX : ne JAMAIS publier en MQTT sous le LOCK. Un publish QoS1 retained peut
     * bloquer (outbox pleine pendant une rafale d'apprentissage) ; or l'ESP est abonne a
     * frames/log/# et recoit ses propres publications -> la tache MQTT reprend ce meme LOCK
     * pour les traiter. Publier apres UNLOCK casse le cycle d'attente mutuelle. */
    if (do_pub) {
        mqtt_pub_raw("openprofalux/frames/last", pub_lf, 0, 1);   /* capteur HA "Derniere trame" */
        char lt[48]; snprintf(lt, sizeof(lt), "openprofalux/frames/log/%d", pub_slot);
        mqtt_pub_raw(lt, pub_lf, 1, 1);   /* QoS 1 + retained : recuperable via frames/log/# */
    }
}

/* Ajoute au JSON une commande apprise : { "b": <bouton>, "s": "0x<serial>" }.
 * Le serial est extrait de la trame stockee (bits[32..59], LSB), pour verifier
 * dans l'UI que les 3 commandes viennent bien de la meme telecommande. */
static void add_cmd_json(cJSON *cmd, const char *key, const char *bits, uint8_t btn) {
    if (!bits[0]) return;
    uint32_t ser = 0;
    if ((int)strlen(bits) >= 60) for (int i = 0; i < 28; i++) if (bits[32 + i] == '1') ser |= (1u << i);
    char sx[12]; snprintf(sx, sizeof(sx), "0x%07X", (unsigned)ser);
    cJSON *c = cJSON_CreateObject();
    cJSON_AddNumberToObject(c, "b", btn);
    cJSON_AddStringToObject(c, "s", sx);
    cJSON_AddItemToObject(cmd, key, c);
}

/* ── Status JSON ── */
/* /api/status part MORCEAU PAR MORCEAU (issue #137) : un objet pour la tete (telecommandes), un
 * par appareil, un par trame recente, un pour la queue (Wi-Fi, MQTT). Construit d'un bloc, l'etat
 * prenait ~33 Ko pour 10 appareils (7 volets + 3 centrales, mesure sur ESP32-C3) : le plancher
 * WORK_FLOOR_BYTES, fixe, ne suit pas le nombre d'appareils, et la construction tombait en 500
 * « mem » en continu. Morceau par morceau, le pic ne depend plus du nombre d'appareils : il vaut
 * celui du plus gros morceau, un appareil. */

/* Tete : telecommandes connues, refusees, ignorees, piles. Sous LOCK. */
static cJSON *status_head_json(void) {
    cJSON *root = cJSON_CreateObject();
    cJSON *rem = cJSON_AddObjectToObject(root, "remotes");
    for (int i = 0; i < s_nremotes; i++) cJSON_AddStringToObject(rem, s_remotes[i].serial, s_remotes[i].name);
    cJSON_AddNumberToObject(root, "remotes_max", SH_MAX_REMOTES);
    cJSON_AddStringToObject(root, "remote_refused", s_remote_refused);   /* "" = aucune refusee */
    cJSON *ign = cJSON_AddArrayToObject(root, "remotes_ignored");
    for (int i = 0; i < s_nignored; i++) cJSON_AddItemToArray(ign, cJSON_CreateString(s_ignored[i]));
    cJSON *rb = cJSON_AddObjectToObject(root, "remote_battery");   /* pile : telecommandes vues depuis le boot */
    for (int i = 0; i < s_nremotes; i++) {
        if (!s_remotes[i].batt.known) continue;
        cJSON *b = cJSON_AddObjectToObject(rb, s_remotes[i].serial);
        cJSON_AddBoolToObject(b, "low", s_remotes[i].batt.low);
        cJSON_AddNumberToObject(b, "t", s_remotes[i].batt_t);
    }
    return root;
}

/* Un appareil. Sous LOCK. */
static cJSON *status_device_json(const volet_t *v) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", v->id);
    cJSON_AddNumberToObject(o, "type", v->type);   /* dev_type_t EXPLICITE (0 = volet, 1 = portail) : l'UI filtre dessus, plus d'hypothese "absent = volet". Codes miroir de profiles.json types[].code. */
    if (v->virt) {   /* volet a telecommande virtuelle -> pas d'apprentissage */
        cJSON_AddBoolToObject(o, "virt", true);
        bool somfy = (volet_proto_t)v->proto == VOLET_PROTO_SOMFY_RTS;
        bool io = (volet_proto_t)v->proto == VOLET_PROTO_IO;
        bool bub = (volet_proto_t)v->proto == VOLET_PROTO_BUBENDORFF;
        cJSON_AddStringToObject(o, "proto", io ? "io" : somfy ? "somfy" : bub ? "bubendorff" : "profalux");
        char vhex[SH_SERIAL_LEN];
        /* Profalux : identite 0x067 sur 7 quartets. Somfy, io et Bubendorff : 24 bits sur 6 quartets. */
        snprintf(vhex, sizeof(vhex), (somfy || io || bub) ? "0x%06X" : "0x%07X",
                 (unsigned)(somfy ? (v->virt_serial & SOMFY_RTS_ADDR_MAX) : v->virt_serial));
        cJSON_AddStringToObject(o, "virt_serial", vhex);
        if (io) {   /* releve de capture, panneau avance : TOUT est capte, rien en dur */
            io_profile_t iop;
            uint8_t src3[3] = { (uint8_t)(v->virt_serial >> 16), (uint8_t)(v->virt_serial >> 8), (uint8_t)v->virt_serial };
            if (io_store_get_profile(src3, &iop)) {
                char th[12];
                snprintf(th, sizeof th, "%02X %02X %02X", iop.cmd_target[0], iop.cmd_target[1], iop.cmd_target[2]);
                cJSON_AddStringToObject(o, "io_target", th);        /* dest des commandes, captee du 0x00 */
                snprintf(th, sizeof th, "%02X %02X %02X", iop.enroll_target[0], iop.enroll_target[1], iop.enroll_target[2]);
                cJSON_AddStringToObject(o, "io_enroll", th);        /* dest d'enrolement, captee du 0x30 */
                static const char *const act_key[IO_ACTION_COUNT] = { "io_payload_up", "io_payload_stop", "io_payload_down" };
                for (int a = 0; a < IO_ACTION_COUNT; a++) {
                    char ph[3 * IO_PROFILE_PAYLOAD_MAX + 1]; int pp = 0;
                    for (int b = 0; b < iop.payload_len[a] && pp < (int)sizeof(ph) - 3; b++)
                        pp += snprintf(ph + pp, sizeof(ph) - pp, "%s%02X", b ? " " : "", iop.payload[a][b]);
                    cJSON_AddStringToObject(o, act_key[a], ph);     /* charge reelle PAR action, rejouee verbatim */
                }
                char hx[6];
                snprintf(hx, sizeof hx, "0x%02X", iop.low_power);
                cJSON_AddStringToObject(o, "io_low_power", hx);     /* basse conso captee (solaire vs secteur) */
                snprintf(hx, sizeof hx, "0x%02X", iop.man_id);
                cJSON_AddStringToObject(o, "io_man_id", hx);        /* fabricant capte du 0x30 */
                snprintf(hx, sizeof hx, "0x%02X", iop.pair_status);
                cJSON_AddStringToObject(o, "io_pair_status", hx);   /* statut d'enrolement capte du 0x30 */
                /* Marque DEDUITE du man_id capte, seulement si aucune n'est stockee (sinon doublon de cle "marque"). */
                const char *mq = !v->marque[0] ? io_man_name(iop.man_id) : NULL;
                if (mq) cJSON_AddStringToObject(o, "marque", mq);   /* resout le profil io (Somfy/Velux) a l'edition */
            }
        }
    }
    if (v->central) cJSON_AddBoolToObject(o, "central", true);
    if (v->central || v->members) cJSON_AddStringToObject(o, "members", v->members ? v->members : "");   /* centrale : membres ; zone : suiveurs */
    if (is_zone(v)) cJSON_AddBoolToObject(o, "zone", true);
    if (zone_of(v)) {   /* zones que ce volet suit (il peut en suivre plusieurs) */
        cJSON *fl = cJSON_AddArrayToObject(o, "follows");
        for (int k = 0; k < s_nvolets; k++)
            if (is_zone(&s_volets[k]) && in_members(s_volets[k].members, v->id)) cJSON_AddItemToArray(fl, cJSON_CreateString(s_volets[k].id));
    }
    cJSON_AddNumberToObject(o, "position", (int)(v->position + 0.5f));
    cJSON_AddNumberToObject(o, "travel_up_ms", v->travel_up_ms);     /* pour reafficher la calibration dans l'UI */
    cJSON_AddNumberToObject(o, "travel_down_ms", v->travel_down_ms);
    cJSON_AddNumberToObject(o, "orientation", v->orientation);       /* azimut facade (-1 = non defini) */
    cJSON_AddNumberToObject(o, "order", v->order);                   /* rang d'affichage UI (-1 = non range) */
    /* Parametres d'emission PAR APPAREIL (etage 2, issue #111) : pour le panneau avance de l'UI
     * (affichage + edition). tx_rpt/tx_rmt = tri-etat tx_override_t (0 heriter, 1 off, 2 on). */
    if (v->marque[0]) cJSON_AddStringToObject(o, "marque", v->marque);
    cJSON_AddNumberToObject(o, "freq_khz", v->freq_khz);
    cJSON_AddNumberToObject(o, "te_us",    v->te_us);
    cJSON_AddNumberToObject(o, "tx_rpt",   v->tx_rpt);
    cJSON_AddNumberToObject(o, "tx_rmt",   v->tx_rmt);
    cJSON_AddNumberToObject(o, "frame_bits", v->frame_bits);
    cJSON *sr = cJSON_AddArrayToObject(o, "serials");
    for (int j = 0; j < v->n_serials; j++) cJSON_AddItemToArray(sr, cJSON_CreateString(v->serials[j]));
    /* etat des 3 commandes : bouton appris (nibble) si le slot est rempli, absent sinon.
     * Permet a l'UI d'apprentissage centree-volet d'afficher appris / a capturer. */
    cJSON *cmd = cJSON_AddObjectToObject(o, "cmd");
    add_cmd_json(cmd, "up",   v->up,   v->up_btn);
    add_cmd_json(cmd, "stop", v->stop, v->stop_btn);
    add_cmd_json(cmd, "down", v->down, v->down_btn);
    /* Rejeu brut (CAME et code fixe) : l'ecran de capture unifie en a besoin pour distinguer
     * le moteur (rejeu vs clone KeeLoq) et montrer quelles commandes sont deja captees. Le cadre
     * brut est range dans v->rejeu (JSON {f, up, stop, down}) ; on expose juste les commandes
     * presentes, pas les impulsions. */
    if (v->rejeu) {
        cJSON_AddBoolToObject(o, "rejeu", true);
        cJSON *rc = cJSON_AddObjectToObject(o, "rejeu_cmds");
        cJSON *rj = cJSON_Parse(v->rejeu);
        if (rj) {
            for (const char *const *c = (const char *[]){ "up", "stop", "down", NULL }; *c; c++) {
                const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(rj, *c));
                if (s && *s) cJSON_AddBoolToObject(rc, *c, true);
            }
            cJSON_Delete(rj);
        }
    }
    return o;
}

/* Une trame recente, deja copiee hors du ring. */
static cJSON *status_rf_json(const rfrec_t *r) {
    cJSON *f = cJSON_CreateObject();
    cJSON_AddNumberToObject(f, "t", r->t);
    cJSON_AddStringToObject(f, "serial", r->serial);
    char hx[10]; snprintf(hx, sizeof(hx), "%X", r->button); cJSON_AddStringToObject(f, "button", hx);
    snprintf(hx, sizeof(hx), "%08X", (unsigned)r->hop); cJSON_AddStringToObject(f, "hop", hx);
    cJSON_AddNumberToObject(f, "rssi", r->rssi);
    const rx_decoder_desc_t *d = rx_decoder(r->proto);   /* nom du catalogue (rx.decoder) */
    cJSON_AddStringToObject(f, "proto", d ? d->name : "");
    cJSON_AddNumberToObject(f, "radio", r->radio);
    return f;
}

/* Queue : Wi-Fi, MQTT, ecoute, uptime. Hors LOCK. */
static cJSON *status_tail_json(void) {
    cJSON *root = cJSON_CreateObject();
    /* Statut Wi-Fi + MQTT (pour l'UI : pastilles + force du signal) */
    cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
    wifi_ap_record_t ap;
    /* Le pilote n'est questionne que si le client est connecte : en mode secours (point
     * d'acces + client non connecte), chaque appel ecrit "Haven't to connect to a suitable
     * AP now!", soit une ligne par rafraichissement de l'UI (toutes les 3 s), qui noyait
     * le journal. */
    if (wifi_bridge_is_connected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddBoolToObject(wifi, "connected", true);
        cJSON_AddStringToObject(wifi, "ssid", (char *)ap.ssid);
        cJSON_AddNumberToObject(wifi, "rssi", ap.rssi);
        esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t ip;
        if (nif && esp_netif_get_ip_info(nif, &ip) == ESP_OK && ip.ip.addr) {
            char ips[16]; snprintf(ips, sizeof(ips), IPSTR, IP2STR(&ip.ip));
            cJSON_AddStringToObject(wifi, "ip", ips);
        }
    } else {
        cJSON_AddBoolToObject(wifi, "connected", false);
        cJSON_AddBoolToObject(wifi, "fallback", wifi_bridge_in_fallback());   /* reessaie seul (mode secours) */
    }
    cJSON_AddBoolToObject(root, "mqtt", s_mqtt_ready);
    cJSON_AddBoolToObject(root, "listening", s_log_frames);   /* ecoute permanente = position fiable */
    cJSON_AddNumberToObject(root, "uptime", (double)(esp_timer_get_time() / 1000000));   /* s depuis boot : date les trames RF cote UI */
    return root;
}

/* Quel morceau construire. L'indice sert aux appareils, rec aux trames. */
typedef enum { PART_HEAD, PART_DEVICE, PART_RF, PART_TAIL } status_part_t;

/* Construit puis imprime un morceau. NULL si l'appareil n'existe plus (supprime entre deux
 * morceaux) : *gone le dit, pour ne pas le confondre avec un manque de memoire. */
static char *status_part_print(status_part_t part, int idx, const rfrec_t *rec, bool *gone) {
    cJSON *o = NULL;
    *gone = false;
    if (part == PART_TAIL) {
        o = status_tail_json();
    } else if (part == PART_RF) {
        o = status_rf_json(rec);
    } else {
        LOCK();
        if (part == PART_HEAD) {
            o = status_head_json();
        } else {
            if (idx < s_nvolets) o = status_device_json(&s_volets[idx]); else *gone = true;
        }
        UNLOCK();
    }
    if (!o) return NULL;
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return js;
}

/* Envoie un morceau. Un manque de memoire passager (pic de la verification GitHub) se reessaie,
 * comme le faisait la construction d'un bloc : une fois l'en-tete parti, plus de 500 possible.
 * inner : l'objet est verse dans l'objet englobant, sans ses accolades. Rend ESP_ERR_NOT_FOUND si
 * l'element n'existe pas, ce qui n'est pas une erreur. */
static esp_err_t status_part_emit(status_part_t part, int idx, const rfrec_t *rec, bool inner,
                                  const char *prefix, shutters_emit_t emit, void *ctx) {
    bool gone = false;
    char *js = status_part_print(part, idx, rec, &gone);
    for (int t = 0; !js && !gone && t < SH_BUILD_RETRIES; t++) {
        vTaskDelay(pdMS_TO_TICKS(SH_BUILD_RETRY_MS));
        js = status_part_print(part, idx, rec, &gone);
    }
    if (gone) return ESP_ERR_NOT_FOUND;
    if (!js) return ESP_ERR_NO_MEM;
    size_t n = strlen(js);
    esp_err_t e = prefix[0] ? emit(prefix, strlen(prefix), ctx) : ESP_OK;
    if (e == ESP_OK) e = inner ? (n > 2 ? emit(js + 1, n - 2, ctx) : ESP_OK) : emit(js, n, ctx);
    free(js);
    return e;
}

esp_err_t shutters_status_stream(shutters_emit_t emit, void *ctx) {
    esp_err_t e = emit("{", 1, ctx);
    /* tete puis queue jamais vides (remotes, wifi toujours presents) : les virgules tombent juste */
    if (e == ESP_OK) e = status_part_emit(PART_HEAD, 0, NULL, true, "", emit, ctx);
    if (e == ESP_OK) e = emit(",\"volets\":[", 11, ctx);
    bool first = true;
    for (int i = 0; e == ESP_OK; i++) {
        e = status_part_emit(PART_DEVICE, i, NULL, false, first ? "" : ",", emit, ctx);
        if (e == ESP_ERR_NOT_FOUND) { e = ESP_OK; break; }   /* fin de la liste */
        first = false;
    }
    if (e == ESP_OK) e = emit("],\"rf\":[", 8, ctx);   /* recentes seulement ; le reste via /api/rf */
    /* Les trames recentes sont FIGEES d'un coup sous LOCK (revue Codex #138) : relues dans le ring
     * morceau par morceau, une reception entre deux morceaux avancait la tete, et la liste sortait
     * avec une trame en double et une autre perdue. Cout fixe : STATUS_RF_SHOW enregistrements. */
    rfrec_t recent[STATUS_RF_SHOW];
    int nrecent = 0;
    LOCK();
    for (int k = 0; k < STATUS_RF_SHOW; k++) {
        const rfrec_t *r = &s_rf[(s_rfhead - 1 - k + 2 * s_rf_n) % s_rf_n];
        if (r->serial[0]) recent[nrecent++] = *r;
    }
    UNLOCK();
    for (int k = 0; e == ESP_OK && k < nrecent; k++)
        e = status_part_emit(PART_RF, 0, &recent[k], false, k ? "," : "", emit, ctx);
    if (e == ESP_OK) e = status_part_emit(PART_TAIL, 0, NULL, true, "],", emit, ctx);
    if (e == ESP_OK) e = emit("}", 1, ctx);
    return e;
}

/* ── Sauvegarde / restauration (telecommandes + noms + trames de reference + calibration) ── */
#define BK_IO       "io_ids"     /* identites io, une ligne chacune (io_backup.h) */
#define BK_MQTT     "mqtt"       /* adresse et utilisateur du broker local, jamais le mot de passe */
static void io_src_of(uint32_t serial, uint8_t src[3]) {
    src[0] = (uint8_t)(serial >> 16); src[1] = (uint8_t)(serial >> 8); src[2] = (uint8_t)serial;
}
/* Les identites io des volets presents, sous LOCK. Rend leur nombre, -1 si la NVS n'a pas repondu (jamais une liste
 * incomplete : une cle qui y manque serait effacee). *missing : volets io sans cle utilisable. */
static int io_identities_locked(io_identity_t *out, int *missing) {
    int n = 0, lost = 0;
    for (int i = 0; i < s_nvolets; i++) {
        if (!s_volets[i].virt || s_volets[i].proto != VOLET_PROTO_IO) continue;
        uint8_t src[3]; io_identity_t one;
        io_src_of(s_volets[i].virt_serial, src);
        const io_store_read_t r = io_store_export(src, out ? &out[n] : &one);
        if (!out) memset(&one, 0, sizeof one);
        if (r == IO_STORE_ERROR) return -1;
        if (r == IO_STORE_FOUND) n++; else lost++;
    }
    if (missing) *missing = lost;
    return n;
}
static void io_identities_free(io_identity_t *ids) {
    if (ids) memset(ids, 0, SH_MAX_VOLETS * sizeof *ids);   /* des cles : jamais laissees dans le tas */
    free(ids);
}
/* Volets io dont la cle manque ici : listes, mais incapables de commander (sauvegarde d'avant la 0.2.24). */
int shutters_io_without_key(void) {
    int missing = 0;
    LOCK(); io_identities_locked(NULL, &missing); UNLOCK();
    return missing;
}
/* Ajoute les identites io (sous LOCK). false = memoire : la sauvegarde echoue au lieu de partir sans elles. */
static bool backup_add_io_locked(cJSON *root) {
    io_identity_t *ids = calloc(SH_MAX_VOLETS, sizeof *ids);
    if (!ids) return false;
    const int n = io_identities_locked(ids, NULL);
    cJSON *arr = n > 0 ? cJSON_AddArrayToObject(root, BK_IO) : NULL;   /* sans volet io : fichier inchange */
    bool ok = n == 0 || arr != NULL;
    for (int i = 0; ok && i < n; i++) {
        char line[IO_IDENTITY_TEXT_MAX];
        cJSON *s = io_identity_format(&ids[i], line, sizeof line) ? cJSON_CreateString(line) : NULL;
        if (!s || !cJSON_AddItemToArray(arr, s)) { cJSON_Delete(s); ok = false; }
        memset(line, 0, sizeof line);
    }
    io_identities_free(ids);
    return ok;
}
/* Les identites que la config a restaurer utilise : celle du fichier, sinon celle deja ici pour la meme source (ancienne
 * sauvegarde remise sur sa propre carte). false : une ligne illisible, tout est refuse. */
static bool backup_read_io(const cJSON *root, io_identity_t *out, int *n) {
    const cJSON *lines = cJSON_GetObjectItemCaseSensitive(root, BK_IO), *line, *v;
    *n = 0;
    if (lines && (!cJSON_IsArray(lines) || cJSON_GetArraySize(lines) > SH_MAX_VOLETS)) return false;
    io_identity_t id;
    cJSON_ArrayForEach(line, lines) if (!io_identity_parse(cJSON_GetStringValue(line), &id)) return false;
    cJSON_ArrayForEach(v, cJSON_GetObjectItemCaseSensitive(root, "volets")) {
        const cJSON *serial = cJSON_GetObjectItem(v, "virt_serial"), *proto = cJSON_GetObjectItem(v, "proto");
        if (!cJSON_IsTrue(cJSON_GetObjectItem(v, "virt")) || !cJSON_IsNumber(serial) || !cJSON_IsNumber(proto)
            || (int)proto->valuedouble != VOLET_PROTO_IO || *n >= SH_MAX_VOLETS) continue;
        uint8_t src[3]; io_src_of((uint32_t)serial->valuedouble, src);
        bool found = false;
        cJSON_ArrayForEach(line, lines)
            if (io_identity_parse(cJSON_GetStringValue(line), &id) && memcmp(id.src, src, 3) == 0) {
                found = true; break;
            }
        const io_store_read_t r = found ? IO_STORE_FOUND : io_store_export(src, &id);
        if (r == IO_STORE_ERROR || (found && !io_store_restored_rolling(src, id.rolling, &id.rolling))) return false;
        if (r == IO_STORE_FOUND) out[(*n)++] = id;
    }
    memset(&id, 0, sizeof id);
    return true;
}
/* Copie de la config courante, cles io comprises : revenir en arriere rend aussi leurs cles. */
static bool save_prev_copy_locked(const char *path) {
    char *js = cfg_model_export(&s_model);
    cJSON *root = js ? cJSON_Parse(js) : NULL;
    free(js);
    js = root && backup_add_io_locked(root) ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    const bool ok = js && cfg_write_file(path, js, strlen(js));
    free(js);
    return ok;
}
/* Un reglage texte ; vide s'il n'existe pas ou ne tient pas. false : la NVS n'a pas repondu, ce n'est pas « pas de
 * broker ». */
static bool nvs_text(nvs_handle_t h, const char *key, char *out, size_t size) {
    const esp_err_t e = nvs_get_str(h, key, out, &size);
    if (e != ESP_OK) out[0] = 0;
    return e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND || e == ESP_ERR_NVS_INVALID_LENGTH;
}
static bool backup_add_mqtt(cJSON *root) {
    char uri[MQTT_URI_MAX] = "", user[MQTT_USER_MAX] = "", pub[MQTT_URI_MAX];
    nvs_handle_t h;
    const esp_err_t e = nvs_open("cfg", NVS_READONLY, &h);
    if (e != ESP_OK) return e == ESP_ERR_NVS_NOT_FOUND;
    const bool read = nvs_text(h, "mqtt_uri", uri, sizeof uri) && nvs_text(h, "mqtt_user", user, sizeof user);
    nvs_close(h);
    if (!read) return false;
    if (!mqtt_uri_public(uri, pub, sizeof pub)) return true;   /* pas de broker */
    cJSON *o = cJSON_AddObjectToObject(root, BK_MQTT);
    return o && cJSON_AddStringToObject(o, "uri", pub) && cJSON_AddStringToObject(o, "user", user);
}
/* Reprend l'adresse et l'utilisateur sur un boitier SANS broker. Un broker deja regle, avec son mot de passe, est
 * garde : le remplacer a moitie le couperait. */
static bool s_restored_mqtt;
bool shutters_restored_mqtt(void) { return s_restored_mqtt; }
static void backup_take_mqtt(const cJSON *root) {
    s_restored_mqtt = false;
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(root, BK_MQTT);
    const char *uri = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "uri"));
    const char *user = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "user"));
    char pub[MQTT_URI_MAX];
    if (!mqtt_uri_public(uri, pub, sizeof pub) || (user && strlen(user) >= MQTT_USER_MAX)) return;
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READWRITE, &h) != ESP_OK) return;
    size_t sz = 0;
    if (nvs_get_str(h, "mqtt_uri", NULL, &sz) != ESP_OK || sz <= 1)
        s_restored_mqtt = nvs_set_str(h, "mqtt_uri", pub) == ESP_OK && nvs_set_str(h, "mqtt_user", user ? user : "") == ESP_OK
                          && nvs_commit(h) == ESP_OK;
    nvs_close(h);
}

char *shutters_export_json(void) {
    /* Les horaires (sched_task.c), cle a part et seulement s'il y en a : sans programme, l'export reste identique a
     * l'octet. Faute de memoire pour eux, ou pour les ajouter, la sauvegarde echoue (NULL : build_with_retry la
     * refait, puis l'erreur remonte) au lieu de partir sans eux : restaurer ce fichier les perdrait. */
    cJSON *h = NULL;
    if (sched_export(&h) != 0) return NULL;
    LOCK();
    char *js = cfg_model_export(&s_model);
    UNLOCK();
    /* + la table d'enrolement des volets virtuels (cle a part, ignoree par cfg_model_import) */
    cJSON *root = js ? cJSON_Parse(js) : NULL;
    if (!root) { cJSON_Delete(h); free(js); return NULL; }   /* memoire : refaite, jamais incomplete */
    free(js);
    cJSON *pfx = pfx_enrol_export();
    if (!pfx || !cJSON_AddItemToObject(root, "pfx_enrol", pfx)) { cJSON_Delete(pfx); cJSON_Delete(h); cJSON_Delete(root); return NULL; }
    if (h && !cJSON_AddItemToObject(root, "horaires", h)) { cJSON_Delete(h); cJSON_Delete(root); return NULL; }
    LOCK();
    const bool io_ok = backup_add_io_locked(root);
    UNLOCK();
    if (!io_ok || !backup_add_mqtt(root)) { cJSON_Delete(root); return NULL; }
    js = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return js;
}
/* Copie de la config d'avant la derniere restauration (Systeme > Sauvegarde, "Revenir"). */
#define PREV_CFG_FILE "/spiffs/config-avant.json"
#define PREV_CFG_MAX  (24 * 1024)   /* = RESTORE_MAX_BODY (web_ui.c) */

int shutters_import_json(char *js, const char **err) {
    *err = "format";
    cJSON *root = js ? cJSON_Parse(js) : NULL;
    free(js);   /* des Ko dont la suite a besoin : l'arbre suffit */
    /* Une sauvegarde, et rien d'autre : l'export des trames (meme onglet), {} ou []
     * passaient, et remettaient toute la config a zero avant de n'importer rien. */
    if (!cfg_model_is_backup(root)) { cJSON_Delete(root); return -1; }
    /* Les horaires (sched_task.c) d'abord : illisibles, toute la restauration est refusee AVANT de
     * rien changer, plutot qu'une config restauree sans ses horaires. */
    char sched_err[96] = "";
    if (sched_backup_check(cJSON_GetObjectItem(root, "horaires"), sched_err, sizeof(sched_err)) != 0) {
        cJSON_Delete(root);
        *err = "horaires"; return -1;
    }
    io_identity_t *io_next = calloc(SH_MAX_VOLETS, sizeof *io_next), *io_now = calloc(SH_MAX_VOLETS, sizeof *io_now);
    int n_next = 0;
    LOCK();
    const int n_now = io_now ? io_identities_locked(io_now, NULL) : -1;
    if (!io_next || n_now < 0 || !backup_read_io(root, io_next, &n_next)) *err = "io";
    /* Copie de la config courante, pour pouvoir revenir en arriere. Sans copie, on ne
     * remplace pas une config qui a des volets ; sans volet, il n'y a rien a perdre. */
    else if (!save_prev_copy_locked(PREV_CFG_FILE) && s_nvolets > 0) *err = "copie";
    /* Les cles io AVANT les volets : un volet io sans la sienne se voit dans la liste et ne commande rien. Celles qui ne
     * tiennent pas sont retirees, et les anciennes remises : rien n'a change. */
    else {
        const radio_io_replace_t r = radio_io_replace(io_next, n_next, io_now, n_now);
        *err = r == RADIO_IO_REPLACED ? NULL : r == RADIO_IO_KEPT ? "io" : "cles";   /* cles : seule la copie d'avant les a encore */
    }
    io_identities_free(io_next); io_identities_free(io_now);
    if (*err) {
        UNLOCK(); cJSON_Delete(root);
        ESP_LOGE(TAG, "restauration annulee (%s) : la config actuelle est gardee", *err);
        return -1;
    }
    /* Compteurs des telecommandes virtuelles en place : la sauvegarde en est une photo plus
     * ancienne, elle ne doit pas les faire reculer sous ce que le moteur a deja vu (virt_counter.h). */
    struct { uint32_t serial; uint16_t counter; uint8_t proto; } vc[SH_MAX_VOLETS];
    int nvc = 0;
    for (int i = 0; i < s_nvolets && nvc < SH_MAX_VOLETS; i++) if (s_volets[i].virt) {
        vc[nvc].serial = s_volets[i].virt_serial; vc[nvc].counter = s_volets[i].virt_counter;
        vc[nvc].proto = s_volets[i].proto; nvc++;
    }
    reset_state();
    cfg_model_import(&s_model, root);
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *v = &s_volets[i];
        if (!v->virt) continue;
        for (int k = 0; k < nvc; k++) if (vc[k].proto == v->proto && vc[k].serial == v->virt_serial) {
            uint16_t keep = vc_keep(v->virt_counter, vc[k].counter);
            if (keep != v->virt_counter) {
                ESP_LOGW(TAG, "volet virtuel '%s' : compteur %u garde (la sauvegarde disait %u)",
                         v->id, (unsigned)keep, (unsigned)v->virt_counter);
                v->virt_counter = keep;
            }
            break;
        }
    }
    /* Table d'enrolement, et compteurs-photo des volets virtuels restaures : non confirmes,
     * un re-enrolement sautera devant le moteur au lieu de repartir derriere (issue #45). */
    pfx_enrol_import(cJSON_GetObjectItem(root, "pfx_enrol"));
    /* Absente : horaires actuels gardes. Un echec d'ecriture compte comme celui de la config. */
    esp_err_t sched_saved = sched_import(cJSON_GetObjectItem(root, "horaires"));
    for (int i = 0; i < s_nvolets; i++) if (is_pfx_virt(&s_volets[i])) pfx_enrol_unconfirm(s_volets[i].virt_serial);
    /* L'echec d'ecriture remonte a l'UI : une restauration repondait "ok" meme
     * quand la NVS pleine l'empechait de survivre au redemarrage. */
    esp_err_t saved = save_cfg();
    for (int i = 0; i < s_nvolets; i++) announce_one(&s_volets[i]);   /* re-publie les covers HA restaures */
    update_listening();
    UNLOCK();
    pub_flush();
    backup_take_mqtt(root);
    cJSON_Delete(root);
    if (saved == ESP_OK) saved = sched_saved;
    ESP_LOGI(TAG, "config restauree : %d volets, %d telecommandes%s", s_nvolets, s_nremotes,
             saved == ESP_OK ? "" : " (NON enregistree en NVS)");
    *err = saved == ESP_OK ? NULL : "nvs";
    return saved == ESP_OK ? 0 : -1;
}

/* Revient a la copie : la config remplacee devient a son tour la copie (aller-retour). */
int shutters_restore_undo(const char **err) {
    char *js = cfg_read_file(PREV_CFG_FILE, PREV_CFG_MAX, NULL);
    if (!js) { *err = "absente"; return -1; }
    return shutters_import_json(js, err);   /* js libere la */
}
bool shutters_prev_cfg_time(time_t *t) {
    struct stat st;
    if (stat(PREV_CFG_FILE, &st) != 0 && stat(PREV_CFG_FILE ".tmp", &st) != 0) return false;
    *t = st.st_mtime;
    return true;
}

/* ── Integration Home Assistant (MQTT) ── */
/* Etat de l'entite update HA : version installee + derniere version GitHub connue. */
/* Installation suivie par HA : HA_UPDATE_IDLE, ou le dernier pourcentage publie (ha_update.h). */
static volatile int s_upd_pct = HA_UPDATE_IDLE;
/* Un « Installer » arrive avant toute verification GitHub : la verification qu'il lance installe
 * a sa fin (update_check_task). */
static volatile bool s_upd_install_pending = false;
/* Appele SOUS LOCK, comme pub_defer. */
static void publish_update_state(void) {
    if (!s_mqtt_ready && !mqtt_cloud_is_connected()) return;   /* local OU cloud, comme les volets */
    const esp_app_desc_t *d = esp_app_get_description();
    ha_update_state_t st = { .installed = d ? d->version : NULL, .latest = ota_latest_version(),
                             .percent = s_upd_pct };
    char pl[320];
    if (ha_update_state_json(pl, sizeof(pl), &st) < 0) { ESP_LOGE(TAG, "etat update : tampon trop petit"); return; }
    pub_defer("openprofalux/update/state", pl, 0, 1);
}
/* Suiveur du telechargement (ota_set_progress_cb) : tache de l'OTA, hors LOCK.
 * La fin (echec OU redemarrage) remet HA a l'etat normal AVANT que le boitier ne redemarre : la
 * version qui demarre ensuite peut etre une ancienne (retour en arriere, version anterieure a ce
 * suivi) qui ne publie pas in_progress, et HA garderait alors « en cours (100 %) » sans fin
 * (constate le 2026-12-02 sur l'ATOM, revenu a une version de test). */
static void on_ota_progress(ota_state_t state, uint32_t written, uint32_t total) {
    if (state == OTA_STATE_FAILED || state == OTA_STATE_REBOOTING) {
        if (state == OTA_STATE_FAILED) ESP_LOGW(TAG, "MAJ interrompue : HA repasse a l'etat normal");
        s_upd_pct = HA_UPDATE_IDLE;
    } else {
        int pct = ha_update_percent(written, total);
        if (!ha_update_should_publish(s_upd_pct, pct)) return;
        s_upd_pct = pct;
    }
    LOCK(); publish_update_state(); UNLOCK();
    pub_flush();
}
/* Ordre « Installer » de HA : installer, ou verifier d'abord, ou dire pourquoi rien ne se passe. */
static void update_install(void) {
    if (ota_by_launcher()) {
        if (!ota_ask_launcher()) ESP_LOGW(TAG, "installer : les mises a jour de cette carte viennent d'ISNO Launcher");
        return;
    }
    const esp_app_desc_t *d = esp_app_get_description();
    switch (ha_install_decide(d ? d->version : NULL, ota_latest_version(), ota_latest_url(), ota_busy())) {
    case HA_INSTALL_NOW:
        ESP_LOGW(TAG, "HA -> installer MAJ %s : %s", ota_latest_version(), ota_latest_url());
        /* « en cours » des le clic : la poignee de main TLS du telechargement prend ~8 s (ATOM) */
        s_upd_pct = 0;
        LOCK(); publish_update_state(); UNLOCK();
        pub_flush();
        if (!ota_pull_async(ota_latest_url())) {
            ESP_LOGE(TAG, "HA -> installation non lancee (%s)", ota_busy() ? "une mise a jour est deja en cours" : "memoire");
            s_upd_pct = HA_UPDATE_IDLE;
            LOCK(); publish_update_state(); UNLOCK();
            pub_flush();
        }
        break;
    case HA_INSTALL_AFTER_CHECK:
        ESP_LOGW(TAG, "HA -> installer : aucune version GitHub connue, verification puis installation");
        s_upd_install_pending = true;
        shutters_update_check_now();   /* deja en cours : celle-la installera a sa fin */
        break;
    case HA_INSTALL_UP_TO_DATE:
        ESP_LOGW(TAG, "HA -> installer : la version %s tourne deja", ota_latest_version());
        break;
    case HA_INSTALL_BUSY:
        ESP_LOGW(TAG, "HA -> installer : une installation est deja en cours");
        break;
    }
}
/* Decouverte HA de l'entite update (plateforme MQTT update, meme device "openprofalux"). */
static void announce_update(void) {
    if (!s_mqtt_ready) return;
    char *pl = malloc(768); if (!pl) return;
    const char *devname = ha_device_label();
    snprintf(pl, 768,
        "{\"name\":\"Firmware\",\"unique_id\":\"openprofalux_update\",\"object_id\":\"openprofalux_update\","
        "\"device_class\":\"firmware\",\"state_topic\":\"openprofalux/update/state\","
        "\"command_topic\":\"openprofalux/update/install\",\"payload_install\":\"INSTALL\","
        "\"availability_topic\":\"openprofalux/%s/status\",\"payload_available\":\"online\",\"payload_not_available\":\"offline\","
        "\"device\":{\"identifiers\":[\"openprofalux\"],\"name\":\"%s\",\"manufacturer\":\"isno.fr\",\"model\":\"OpenProfalux\"}}",
        s_device, devname);
    pub_defer("homeassistant/update/openprofalux/config", pl, 1, 1);
    free(pl);
    publish_update_state();
}

/* ── Programmation horaire vers Home Assistant et le portail (sched_task.c, sched_text.c) ──
 * Etat retenu OPF_ROOT SCHED_TOPIC_STATE, republie a chaque changement (API, MQTT, restauration) :
 *   {"presence":true,"ecart":20,"max":16,"programmes":[{"index":1,"actif":true,"libelle":"lun.-ven. 07:30 ouvrir Salon"}],
 *    "generation":N}   (generation : SCHED_JSON_GENERATION, sched.h ; HA ne lit que presence et programmes)
 * HA : un interrupteur « Simulation de presence » et un par programme, sous le meme appareil. Un programme qui
 * disparait voit son annonce effacee (charge vide retenue) ; au premier envoi apres le demarrage, on ne sait pas
 * combien en avaient ete annonces : tout ce qui depasse la liste est efface. Le portail lit le meme etat
 * (greffon cloud). Les commandes arrivent par shutters_mqtt_on_message.
 * Liste retenue OPF_ROOT SCHED_TOPIC_LIST, publiee avec l'etat : le JSON de GET /api/sched (sched_status_json, une
 * seule definition du format), tous les champs de chaque programme et les limites du boitier. Le portail l'affiche
 * et renvoie la liste modifiee par sched/set. Les champs qui dependent de l'heure (maintenant, aujourdhui, fait,
 * prochain) sont ceux de l'instant de la publication, comme une reponse de l'API a cet instant. sched/state reste
 * tel quel : HA le lit. */
static volatile bool s_sched_pending = false;
static int s_sched_announced = SCHED_MAX;   /* annonces HA de programmes faites ; touche par la seule tache sh_bulk */

/* Rappel de sched_task (sched_set_change_cb) : pose une demande, traitee par sh_bulk. La restauration l'appelle
 * SOUS le LOCK : il n'en prend aucun (bulk_spawn n'utilise qu'une section critique). */
static void on_sched_change(void) { s_sched_pending = true; bulk_spawn(); }

/* Nouvel essai d'une publication des horaires perdue (regle dans sched_text.h, testee) : arme par sh_bulk quand
 * publish_sched echoue, consulte par tick_task a chaque tour, sous cette section critique. */
static sched_retry_t s_sched_retry;
static portMUX_TYPE s_sched_retry_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t sched_clock_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }   /* boucle tous les 49 jours */
static void sched_publish_failed(void) {
    taskENTER_CRITICAL(&s_sched_retry_mux);
    sched_retry_failed(&s_sched_retry, sched_clock_ms());
    uint32_t delay_ms = s_sched_retry.delay_ms;
    taskEXIT_CRITICAL(&s_sched_retry_mux);
    ESP_LOGW(TAG, "horaires : publication incomplete (memoire ou file pleine), nouvel essai dans %u s", (unsigned)(delay_ms / 1000));
}
static void sched_publish_done(void) {
    taskENTER_CRITICAL(&s_sched_retry_mux);
    sched_retry_done(&s_sched_retry);
    taskEXIT_CRITICAL(&s_sched_retry_mux);
}
/* Echeance venue : la publication complete est redemandee, par le meme chemin qu'un changement (sh_bulk). */
static void sched_retry_poll(void) {
    taskENTER_CRITICAL(&s_sched_retry_mux);
    bool due = sched_retry_due(&s_sched_retry, sched_clock_ms());
    taskEXIT_CRITICAL(&s_sched_retry_mux);
    if (due) on_sched_change();
}

/* Les textes des horaires vers HA s'ecrivent au fil de l'eau (sched_text.c, json_out.c), en deux passes : la
 * longueur, puis le texte dans un tampon a sa juste taille. Un arbre cJSON coutait plusieurs fois le texte. */
/* L'etat publie, sur le tas (a liberer), NULL sans memoire : jamais un etat tronque. */
static char *sched_state_json(const sched_prog_t *progs, int n, const sched_opts_t *o, uint32_t generation) {
    size_t len = sched_state_write(progs, n, o, generation, NULL, 0);
    char *js = len != JSON_OUT_BAD ? malloc(len + 1) : NULL;
    if (js && sched_state_write(progs, n, o, generation, js, len + 1) != len) { free(js); js = NULL; }
    return js;
}

/* Annonce HA d'un interrupteur des horaires (un nom de volet peut contenir des guillemets : json_out les echappe).
 * Appele SOUS LOCK, comme pub_defer. Rend faux si l'annonce n'est pas partie dans la file. */
static bool announce_sched_switch(const char *config_topic, const char *name, const char *uid, const char *command_topic,
                                  const char *value_template, const char *icon) {
    char avail[64]; snprintf(avail, sizeof(avail), "openprofalux/%s/status", s_device);
    const sched_ha_switch_t sw = {
        .name = name, .unique_id = uid, .command_topic = command_topic, .state_topic = OPF_ROOT SCHED_TOPIC_STATE,
        .value_template = value_template, .icon = icon,
        .availability_topic = avail, .payload_available = "online", .payload_not_available = "offline",
        .device_identifier = HA_DEVICE_IDENTIFIER, .device_name = ha_device_label(), .manufacturer = "isno.fr", .model = "OpenProfalux",
    };
    size_t len = sched_ha_switch_write(&sw, NULL, 0);
    char *pl = len != JSON_OUT_BAD ? malloc(len + 1) : NULL;
    if (pl && sched_ha_switch_write(&sw, pl, len + 1) != len) { free(pl); pl = NULL; }
    if (!pl) { ESP_LOGE(TAG, "horaires : annonce HA %s non construite (memoire)", uid); return false; }
    bool queued = pub_defer(config_topic, pl, 1, 1);
    free(pl);
    return queued;
}

/* La liste complete (portail) : jusqu'a quelques Ko pour 16 programmes. Construite hors LOCK, comme l'etat :
 * sched_status_json lit la nature des cibles (shutters_target_kind prend le LOCK). Publiee DIRECTEMENT depuis son
 * texte (mqtt_pub_retained_direct), sans passer par les files : par elles, elle etait copiee trois fois (file
 * differee, puis une copie par connexion), et apres une reconnexion la copie ne trouvait plus de bloc de 2,8 Ko
 * (mesure du 2026-12-03 sur l'ATOM, build de diagnostic : « message perdu (openprofalux/sched/list) » a chaque
 * reconnexion). Le texte publie est le meme, en QoS 0 retenu comme avant ; seul le chemin change. Elle part apres
 * l'etat, qui la precede encore dans la file : publish_sched attend que l'etat soit parti avant de l'appeler. */
static bool publish_sched_list(bool cloud_only) {
    char *list = sched_status_json();
    if (!list) { ESP_LOGE(TAG, "horaires : liste non publiee (memoire)"); return false; }
    int rc = mqtt_pub_retained_direct(OPF_ROOT SCHED_TOPIC_LIST, list, cloud_only);
    free(list);
    if (rc == MQTT_PUB_LOST) ESP_LOGE(TAG, "horaires : liste non publiee (envoi)");
    return rc != MQTT_PUB_LOST;
}

#define SCHED_HA_ICON "mdi:calendar-clock"
/* Avant chaque annonce HA des horaires (et avant de commencer, a la connexion, apres celles des appareils), on
 * attend que les connexions aient tout envoye et que le broker ait accuse leurs QoS 1 (mqtt_wait_drained, au plus
 * MQTT_DRAIN_WAIT_MS). Mesure le 2026-12-03 sur l'ATOM (16 programmes, Wi-Fi a 300 ms de RTT) : les 17 annonces
 * lancees d'un coup faisaient tomber le tas sous 100 o, et l'etat et la liste, publies juste avant, ne trouvaient
 * plus de quoi s'ecrire. Passe le delai, on publie quand meme : un echec arme le nouvel essai. */
/* Publie l'etat des horaires (vers les deux brokers, ou le cloud seul a sa reconnexion) et, avec discovery, leurs
 * annonces HA. Un message par lot, vide hors LOCK avant le suivant (comme pub_bulk). Jamais sous le LOCK : la
 * copie des horaires prend leur propre verrou (ordre : jamais celui des horaires en tenant celui des volets).
 * Un message perdu en route (memoire, file pleine) arme un nouvel essai de TOUT (sched_publish_failed) : l'etat,
 * la liste et les annonces sont retenus, les republier ne change que ce qui manquait. */
static void publish_sched(bool discovery, bool cloud_only) {
    if (!s_mqtt_ready && !mqtt_cloud_is_connected()) return;   /* aucune connexion : chacune republie a son retour */
    if (discovery) mqtt_wait_drained(MQTT_DRAIN_WAIT_MS);   /* les annonces d'avant (appareils, connexion) sont parties */
    sched_prog_t *progs = malloc(SCHED_MAX * sizeof(*progs));
    if (!progs) { ESP_LOGE(TAG, "horaires : etat non publie (memoire)"); sched_publish_failed(); return; }
    bool ok = true;
    memstage("S-attente");
    sched_opts_t o; uint32_t gen = 0; int n = sched_snapshot(progs, &o, &gen);
    char *st = sched_state_json(progs, n, &o, gen);
    if (!st) { ESP_LOGE(TAG, "horaires : etat non publie (memoire)"); ok = false; }
    LOCK();
    s_pub_cloud_only = cloud_only;
    if (st && !pub_defer(OPF_ROOT SCHED_TOPIC_STATE, st, 0, 1)) ok = false;
    s_pub_cloud_only = false;
    bool ha = discovery && s_mqtt_ready;   /* les annonces HA ne vont qu'au broker local */
    if (ha && !announce_sched_switch("homeassistant/switch/openprofalux_sched_presence/config", "Simulation de presence",
                                     "openprofalux_sched_presence", OPF_ROOT SCHED_TOPIC_PRESENCE_SET,
                                     "{{ '" SCHED_SWITCH_ON "' if value_json.presence else '" SCHED_SWITCH_OFF "' }}", SCHED_HA_ICON))
        ok = false;
    UNLOCK();
    free(st);   /* copie dans la file */
    if (!pub_flush()) ok = false;
    memstage("S-etat");
    mqtt_wait_drained(MQTT_DRAIN_WAIT_MS);   /* l'etat est parti : la liste, publiee hors file, ne le double pas */
    if (!publish_sched_list(cloud_only)) ok = false;
    memstage("S-liste");
    if (ha) {
        int upto = n > s_sched_announced ? n : s_sched_announced;
        bool announced = true;
        /* au premier echec, on s'arrete : le nouvel essai refait tout, inutile de presser un tas deja vide */
        for (int i = 0; announced && i < upto; i++) {
            char topic[96], uid[48], cmd[96];
            snprintf(uid, sizeof(uid), "openprofalux_sched_%d", i + 1);
            snprintf(topic, sizeof(topic), "homeassistant/switch/%s/config", uid);
            mqtt_wait_drained(MQTT_DRAIN_WAIT_MS);   /* une annonce a la fois : la precedente est partie et accusee */
            LOCK();
            if (i < n) {
                char label[SCHED_LABEL_LEN], name[SCHED_LABEL_LEN + 24], tpl[160];
                if (sched_label(&progs[i], label, sizeof(label)) < 0) snprintf(label, sizeof(label), "?");
                snprintf(name, sizeof(name), "Programme %d : %s", i + 1, label);
                snprintf(cmd, sizeof(cmd), OPF_ROOT SCHED_TOPIC_PROGRAM "%d" SCHED_PROGRAM_SET_SUFFIX, i + 1);
                /* l'etat d'un programme dans la liste ; absent (liste raccourcie avant l'effacement) : OFF */
                snprintf(tpl, sizeof(tpl), "{{ '" SCHED_SWITCH_ON "' if (value_json.programmes | length) >= %d and value_json.programmes[%d].actif"
                         " else '" SCHED_SWITCH_OFF "' }}", i + 1, i);
                announced = announce_sched_switch(topic, name, uid, cmd, tpl, SCHED_HA_ICON);
            } else {
                announced = pub_defer(topic, "", 1, 1);   /* vide + retenu : HA retire l'interrupteur du programme disparu */
            }
            UNLOCK();
            if (!pub_flush()) announced = false;
        }
        /* En echec, les places a effacer sont gardees : le nouvel essai les efface encore. */
        s_sched_announced = announced ? n : upto;
        if (!announced) ok = false;
    }
    free(progs);
    if (!ok) sched_publish_failed();
    else if (discovery && !cloud_only) sched_publish_done();   /* seule une publication complete solde un essai */
}

/* Une commande d'horaires refusee : l'etat est republie, pour que l'interrupteur (HA, portail) revienne a ce qui
 * est vraiment en vigueur. */
static void sched_cmd_result(const char *what, sched_set_rc_t rc, const char *err) {
    if (rc == SCHED_SET_OK) return;
    ESP_LOGW(TAG, "horaires : %s refuse (%s)", what, err);
    on_sched_change();
}

/* Publications EN MASSE (decouverte HA, republication vers le cloud) : un appareil par lot, chaque
 * lot vide hors LOCK (pub_flush) avant le suivant. Tout empile d'un coup depassait PUB_DEFER_BUDGET
 * des une douzaine de volets : 24 volets aux noms courts perdaient 15 annonces, a chaque connexion,
 * sans reessai (revue de la PR #124). Un lot = un appareil, toujours tres en dessous du budget.
 * Chaque lot attend que le precedent soit parti et accuse (mqtt_wait_drained) : mesure du 2026-12-03 sur
 * l'ATOM (build de diagnostic, memstage), les annonces de 4 volets et 7 piles de telecommandes enchainees a
 * la reconnexion faisaient tomber le tas a 16 o, non par les copies en file (2 Ko au plus) mais par les trames
 * en vol sur les deux connexions (tampons Wi-Fi, chiffrement, pbufs TCP).
 * L'index est relu sous LOCK a chaque tour : la liste peut changer entre deux lots. */
typedef void (*bulk_fn)(int i);
static void announce_volet_at(int i) { announce_one(&s_volets[i]); }
static void announce_batt_at(int i)  { if (s_remotes[i].name[0]) announce_batt(&s_remotes[i]); }   /* pile des telecommandes nommees */
static void resync_volet_at(int i)   { publish_volet_state(&s_volets[i]); }
static void resync_batt_at(int i)    { publish_batt_state(&s_remotes[i]); }
static void pub_bulk(const int *count, bulk_fn fn, bool cloud_only) {
    for (int i = 0;; i++) {
        mqtt_wait_drained(MQTT_DRAIN_WAIT_MS);   /* un lot a la fois : le precedent est parti et accuse */
        LOCK();
        bool more = i < *count;
        if (more) { s_pub_cloud_only = cloud_only; fn(i); s_pub_cloud_only = false; }
        UNLOCK();
        if (!more) return;
        pub_flush();
    }
}

/* Les deux rappels de connexion (local et cloud) tournent dans la tache esp-mqtt, qui tient le
 * verrou de son client : la tache d'envoi (mqtt_bridge.c) ne peut rien publier avant leur retour.
 * Publier ici en masse remplissait la file d'envoi (6 Ko), puis attendait et perdait le reste, en
 * bloquant la connexion (revue de la PR #130). Les rappels posent donc une DEMANDE, traitee par une
 * tache a part (bulk_task), pendant que l'envoi vide la file au fil des lots. */
static volatile bool s_announce_pending = false;
static volatile bool s_resync_pending = false;
static volatile bool s_click_pending = false;

void shutters_mqtt_announce(const char *device) {
    LOCK();
    strlcpy(s_device, (device && *device) ? device : "op", sizeof(s_device));
    s_mqtt_ready = true;
    counters_expect();
    UNLOCK();
    s_announce_pending = true;   /* -> announce_all, dans sh_bulk */
    bulk_spawn();
}

static void announce_all(void) {
    memstage("A-debut");
    pub_bulk(&s_extras_n, announce_extra_at, false);   /* ecoute RF, derniere trame, entite update (un lot chacune) */
    memstage("A-extras");
    pub_bulk(&s_nvolets, announce_volet_at, false);
    memstage("A-volets");
    pub_bulk(&s_nremotes, announce_batt_at, false);
    memstage("A-piles");
    /* horaires : etat + interrupteurs HA. A chaque connexion, toutes les places au-dela de la liste sont effacees :
     * un effacement perdu pendant une deconnexion (file d'envoi videe) serait sinon oublie pour de bon. */
    s_sched_announced = SCHED_MAX;
    publish_sched(true, false);
    memstage("A-horaires");
    s_click_pending = true;   /* -> oic_service_announce, au tour suivant de sh_bulk */
    /* NB : plus de flush en masse du ring ici. Les frames/log/<slot> sont QoS1 RETAINED
     * (le broker les garde deja) + persistees en SPIFFS ; re-pousser tout le ring (jusqu'a
     * 1000 QoS1) SOUS LOCK dans la tache MQTT tenait le LOCK trop longtemps -> httpd/commandes
     * figes ("plante"). Les nouvelles trames sont publiees en direct par shutters_on_rx. */
    ESP_LOGI(TAG, "HA discovery publiee pour %d cover(s), device=%s", s_nvolets, s_device);
}

/* Connexion cloud (re)etablie : le portail n'a rien vu de ce qui s'est passe avant, et un appareil
 * qui ne bouge pas ne republie rien. On republie description et etat de chaque appareil. */
void shutters_cloud_resync(void) { s_resync_pending = true; bulk_spawn(); }   /* -> resync_all, dans sh_bulk */

void shutters_click_changed(void) { s_click_pending = true; bulk_spawn(); }   /* -> oic_service_announce, dans sh_bulk */
bool shutters_mqtt_names(char *device, size_t cap, char *label, size_t label_cap) {
    if (!s_mqtt_ready) return false;
    LOCK(); strlcpy(device, s_device, cap); UNLOCK();
    strlcpy(label, ha_device_label(), label_cap);
    return true;
}
bool shutters_publish(const char *topic, const char *payload, bool retain) {
    if (!s_mqtt_ready) return false;
    LOCK(); const bool kept = pub_defer(topic, payload, 0, retain); UNLOCK();
    pub_flush();
    return kept;
}
static void resync_all(void) {
    /* tout part vers le cloud seul, espace (voir pub_flush), par lots (voir pub_bulk) */
    pub_bulk(&s_nvolets, resync_volet_at, true);
    pub_bulk(&s_nremotes, resync_batt_at, true);                                 /* pile des telecommandes */
    LOCK();
    s_pub_cloud_only = true;
    s_remotes_force = true; remotes_sync();                                      /* telecommandes connues et ignorees */
    s_pub_cloud_only = false;
    UNLOCK();
    pub_flush();                 /* hors LOCK (anti-deadlock), comme a la connexion locale */
    LOCK();
    s_pub_cloud_only = true;
    publish_update_state();                                                      /* version installee / derniere */
    pub_defer("openprofalux/listen/state", s_log_frames ? "ON" : "OFF", 0, 1);    /* ecoute permanente (portail) */
    s_pub_cloud_only = false;
    UNLOCK();
    pub_flush();
    memstage("R-etats");
    publish_sched(false, true);  /* horaires (portail) */
    memstage("R-horaires");
    ESP_LOGI(TAG, "cloud : etat de %d appareil(s), %d telecommande(s), version et ecoute republies", s_nvolets, s_nremotes);
}

/* Tache NEE A LA DEMANDE pour les publications en masse, comme sh_upd : ni la tache esp-mqtt (son
 * verrou bloque l'envoi, voir s_announce_pending), ni tick_task, qui arrete les volets envoyes vers
 * une position intermediaire : la republication vers le cloud attend 30 ms par message (plus de 2 s
 * pour 24 volets), et le volet aurait depasse sa cible pendant ce temps (revue de la PR #130).
 * Elle traite les demandes jusqu'a ce qu'il n'y en ait plus, puis se supprime et rend sa pile. */
/* 1552 o mesures sur l'ATOM le 2026-11-17 (2 volets, 8 telecommandes), + 1 Ko ; + 512 o pour la liste des horaires
 * (sched/list) : publish_sched 672 o, sched_status_json 176, puis shutters_target_kind 320 ou l'ecriture cJSON
 * (96 o par niveau, 4 niveaux), cadres mesures par -fstack-usage le 2026-12-02. Le journal de fin de tache dit
 * la pile vraiment utilisee. + 1 Ko le 2026-12-29 : 2756 o sur 3072 releves sur une Super (5 volets, 16 telecommandes,
 * 3 horaires, carte Click) apres la republication vers le cloud, il ne restait que 316 o. */
#define BULK_STACK 4096
static TaskHandle_t s_bulk_task = NULL;   /* non NULL = la tache tourne ou va tourner */
static portMUX_TYPE s_bulk_mux = portMUX_INITIALIZER_UNLOCKED;

static void bulk_task(void *arg) {
    (void)arg;
    for (;;) {
        if (s_announce_pending) { s_announce_pending = false; announce_all(); }
        if (s_resync_pending)   { s_resync_pending = false; resync_all(); }
        if (s_sched_pending)    { s_sched_pending = false; publish_sched(true, false); }   /* horaires changes */
        if (s_click_pending)    { s_click_pending = false; oic_service_announce(); }   /* carte Click */
        /* fin decidee sous la meme section que la creation : une demande posee entre-temps
         * trouve soit cette tache encore la (elle boucle), soit la place libre (nouvelle tache) */
        taskENTER_CRITICAL(&s_bulk_mux);
        bool more = s_announce_pending || s_resync_pending || s_sched_pending || s_click_pending;
        if (!more) s_bulk_task = NULL;
        taskEXIT_CRITICAL(&s_bulk_mux);
        if (!more) break;
    }
    ESP_LOGI(TAG, "publications en masse : pile %u/%u o utilises", (unsigned)(BULK_STACK - uxTaskGetStackHighWaterMark(NULL)),
             (unsigned)BULK_STACK);
    vTaskDelete(NULL);
}

/* Lance la tache si une demande attend et qu'aucune ne tourne. Sans memoire, la demande reste
 * posee : tick_task rappelle cette fonction a chaque tour, la publication part des que possible. */
static void bulk_spawn(void) {
    if (!s_announce_pending && !s_resync_pending && !s_sched_pending && !s_click_pending) return;
    taskENTER_CRITICAL(&s_bulk_mux);
    bool busy = s_bulk_task != NULL;
    if (!busy) s_bulk_task = (TaskHandle_t)1;   /* reserve la place avant de creer, hors section */
    taskEXIT_CRITICAL(&s_bulk_mux);
    if (busy) return;
    TaskHandle_t t = NULL;
    if (xTaskCreate(bulk_task, "sh_bulk", BULK_STACK, NULL, 4, &t) != pdPASS) {
        taskENTER_CRITICAL(&s_bulk_mux);
        s_bulk_task = NULL;
        taskEXIT_CRITICAL(&s_bulk_mux);
        return;
    }
    taskENTER_CRITICAL(&s_bulk_mux);
    if (s_bulk_task == (TaskHandle_t)1) s_bulk_task = t;   /* deja finie : elle a remis NULL */
    taskEXIT_CRITICAL(&s_bulk_mux);
}

void shutters_mqtt_lost(void) {
    LOCK();
    bool was = s_mqtt_ready;
    s_mqtt_ready = false;   /* broker perdu : le statut UI repasse a deconnecte */
    UNLOCK();
    if (was) ESP_LOGW(TAG, "MQTT perdu : statut hors ligne");   /* au passage seulement, pas a chaque essai rate */
}

void shutters_mqtt_on_message(const char *topic, const char *data, int len) {
    /* Horaires (HA, portail) : la liste entiere (le JSON de POST /api/sched), ou une commande ciblee. Tout passe
     * par sched_task, le meme chemin que l'API : controle, ecriture en NVS, application, puis republication. */
    if (!strcmp(topic, OPF_ROOT SCHED_TOPIC_SET)) {
        char *body = malloc((size_t)len + 1), err[128] = "memoire";
        sched_set_rc_t rc = SCHED_SET_NOT_SAVED;
        if (body) { memcpy(body, data, (size_t)len); body[len] = '\0'; rc = sched_set_json(body, err, sizeof(err)); }
        free(body);
        /* Refus : la raison part d'abord (non retenue), puis sched/list est republiee telle quelle. Sans elle, le
         * portail prendrait cette republication pour l'accord du boitier. */
        if (rc != SCHED_SET_OK) {
            LOCK();
            pub_defer(OPF_ROOT SCHED_TOPIC_REFUSED, err, 0, 0);
            UNLOCK();
            pub_flush();
        }
        sched_cmd_result("liste", rc, err);
        return;
    }
    if (!strcmp(topic, OPF_ROOT SCHED_TOPIC_PRESENCE_SET)) {
        int on = sched_switch_payload(data, len);
        char err[128] = "commande ni ON ni OFF";
        sched_cmd_result("simulation de presence", on < 0 ? SCHED_SET_REFUSED : sched_set_presence(on == 1, err, sizeof(err)), err);
        return;
    }
    if (!strncmp(topic, OPF_ROOT SCHED_TOPIC_PROGRAM, strlen(OPF_ROOT SCHED_TOPIC_PROGRAM))) {
        int idx = sched_program_from_topic(topic + strlen(OPF_ROOT SCHED_TOPIC_PROGRAM)), on = sched_switch_payload(data, len);
        char err[128] = "programme ou commande invalide";
        sched_cmd_result("programme", idx < 0 || on < 0 ? SCHED_SET_REFUSED : sched_set_program_on(idx, on == 1, err, sizeof(err)), err);
        return;
    }
    /* Entite update HA : HA publie "INSTALL" -> on lance l'OTA de la derniere version connue. */
    if (!strcmp(topic, "openprofalux/update/install")) {
        update_install();   /* telecharge + reboot, hors de la tache MQTT (voir ota.c) */
        return;
    }
    /* Retour a la version precedente (portail, avec confirmation cote utilisateur) : seulement si une
     * version valide attend dans l'autre partition ; redemarre aussitot. */
    if (!strcmp(topic, "openprofalux/ota/rollback")) {
        if (len == 8 && !memcmp(data, "ROLLBACK", 8) && ota_rollback_possible()) {
            ESP_LOGW(TAG, "portail -> retour a la version precedente");
            ota_rollback();   /* reboote, ou echoue s'il n'y a pas d'image precedente valide */
        } else {
            ESP_LOGW(TAG, "retour a la version precedente refuse (commande ou image precedente)");
        }
        return;
    }
    /* Switch HA "Ecoute RF permanente" (commande) */
    if (!strcmp(topic, "openprofalux/listen/set")) {
        shutters_set_log_frames(len >= 2 && !strncasecmp(data, "ON", 2));   /* publie l'etat + re-annonce */
        return;
    }
    /* Etat retained (publie par nous) : restaure l'ecoute au boot si differente. Garde anti-boucle. */
    if (!strcmp(topic, "openprofalux/listen/state")) {
        bool on = (len >= 2 && !strncasecmp(data, "ON", 2));
        if (on != s_log_frames) shutters_set_log_frames(on);   /* re-echo ignore (meme valeur) */
        return;
    }
    /* Repeuplement du ring depuis MQTT (retained frames/log/<slot>) : rempli si slot vide (NVS vide). */
    if (!strncmp(topic, "openprofalux/frames/log/", 24)) {
        int slot = atoi(topic + 24);
        cJSON *j = cJSON_ParseWithLength(data, len);
        if (j) {
            const char *ser = cJSON_GetStringValue(cJSON_GetObjectItem(j, "serial"));
            const char *bs  = cJSON_GetStringValue(cJSON_GetObjectItem(j, "button"));
            const char *hs  = cJSON_GetStringValue(cJSON_GetObjectItem(j, "hop"));
            cJSON *tj = cJSON_GetObjectItem(j, "t"), *rj = cJSON_GetObjectItem(j, "rssi");
            if (ser && hs)
                ring_fill_from_mqtt(slot, ser,
                    bs ? (uint8_t)strtoul(bs, NULL, 16) : 0, (uint32_t)strtoul(hs, NULL, 16),
                    tj ? (uint32_t)cJSON_GetNumberValue(tj) : 0, rj ? (int8_t)cJSON_GetNumberValue(rj) : 0);
            cJSON_Delete(j);
        }
        return;
    }
    /* Synchro compteur : une autre carte (ou nous) a emis ce serial -> on garde le MAX (ne recule jamais). */
    if (!strncmp(topic, "openprofalux/counter/", 21)) {
        uint32_t serial = strtoul(topic + 21, NULL, 16);
        char nb[8]; int k = len < 7 ? len : 7; memcpy(nb, data, k); nb[k] = 0;
        uint16_t rx = (uint16_t)atoi(nb);
        LOCK();
        for (int i = 0; i < s_nvolets; i++)
            if (s_volets[i].virt && s_volets[i].proto != VOLET_PROTO_IO && s_volets[i].virt_serial == serial) {
                uint16_t keep = vc_keep(rx, s_volets[i].virt_counter);
                if (keep != s_volets[i].virt_counter) { s_volets[i].virt_counter = keep; save_cfg(); }
                counter_heard(&s_volets[i], rx);
                break;
            }
        UNLOCK();
        return;
    }
    if (!strncmp(topic, MOTION_TOPIC, sizeof(MOTION_TOPIC) - 1)) { motion_received(topic + sizeof(MOTION_TOPIC) - 1, data, len); return; }
    /* Verrou d'emission : une AUTRE carte emet ce serial -> on se refuse ~3 s (auto-expire). */
    if (!strncmp(topic, "openprofalux/busy/", 18)) {
        uint32_t serial = strtoul(topic + 18, NULL, 16);
        int idx = sync_idx_by_serial(serial);
        if (idx >= 0 && !s_self_emit[idx])   /* pas notre propre echo */
            s_busy_until[idx] = (len >= 1 && data[0] == '1') ? (sync_now_ms() + SYNC_STALE_MS) : 0;
        return;
    }
    /* Telecommandes connues (portail cloud, point 7) : la cible est le slug du serial (7 chiffres hexa).
     *   remote/<slug>/set     DELETE | IGNORE   (refuse si un volet s'en sert, comme en local)
     *   remote/<slug>/config  {"name":"..."}    (renommer ; vide = sans nom)
     *   ignored/<slug>/set    ACCEPT            (n'est plus ignoree ; revient a son prochain appui) */
    {
        static const char R[] = "openprofalux/remote/", I[] = "openprofalux/ignored/";
        bool is_r = !strncmp(topic, R, sizeof(R) - 1), is_i = !strncmp(topic, I, sizeof(I) - 1);
        if (is_r || is_i) {
            const char *after = topic + (is_r ? sizeof(R) : sizeof(I)) - 1, *slash = strchr(after, '/');
            char serial[SH_SERIAL_LEN];
            size_t n = slash ? (size_t)(slash - after) : 0;
            bool hex = n == REMOTE_SERIAL_DIGITS;
            for (size_t i = 0; hex && i < n; i++) hex = isxdigit((unsigned char)after[i]);
            if (!hex) { ESP_LOGW(TAG, "telecommande : cible invalide (%s)", topic); return; }
            snprintf(serial, sizeof(serial), "0x%.*s", (int)n, after);
            for (char *c = serial + 2; *c; c++) *c = (char)toupper((unsigned char)*c);
            const char *sub = slash + 1, *why = NULL;
            int rc = -1;
            if (is_r && !strcmp(sub, "set") && len == 6 && !memcmp(data, "DELETE", 6)) rc = shutters_delete_remote(serial, &why);
            else if (is_r && !strcmp(sub, "set") && len == 6 && !memcmp(data, "IGNORE", 6)) rc = shutters_ignore_remote(serial, &why);
            else if (is_i && !strcmp(sub, "set") && len == 6 && !memcmp(data, "ACCEPT", 6)) { rc = shutters_unignore_remote(serial); if (rc) why = "pas ignoree"; }
            else if (is_r && !strcmp(sub, "config") && len > 0 && len < 256) {
                char *js = strndup(data, (size_t)len);
                cJSON *j = js ? cJSON_Parse(js) : NULL;
                free(js);
                const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(j, "name"));
                LOCK(); bool known = remote_find(serial) != NULL; UNLOCK();
                if (!known) why = "telecommande inconnue";
                else if (!name || strlen(name) > COVER_NAME_MAX) why = "nom absent ou trop long";
                else rc = shutters_remote_name(serial, name);
                cJSON_Delete(j);
            } else why = "commande inconnue";
            if (rc != 0) ESP_LOGW(TAG, "telecommande %s : %s refuse (%s)", serial, sub, why ? why : "?");
            else ESP_LOGI(TAG, "telecommande %s : %s applique", serial, sub);
            return;   /* la tache republie la liste (remotes_sync) */
        }
    }
    static const char P[] = "openprofalux/cover/";
    if (strncmp(topic, P, sizeof(P) - 1)) return;
    const char *after = topic + sizeof(P) - 1;
    const char *slash = strchr(after, '/');
    if (!slash) return;
    char slug[SH_ID_LEN]; int n = slash - after; if (n >= SH_ID_LEN) n = SH_ID_LEN - 1;
    memcpy(slug, after, n); slug[n] = 0;
    const char *sub = slash + 1;
    /* le topic porte le SLUG -> on retrouve le vrai volet, puis on commande avec son id reel */
    volet_t *v = find_volet_by_slug(slug);
    if (!v) { ESP_LOGW(TAG, "MQTT cmd : volet slug '%s' inconnu", slug); return; }
    char id[SH_ID_LEN]; strlcpy(id, v->id, sizeof(id));
    /* Reglages d'un appareil (portail cloud, docs/CLOUD.md) : {"travel_up_ms":N,"travel_down_ms":N,
     * "orientation":N,"rank":N,"members":["slug",...]}, chaque champ facultatif (les temps de course vont par deux). Tout
     * champ present est verifie contre ses bornes : un seul faux, et rien n'est applique. Puis
     * description et decouverte republiees (le volet peut devenir positionnel, changer de rang). */
    if (!strcmp(sub, "config")) {
        /* borne : de quoi tenir tous les membres possibles en slugs (centrale de SH_MAX_VOLETS appareils) */
        if (len <= 0 || len > 64 + SH_MAX_VOLETS * (SH_ID_LEN + 3)) { ESP_LOGW(TAG, "config '%s' : taille %d refusee", id, len); return; }
        char *js = strndup(data, (size_t)len);
        cJSON *j = js ? cJSON_Parse(js) : NULL;
        free(js);
        cJSON *u = cJSON_GetObjectItem(j, "travel_up_ms"), *d = cJSON_GetObjectItem(j, "travel_down_ms");
        cJSON *o = cJSON_GetObjectItem(j, "orientation"), *k = cJSON_GetObjectItem(j, "rank");
        cJSON *mb = cJSON_GetObjectItem(j, "members");
        bool has_travel = u || d;
        /* membres (centrale ou zone deja creee sur le boitier) : liste de SLUGS -> ids reels, en CSV ;
         * un slug inconnu refuse tout. Un appareil simple n'en a pas (le devenir se fait sur le boitier). */
        /* sur le tas : ce gestionnaire tourne dans la tache MQTT locale ET dans la tache cloud */
        char *members_csv = mb ? calloc(1, SH_MEMBERS_LEN) : NULL;
        bool members_ok = !mb;
        bool central = false;
        if (mb && members_csv) {
            LOCK();   /* la liste des volets ne bouge pas pendant la traduction */
            size_t w = 0; central = v->central; members_ok = cJSON_IsArray(mb) && (central || is_zone(v));
            cJSON *it;
            cJSON_ArrayForEach(it, mb) {
                if (!members_ok) break;
                volet_t *m = cJSON_IsString(it) ? find_volet_by_slug(it->valuestring) : NULL;
                int n = m ? snprintf(members_csv + w, SH_MEMBERS_LEN - w, "%s%s", w ? "," : "", m->id) : -1;
                if (n < 0 || (size_t)n >= SH_MEMBERS_LEN - w) members_ok = false; else w += (size_t)n;
            }
            UNLOCK();
        }
        uint32_t up = cJSON_IsNumber(u) ? (uint32_t)cJSON_GetNumberValue(u) : 0, down = cJSON_IsNumber(d) ? (uint32_t)cJSON_GetNumberValue(d) : 0;
        int ori = cJSON_IsNumber(o) ? (int)cJSON_GetNumberValue(o) : -2, rank = cJSON_IsNumber(k) ? (int)cJSON_GetNumberValue(k) : -2;
        bool ok = j && (has_travel || o || k || mb) && members_ok
            && (!has_travel || (cover_travel_ok(up) && cover_travel_ok(down)))
            && (!o || (ori >= 0 && ori <= COVER_ORIENTATION_MAX))
            && (!k || (rank >= 1 && rank <= COVER_DEVICES_MAX));
        cJSON_Delete(j);
        if (!ok) { ESP_LOGW(TAG, "config '%s' refusee (champ absent ou hors bornes)", id); free(members_csv); return; }
        if ((has_travel && shutters_calibrate(id, up, down) != 0) || (ori >= 0 && shutters_set_orientation(id, ori) != 0)
            || (rank >= 1 && shutters_set_rank(id, rank) != 0)) { free(members_csv); return; }
        if (mb) {
            /* centrale : sa liste de diffusion ; zone : ses suiveurs, avec les regles de la zone (pas de
             * centrale ni de zone suiveuse). Une zone videe redevient un volet simple, comme en local. */
            const char *why = NULL;
            int rc = central ? shutters_set_central_members(id, members_csv, &why) : shutters_set_followers(id, members_csv, &why);
            free(members_csv);
            if (rc != 0) { ESP_LOGW(TAG, "config '%s' : membres refuses (%s)", id, why ? why : "?"); return; }
        }
        ESP_LOGI(TAG, "config '%s' appliquee", id);
        LOCK();
        /* le rang peut avoir change pour tous : chacun republie le sien */
        for (int i = 0; i < s_nvolets; i++) publish_volet_state(&s_volets[i]);
        volet_t *cv = find_volet(id);
        if (cv) announce_one(cv);
        UNLOCK();
        pub_flush();   /* hors LOCK (anti-deadlock), comme a la connexion */
        return;
    }
    char payload[16]; int m = len < 15 ? len : 15; memcpy(payload, data, m); payload[m] = 0;
    if (!s_mqtt_obey) { ESP_LOGW(TAG, "MQTT cmd ignoree (obey=OFF) pour '%s'", id); return; }   /* carte secondaire : une seule carte emet un volet partage */
    if (!strcmp(sub, "set")) {
        if      (!strcasecmp(payload, "OPEN"))  shutters_cmd_synced(id, "up", 0);
        else if (!strcasecmp(payload, "CLOSE")) shutters_cmd_synced(id, "down", 0);
        else if (!strcasecmp(payload, "STOP"))  shutters_cmd_synced(id, "stop", 0);
    } else if (!strcmp(sub, "set_position")) {
        shutters_cmd_synced(id, "pos", 100 - atoi(payload));   /* HA envoie le % d'ouverture -> on convertit en fermeture */
    }
}

/* L'ecoute radio est necessaire pour DEUX raisons independantes :
 *  - suivre la position via une vraie telecommande  -> des qu'au moins un volet est appris,
 *  - collecter le dataset slide                      -> si l'option "capture" est ON.
 * On ecoute donc si l'une OU l'autre est vraie. */
/* Observateur des trames recues (shutters_observe_air) : non NULL pendant une session qui a besoin
 * d'entendre l'air, comme un enrolement qui retient la telecommande d'origine. */
static volatile shutters_air_observer_t s_air_observer = NULL;

/* La radio n'ecoute qu'une modulation a la fois. L'ecoute permanente passe donc en io seulement quand elle ne prive
 * personne : au moins un volet io avec sa telecommande d'origine, et aucun appareil d'un autre protocole (une
 * centrale n'a pas de radio a elle). Un observateur (enrolement Profalux) reprend l'ecoute OOK. */
static void update_io_following(void) {
    bool followed = false, other = false;
    for (int i = 0; i < s_nvolets; i++) {
        const volet_t *v = &s_volets[i];
        if (v->central) continue;
        if (v->proto == VOLET_PROTO_BUBENDORFF) continue;   /* ses telecommandes ne s'entendent pas encore : rien a lui prendre */
        if (v->proto != VOLET_PROTO_IO) other = true;
        else if (v->n_serials > 0) followed = true;
    }
    radio_set_io_following(s_log_frames && s_air_observer == NULL && followed && !other);
}

static void update_listening(void) {
    /* Ecoute permanente = uniquement si l'option est activee. Evite la saturation
     * (boucle RMT sur le bruit OOK) en usage normal. L'apprentissage et le rejeu
     * n'en dependent pas ; seuls le RF debug live, le suivi de position via la vraie
     * telecommande et le dataset MQTT necessitent cette ecoute. Un observateur la demande aussi, le
     * temps de sa session : sans elle, les gestes faits a la telecommande pendant un enrolement ne
     * seraient pas entendus. */
    radio_set_listening(s_log_frames || s_air_observer != NULL);
    update_io_following();
}

void shutters_observe_air(shutters_air_observer_t observer) {
    s_air_observer = observer;
    update_listening();
}

void shutters_set_log_frames(bool on) {
    s_log_frames = on;
    update_listening();
    LOCK();
    save_cfg();                                        /* persiste l'ecoute permanente -> restauree au boot */
    for (int i = 0; i < s_nvolets; i++) announce_one(&s_volets[i]);   /* re-publie la decouverte : position apparait/disparait selon l'option */
    /* etat du switch HA et du portail : sans condition sur la liaison locale, le cloud peut etre
     * connecte sans elle (pub_defer sert les deux) */
    pub_defer("openprofalux/listen/state", on ? "ON" : "OFF", 0, 1);
    UNLOCK();
    pub_flush();
    ESP_LOGI(TAG, "log_frames=%d", on);
}
void shutters_set_mqtt_obey(bool on) { s_mqtt_obey = on; ESP_LOGI(TAG, "mqtt_obey=%d", on); }
bool shutters_mqtt_obey(void) { return s_mqtt_obey; }

/* Trame confirmee d'un autre protocole que KeeLoq (Somfy RTS, CAME), recue par l'ecoute permanente :
 * le journal RF (« Trames en direct ») et, si la capture est active, MQTT, comme une trame KeeLoq.
 * Rien d'autre : ni liste des telecommandes, ni pile, ni suivi de position, qui sont KeeLoq. Le code
 * tournant distingue deux appuis ; un code fixe prend le numero de serie de la confirmation. */
void shutters_on_rx_proto(int radio, int decoder, const char *bits, int8_t rssi, uint32_t series) {
    uint32_t id = 0, rolling = 0; uint8_t button = 0; bool has_rolling = false;
    const rx_decoder_desc_t *d = rx_decoder(decoder);
    if (!d || !rx_decoder_fields(decoder, bits, &id, &button, &rolling, &has_rolling)) return;
    /* Code fixe : le numero de serie de la confirmation repart de 1 a chaque demarrage, et le journal RF
     * restaure ses anciennes entrees : decale d'une base tiree au demarrage, sans quoi un nouvel appui
     * passerait pour un doublon d'une entree restauree (revue Codex de la PR #200). */
    static uint32_t s_series_base = 0;
    if (!s_series_base) s_series_base = esp_random() | 1u;
    const uint32_t hop = has_rolling ? rolling : s_series_base + series;
    ESP_LOGI(TAG, "RX %s radio=%d id=0x%07X bouton=0x%X code=0x%08X rssi=%d dBm",
             d->name, radio, (unsigned)id, button, (unsigned)hop, rssi);
    bool do_pub = false; int pub_slot = -1; char pub_lf[160];
    char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07X", (unsigned)id);
    LOCK();
    if (!ring_contains_proto(shex, hop, (uint8_t)decoder)) {
        int slot = s_rfhead;
        rfrec_t *r = &s_rf[s_rfhead];
        time_t now = time(NULL);
        uint32_t t = (now > 1600000000) ? (uint32_t)now : 0;
        r->t = t; r->button = button; r->hop = hop; r->rssi = rssi;
        r->proto = (uint8_t)decoder; r->radio = (uint8_t)radio;
        strlcpy(r->serial, shex, SH_SERIAL_LEN);
        s_rfhead = (s_rfhead + 1) % s_rf_n;
        s_ring_dirty = true;
        if (s_log_frames && s_mqtt_ready) {
            snprintf(pub_lf, sizeof(pub_lf), "{\"proto\":\"%s\",\"radio\":%d,\"serial\":\"%s\",\"button\":\"0x%X\",\"hop\":\"0x%08X\",\"rssi\":%d,\"t\":%u}",
                     d->name, radio, shex, button, (unsigned)hop, rssi, (unsigned)t);
            pub_slot = slot; do_pub = true;
        }
    }
    /* Une telecommande 433 associee a un volet le suit comme une Profalux : la fonction de suivi commune,
     * avec les boutons declares sur le volet, ou a defaut ceux du protocole (Somfy RTS). Un code fixe
     * (CAME) n'a que les boutons declares. Toujours, comme shutters_on_rx : idempotent sur les repetitions. */
    moved_t moved = { .id = "" };
    if (decoder == RX_DEC_SOMFY_RTS) track_shutter_position(shex, button, SOMFY_RTS_CMD_UP, SOMFY_RTS_CMD_DOWN, SOMFY_RTS_CMD_MY, &moved);
    else track_shutter_position(shex, button, 0, 0, 0, &moved);
    /* Ecran du mikroBUS : la trame 433 comme une KeeLoq (protocole, volet associe, commande, niveau).
     * Une commande Somfy se lit par l'enumeration du moteur quand aucun volet ne declare ses boutons. */
    static const box_proto_t PROTO_OF[RX_DEC_COUNT] = {
        [RX_DEC_KEELOQ] = BOX_PROTO_KEELOQ, [RX_DEC_SOMFY_RTS] = BOX_PROTO_SOMFY_RTS,
        [RX_DEC_CAME_TOP432] = BOX_PROTO_CAME_TOP432,
    };
    box_frame_t df;
    describe_frame(shex, button, rssi, PROTO_OF[decoder], &df);
    if (decoder == RX_DEC_SOMFY_RTS && df.action == BOX_ACTION_NONE) {
        if (button == SOMFY_RTS_CMD_UP) df.action = BOX_ACTION_OPEN;
        else if (button == SOMFY_RTS_CMD_DOWN) df.action = BOX_ACTION_CLOSE;
        else if (button == SOMFY_RTS_CMD_MY) df.action = BOX_ACTION_STOP;
    }
    UNLOCK();
    box_note_frame(&df);   /* hors du LOCK, comme shutters_on_rx */
    if (moved.id[0]) box_note_remote(moved.id, moved.action);   /* le volet que la telecommande 433 bouge */
    if (do_pub) {   /* hors du LOCK, comme shutters_on_rx */
        mqtt_pub_raw("openprofalux/frames/last", pub_lf, 0, 1);
        char lt[48]; snprintf(lt, sizeof(lt), "openprofalux/frames/log/%d", pub_slot);
        mqtt_pub_raw(lt, pub_lf, 1, 1);
    }
}

/* Dispatch d'une trame recue par la tache radio -> sync position + frame-log. */
static void on_air(const char *bits, uint32_t serial, uint8_t button, uint32_t hop, int8_t rssi) {
    shutters_on_rx(bits, serial, button, rssi, hop);
    shutters_air_observer_t observer = s_air_observer;   /* lu une fois : il peut se retirer entre-temps */
    if (observer) observer(serial, button);
}

/* Verifie GitHub au demarrage puis toutes les 6 h (si la verification automatique est
 * active), ou a la demande (shutters_update_check_now), et republie l'etat de l'entite
 * update HA. Tache dediee : ota_check_github() est bloquant (~s), a ne pas mettre dans
 * tick_task.
 *
 * ⚠️ Delai en ticks, pas pdMS_TO_TICKS : dans l'IDF, pdMS_TO_TICKS calcule en 32 bits
 * (projdefs.h), et 6 h = 21 600 000 ms x 1000 Hz depasse 2^32. Le delai retombait a
 * ~125 s : une connexion TLS vers GitHub toutes les ~2 min au lieu de 4 par jour. */
static volatile bool s_upd_auto = true;
static TaskHandle_t  s_upd_task = NULL;        /* non NULL = une verification tourne */
static portMUX_TYPE  s_upd_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_upd_timer = NULL;
#define UPD_STACK       5120                    /* client HTTPS + lecture par morceaux (ota.c) : 4480 o mesures sur l'ATOM le 2026-11-14 */
#define UPD_FIRST_US    (30LL * 1000000)        /* laisse WiFi + MQTT monter */
#define UPD_PERIOD_US   (6LL * 3600 * 1000000)  /* 6 h (64 bits : pas le piege de pdMS_TO_TICKS) */
void shutters_set_update_auto(bool on) { s_upd_auto = on; ESP_LOGI(TAG, "verification MAJ auto %s", on ? "ON" : "OFF"); }
bool shutters_get_update_auto(void)    { return s_upd_auto; }

/* Tache NEE A LA DEMANDE : elle verifie, publie, puis se supprime et rend sa pile. Permanente,
 * elle tenait 6 Ko pour un travail de quelques secondes toutes les 6 h ; mesure le 2026-11-13
 * sur l'ATOM, la memoire manquait justement au Wi-Fi et a TLS (voir mqtt_bridge.c, file d'envoi). */
/* Pas de verification GitHub dans la minute qui suit une connexion du cloud : sa session TLS (~14 Ko)
 * s'ajoutait a la pointe de la connexion (republication, retenus du broker), et la memoire tombait a
 * quelques octets (mesures du 2026-11-16 sur l'ATOM). Le tour TLS n'espacait que les poignees de main. */
#define UPD_CLOUD_QUIET_MS 60000
#define UPD_QUIET_STEP_MS  5000
#define UPD_QUIET_MAX_MS   300000   /* un cloud qui se reconnecte sans cesse ne repousse pas la verification sans fin */
static volatile bool s_upd_waiting = false;   /* la verification attend la fin de la pointe du cloud */
static void update_check_task(void *arg) {
    (void)arg;
    uint32_t age, waited = 0;
    while (waited < UPD_QUIET_MAX_MS && (age = mqtt_cloud_connected_age_ms()) < UPD_CLOUD_QUIET_MS) {
        s_upd_waiting = true;
        uint32_t wait = UPD_CLOUD_QUIET_MS - age;
        if (wait > UPD_QUIET_STEP_MS) wait = UPD_QUIET_STEP_MS;
        vTaskDelay(pdMS_TO_TICKS(wait));
        waited += wait;
    }
    s_upd_waiting = false;
    ota_check_github();
    if (s_upd_install_pending) {   /* un « Installer » attendait cette verification */
        s_upd_install_pending = false;
        const esp_app_desc_t *d = esp_app_get_description();
        if (ha_install_decide(d ? d->version : NULL, ota_latest_version(), ota_latest_url(), ota_busy()) == HA_INSTALL_NOW)
            update_install();
        else ESP_LOGW(TAG, "HA -> installer : rien a installer apres verification (%s)",
                      ota_latest_url()[0] ? "a jour ou occupe" : "GitHub injoignable");
    }
    if (s_mqtt_ready) { LOCK(); publish_update_state(); UNLOCK(); pub_flush(); }   /* pub_defer : sous LOCK */
    /* Pile reellement consommee : UPD_STACK se regle sur ce releve (une ligne toutes les 6 h). */
    ESP_LOGI(TAG, "verification MAJ : pile %u/%u o utilises", (unsigned)(UPD_STACK - uxTaskGetStackHighWaterMark(NULL)),
             (unsigned)UPD_STACK);
    taskENTER_CRITICAL(&s_upd_mux);
    s_upd_task = NULL;
    taskEXIT_CRITICAL(&s_upd_mux);
    vTaskDelete(NULL);
}

/* Lance une verification si aucune ne tourne. false = deja en cours ou pas de memoire (la
 * suivante, 6 h plus tard ou a la demande, reessaiera). */
static bool update_check_spawn(void) {
    /* Une version que ce boitier ne peut pas installer ne s'annonce pas : l'entite de HA et le portail offriraient un
     * bouton « Installer » qui echoue. Avec un launcher qui sait mettre a jour, il aboutit (ota_ask_launcher). */
    if (ota_by_launcher() && !launcher_update_offered()) return false;
    taskENTER_CRITICAL(&s_upd_mux);
    bool busy = s_upd_task != NULL;
    if (!busy) s_upd_task = (TaskHandle_t)1;   /* reserve la place avant de creer, hors section */
    taskEXIT_CRITICAL(&s_upd_mux);
    if (busy) return false;
    TaskHandle_t t = NULL;
    if (xTaskCreate(update_check_task, "sh_upd", UPD_STACK, NULL, 4, &t) != pdPASS) {
        ESP_LOGW(TAG, "verification MAJ : tache non creee (memoire), reessai a la prochaine echeance");
        taskENTER_CRITICAL(&s_upd_mux);
        s_upd_task = NULL;
        taskEXIT_CRITICAL(&s_upd_mux);
        return false;
    }
    taskENTER_CRITICAL(&s_upd_mux);
    if (s_upd_task == (TaskHandle_t)1) s_upd_task = t;   /* deja finie : elle a remis NULL */
    taskEXIT_CRITICAL(&s_upd_mux);
    return true;
}

void shutters_update_check_now(void) { update_check_spawn(); }
bool shutters_update_checking(void) { return s_upd_task != NULL; }
bool shutters_update_waiting(void)  { return s_upd_waiting; }

/* Echeances : la premiere 30 s apres le demarrage, puis toutes les 6 h. */
static void update_timer_cb(void *arg) {
    (void)arg;
    static bool first = true;
    if (first) { first = false; esp_timer_start_periodic(s_upd_timer, UPD_PERIOD_US); }
    if (s_upd_auto) update_check_spawn();
}

/* Migration : les anciens firmwares rangeaient l'identite d'emission 0x067 dans `serials`
 * (l'ensemble des VRAIES telecommandes). Ca bloquait l'ajout de la vraie telecommande sur un
 * volet enrole (garde-fou anti-melange), et affichait le 0x067 comme "la" telecommande du volet.
 * On l'en retire : `serials` ne porte plus que du reel, l'identite virtuelle vit dans virt_serial.
 * Renvoie true si au moins un volet a change (il faut alors re-sauver). */
static bool migrate_strip_virt_serial(void) {
    bool changed = false;
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *v = &s_volets[i];
        if (!v->virt) continue;
        char shex[SH_SERIAL_LEN]; snprintf(shex, sizeof(shex), "0x%07X", (unsigned)v->virt_serial);
        for (int j = 0; j < v->n_serials; j++) {
            if (strcmp(v->serials[j], shex)) continue;
            for (int k = j; k + 1 < v->n_serials; k++) strlcpy(v->serials[k], v->serials[k + 1], SH_SERIAL_LEN);
            v->n_serials--; j--; changed = true;
        }
    }
    return changed;
}

/* Les sets de hops au-dela du plafond gardent leurs hops les plus recents. Caller detient le LOCK. */
static void hops_shrink_to_cap(void) {
    for (int i = 0; i < s_nremotes; i++) {
        remote_t *rm = &s_remotes[i];
        if (rm->caphops <= s_hops_cap) continue;
        if (rm->nhops > s_hops_cap) {
            memmove(rm->hops, rm->hops + (rm->nhops - s_hops_cap), (size_t)s_hops_cap * sizeof(dframe_t));
            rm->nhops = s_hops_cap;
        }
        dframe_t *np = realloc(rm->hops, (size_t)s_hops_cap * sizeof(dframe_t));
        if (np) { rm->hops = np; rm->caphops = s_hops_cap; }
    }
}

void shutters_size_from_ram(void) {
    if (s_ring_sized) return;
    /* Ce qu'on peut donner : la memoire libre a l'instant (tout tourne : reseau, MQTT, serveur web,
     * reserve TLS), plus ce que ring et sets tiennent deja et qu'on redistribue, moins le plancher
     * du reste du firmware. Moitie au ring, moitie aux sets de hops. */
    size_t hops_now = 0;
    LOCK();
    for (int i = 0; i < s_nremotes; i++) hops_now += (size_t)s_remotes[i].caphops * sizeof(dframe_t);
    UNLOCK();
    size_t pool = esp_get_free_heap_size() + hops_now + (size_t)s_rf_n * sizeof(rfrec_t);
    size_t spare = pool > WORK_FLOOR_BYTES ? pool - WORK_FLOOR_BYTES : 0;
    size_t ring_bytes = spare / 2;
    /* le ring est un seul bloc : il doit tenir dans le plus grand bloc libre */
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    if (ring_bytes > largest) ring_bytes = largest;
    int n = (int)(ring_bytes / sizeof(rfrec_t));
    if (n > RF_RING_MAX) n = RF_RING_MAX;
    if (n < RF_RING_BOOT) n = RF_RING_BOOT;
    /* n vaut au moins RF_RING_BOOT, meme quand spare n'y suffit pas : sans cette borne, la
     * soustraction (non signee) bouclait et donnait aux sets de hops le MAXIMUM precisement quand
     * la memoire manque (revue de la PR #127). */
    size_t ring_used = (size_t)n * sizeof(rfrec_t);
    size_t hops_budget = spare > ring_used ? spare - ring_used : 0;
    size_t per_remote = hops_budget / ((size_t)(s_nremotes + HOPS_SPARE_REMOTES) * sizeof(dframe_t));
    uint16_t cap = per_remote > SH_HOPS_MAX ? SH_HOPS_MAX : per_remote < SH_HOPS_MIN ? SH_HOPS_MIN : (uint16_t)per_remote;

    rfrec_t *big = (n > s_rf_n) ? calloc((size_t)n, sizeof(rfrec_t)) : NULL;
    LOCK();
    s_hops_cap = cap;
    hops_shrink_to_cap();
    rfrec_t *old = NULL; int oldn = 0, oldhead = 0;
    if (big) {
        old = s_rf; oldn = s_rf_n; oldhead = s_rfhead;
        s_rf = big; s_rf_n = n; s_rfhead = 0;
    } else {
        n = s_rf_n;   /* agrandissement impossible : on garde le ring de demarrage */
    }
    s_ring_sized = true;
    load_ring();   /* trames de la flash dans le ring a sa taille (sous LOCK : la radio y ecrit aussi) */
    /* puis celles recues depuis le demarrage, des plus anciennes aux plus recentes, sans doublon */
    for (int k = 0; old && k < oldn; k++) {
        rfrec_t *r = &old[(oldhead + k) % oldn];
        if (!r->serial[0] || ring_contains_proto(r->serial, r->hop, r->proto)) continue;
        s_rf[s_rfhead] = *r;
        s_rfhead = (s_rfhead + 1) % s_rf_n;
        s_ring_dirty = true;
    }
    UNLOCK();
    free(old);
    ESP_LOGI(TAG, "RAM : ring de %d trames (%u o), %u hops max par telecommande ; libre %u o (plancher %u)",
             n, (unsigned)((size_t)n * sizeof(rfrec_t)), (unsigned)cap,
             (unsigned)esp_get_free_heap_size(), (unsigned)WORK_FLOOR_BYTES);
}

void shutters_mem_sizes(int *ring, int *hops_cap) {
    if (ring) *ring = s_rf_n;
    if (hops_cap) *hops_cap = s_hops_cap;
}

void shutters_init(void) {
    s_lock = xSemaphoreCreateMutex();
    /* L'ORDRE compte sur une NVS de 16 Ko saturee : le dataset de trames doit
     * quitter la NVS (load_frames) AVANT que la migration de la config ait besoin
     * de cette place pour ecrire ses cles par volet. */
    spiffs_mount();  /* EN PREMIER : dataset de trames et ring RF y vivent */
    cfg_layout_t lay = load_cfg();
    bool frames_stored = load_frames();   /* restaure le dataset borne ; reprend l'ancienne copie NVS si besoin */
    /* Ancien rangement -> nouveau : l'ordre et la regle d'effacement sont dans
     * cfg_store_finish_boot(), ou le banc de test les exerce tels quels. */
    esp_err_t mig = cfg_store_finish_boot(lay, frames_stored, save_cfg);
    if (mig != ESP_OK) ESP_LOGE(TAG, "migration config : ecriture KO (%s), ancien format conserve", esp_err_to_name(mig));
    else if (lay == CFG_LAYOUT_LEGACY) ESP_LOGI(TAG, "migration config : %d volets, une cle NVS par volet", s_nvolets);
    if (migrate_strip_virt_serial()) { save_cfg(); ESP_LOGI(TAG, "migration : identite 0x067 retiree de la liste des vraies telecommandes"); }
    /* Ring de demarrage : les trames recues avant le calcul. Le ring de la flash est recharge
     * par shutters_size_from_ram, a la taille deduite de la RAM. */
    s_rf = calloc(RF_RING_BOOT, sizeof(rfrec_t));
    s_rf_n = s_rf ? RF_RING_BOOT : 0;
    ignore_load();
    purge_ghost_remotes_once();   /* une fois : fantomes d'avant la confirmation des trames (#39) */
    xTaskCreate(tick_task, "sh_tick", 4096, NULL, 5, NULL);
    ota_set_progress_cb(on_ota_progress);   /* progression de l'installation vers HA (ha_update.h) */
    sched_set_change_cb(on_sched_change);   /* horaires changes -> etat et interrupteurs HA, portail */
    {   /* check GitHub -> entite update HA : minuterie, la tache nait a chaque echeance */
        const esp_timer_create_args_t ta = { .callback = update_timer_cb, .name = "sh_upd" };
        if (esp_timer_create(&ta, &s_upd_timer) == ESP_OK) esp_timer_start_once(s_upd_timer, UPD_FIRST_US);
        else ESP_LOGE(TAG, "verification MAJ : minuterie non creee");
    }
    radio_init();
    radio_set_io_cb(shutters_on_rx_io);   /* telecommande d'origine d'un volet io */
    radio_set_proto_cb(shutters_on_rx_proto);   /* Somfy RTS, CAME : journal RF */
    radio_set_known_serial(known_remote_serial);   /* trame isolee d'une telecommande connue (murales Eveno) */
    radio_start(on_air);   /* tache radio prete (arbitre TX) */
    update_listening();    /* ecoute si des volets sont deja appris (suivi position) ou si capture ON */
    ESP_LOGI(TAG, "init : %d volets, %d telecommandes, ecoute permanente=%s", s_nvolets, s_nremotes, s_log_frames ? "ON" : "OFF");
}
