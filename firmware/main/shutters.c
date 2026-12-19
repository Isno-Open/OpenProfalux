/*
 * shutters.c : modele cover OpenProfalux (clone/replay + position time-based).
 * Config persistee en NVS, un document JSON par volet (voir cfg_store.h). Le
 * dataset de trames et le ring RF vivent en SPIFFS (partition "storage").
 */
#include "shutters.h"
#include "tx_te.h"
#include "cfg_store.h"
#include "cfg_model.h"
#include "remote_battery.h"
#include "pfx_enrol.h"
#include "catalog.h"
#include "step_cycle.h"      /* bouton pas a pas : le cycle du portail */
#include "pfx_keys.h"   /* pfx_key_for_serial : predicat "serial = identite 0x067 valide ?" */
#include "virt_counter.h"   /* compteur des telecommandes virtuelles a la restauration */
#include "sched_task.h"
#include "mdns_name.h"       /* DEVICE_NAME_DEFAULT, DEVICE_LABEL_DEFAULT */
#include "sched_text.h"     /* horaires vers HA et le portail : libelles, topics, commandes */
#include "json_out.h"       /* JSON_OUT_BAD : textes des horaires ecrits au fil de l'eau */
#include "cloud_topic.h"    /* OPF_ROOT, la racine des topics du boitier */
#include "cover_attrs.h"    /* description d'un appareil pour le portail cloud (attrs) */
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
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "cJSON.h"
#include "cc1101.h"
#include "radio.h"
#include "somfy_tx.h"
#include "hardware_config.h"
#include "mqtt_bridge.h"
#include "ota.h"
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
typedef struct { uint32_t t; char serial[SH_SERIAL_LEN]; uint8_t button; uint32_t hop; int8_t rssi; } rfrec_t;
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
/* Point de montage de la partition SPIFFS "storage" : dataset de trames, ring RF, copie de config, captures. */
#define SPIFFS_BASE "/spiffs"
static const cfg_model_t s_model = { &s_log_frames, s_remotes, &s_nremotes, s_volets, &s_nvolets, SPIFFS_BASE };   /* captures de rejeu : SPIFFS */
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

/* ── Profil d'un appareil (catalogue) ── */
static const catalog_profile_t *profile_of(const volet_t *v) { return catalog_profile(v->profile); }
/* Encodeur et profil d'un appareil : cfg_model.c (cfg_device_encoder, cfg_device_assign_profile), ou le
 * banc cfg_store les eprouve. Sous LOCK. */
/* Les ids des boutons pulse d'un appareil a un instant : pour retirer de Home Assistant ceux qu'un changement de
 * pave fait disparaitre (leur annonce est retenue : sans effacement, l'entite resterait, ses appuis refuses). */
struct pulse_ids { char id[CATALOG_BUTTONS_MAX][CATALOG_BUTTON_ID_MAX]; int n; };
static void buttons_snapshot(const volet_t *v, struct pulse_ids *out);
static void clear_dropped_buttons(const volet_t *v, const struct pulse_ids *before);
/* Changer de profil change le pave : les boutons pulse qu'il n'a plus quittent Home Assistant (l'annonce qui suit
 * ne parle que de ceux qui restent). */
static const catalog_profile_t *assign_profile(volet_t *v, const char *wanted) {
    struct pulse_ids before;
    buttons_snapshot(v, &before);
    const catalog_profile_t *p = cfg_device_assign_profile(v, wanted);
    clear_dropped_buttons(v, &before);
    return p;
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
/* Le dernier enregistrement a echoue : la config en memoire n'est pas celle de la NVS, et sera perdue au
 * redemarrage. Annonce dans /api/status ("unsaved"), pour que l'interface le dise quel que soit le
 * chemin (ajout, capture, reglage, mouvement). Une Super a perdu ainsi deux appareils sans un mot. */
static bool s_cfg_unsaved;
static esp_err_t save_cfg(void) {
    char key[8] = "";
    esp_err_t e = cfg_model_save(&s_model, key);
    s_cfg_unsaved = e != ESP_OK;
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
#define FRAMES_FILE SPIFFS_BASE "/frames.bin"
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
typedef struct { uint32_t serial, hop, t; uint8_t button; int8_t rssi; uint16_t _pad; } ringrec_t;
#define RING_FILE SPIFFS_BASE "/rfring.bin"
/* Conversion par blocs de RING_CHUNK, meme format de fichier qu'avant (int head, puis
 * s_rf_n enregistrements) : un tampon du ring entier immobilisait 16 Ko de RAM pour
 * une sauvegarde par minute au plus. Partage sans risque : load_ring tourne au
 * demarrage, avant la tache tick_task, seule a appeler save_ring. */
#define RING_CHUNK 64
static ringrec_t s_ringchunk[RING_CHUNK];
static void spiffs_mount(void) {   /* la NVS (16 Ko) ne tient pas le ring 300 -> SPIFFS (partition storage, 960 Ko) */
    esp_vfs_spiffs_conf_t c = { .base_path = SPIFFS_BASE, .partition_label = "storage", .max_files = 4, .format_if_mount_failed = true };
    esp_err_t e = esp_vfs_spiffs_register(&c);
    ESP_LOGI(TAG, "spiffs mount: %s", esp_err_to_name(e));
}
/* Le (serial, hop) est-il deja dans le ring ? (dedup : une pression = ~10 repetitions du meme hop).
 * Le hop encode le bouton -> (serial, hop) identique => meme bouton. Caller detient le LOCK (ou boot). */
static bool ring_contains(const char *shex, uint32_t hop) {
    for (int k = 0; k < s_rf_n; k++)
        if (s_rf[k].serial[0] && s_rf[k].hop == hop && !strcmp(s_rf[k].serial, shex)) return true;
    return false;
}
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
            o->hop = r->hop; o->t = r->t; o->button = r->button; o->rssi = r->rssi; o->_pad = 0;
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
            if (ring_contains(shex, c->hop)) continue;   /* dedup (serial, hop) */
            rfrec_t *rr = &s_rf[loaded];
            strlcpy(rr->serial, shex, SH_SERIAL_LEN);
            rr->hop = c->hop; rr->t = c->t; rr->button = c->button; rr->rssi = c->rssi;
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
        /* fiches d'avant les profils seulement : avec un profil, « heriter » veut dire heriter DU PROFIL, et
         * l'ancien global l'ecraserait a chaque demarrage (revue de la PR #156) */
        if (!(v->virt && (volet_proto_t)v->proto == VOLET_PROTO_PROFALUX) || v->profile[0]) continue;
        if (v->tx_rpt == TXOVR_INHERIT) { v->tx_rpt = rp ? TXOVR_ON : TXOVR_OFF; changed = true; }
        if (v->tx_rmt == TXOVR_INHERIT) { v->tx_rmt = rm ? TXOVR_ON : TXOVR_OFF; changed = true; }
    }
    if (changed) { ESP_LOGW(TAG, "migration #111 : bit de repetition/RMT (ancien global %d/%d) grave par appareil", rp, rm); save_cfg(); }
}
/* Migration vers les profils (#134, etape 3) : une fiche ecrite avant (v0.2.16) recoit le profil de sa
 * marque et de son mecanisme, et son type si elle n'en avait pas. Puis ses reglages d'emission sont
 * rebases (cfg_device_rebase_tx) : ce qu'elle heritait de la radio est fige, ce qui egale le profil
 * revient a 0. Aucune emission ne change. Une fiche qu'on ne sait pas classer reste telle quelle. */
/* Ce qu'emet aujourd'hui un appareil KeeLoq pour un reglage laisse a 0 : celui de la radio. */
static cfg_tx_t keeloq_radio_tx(void) {
    return (cfg_tx_t){ .freq_khz = cc1101_get_freq_khz(), .te_us = (uint16_t)cc1101_get_tx_te(),
                       .rpt = cc1101_get_tx_repeat_bit() ? 1 : 0, .rmt = cc1101_get_tx_rmt() ? 1 : 0 };
}
static void migrate_profiles(void) {
    /* Ce qu'un appareil emet aujourd'hui pour un reglage laisse a 0 : la radio (KeeLoq), la norme
     * (Somfy : SOMFY_RTS_FREQ_KHZ, trame de 56 bits). */
    const cfg_tx_t keeloq = keeloq_radio_tx();
    const cfg_tx_t somfy = { .freq_khz = SOMFY_RTS_FREQ_KHZ, .rpt = -1, .rmt = -1, .frame_bits = SOMFY_RTS_FRAME_BITS };
    if (cfg_model_migrate_profiles(&s_model, &keeloq, &somfy)) save_cfg();
}

static void resume_steps_at_boot(void);   /* (defini plus bas) : un portail redemarre en pleine course */
static void warn_out_of_band(void);   /* defini plus bas, avec tx_params_of */
static cfg_layout_t load_cfg(void) {
    cfg_layout_t lay = cfg_model_load(&s_model);
    for (int i = 0; i < s_nvolets; i++)   /* DIAGNOSTIC : verifie que la calibration est bien relue */
        ESP_LOGI(TAG, "cfg volet '%s' : up=%u ms down=%u ms pos=%d",
                 s_volets[i].id, (unsigned)s_volets[i].travel_up_ms, (unsigned)s_volets[i].travel_down_ms, (int)(s_volets[i].position + 0.5f));
    migrate_tx_overrides();
    migrate_profiles();   /* apres #111 : les options figees par appareil y sont deja */
    resume_steps_at_boot();
    warn_out_of_band();
    return lay;
}

/* ── RF ── */
/* Trames par "appui" : catalogue, protocole de l'encodeur (press.frames). Pour KeeLoq, le bit-bang peut
 * etre preempte par le WiFi (trame corrompue) : plus de repetitions = plus de chances d'une passe propre.
 * Le catalogue ne donnant rien, on n'emet pas : 0 trame. */
static int press_frames(catalog_encoder_t enc) {
    const catalog_protocol_t *p = catalog_protocol(enc);
    if (!p || !p->press_frames) ESP_LOGE(TAG, "catalogue sans press.frames pour l'encodeur %d : rien emis", (int)enc);
    return p ? p->press_frames : 0;
}
/* Params d'emission RESOLUS depuis la fiche (defini plus bas) : porteuse/TE/rpt/rmt par appareil. */
static tx_params_t tx_params_of(const volet_t *v);

/* Emet une RAFALE = 1 appui de telecommande, en UNE session TX (trames dos-a-dos, une seule
 * calibration) via l'arbitre radio. Le moteur part ensuite tout seul jusqu'au STOP/butee.
 * `v` (optionnel) porte la fiche : si present, emission PAR APPAREIL (porteuse/TE/rpt/rmt de la
 * fiche, appliques puis restaures par radio_tx_device) -> une marque clonee garde SA frequence sur
 * une radio partagee (bug terrain Eveno/Profalux). `v==NULL` = rejeu de trame RF brute sans volet. */
static bool emit_press(const volet_t *v, const char *bits) {
    if (!bits || !bits[0]) return false;
    int frames = press_frames(CAT_ENC_KEELOQ);
    if (!frames) return false;
    /* Log de CE QU'ON EMET (serial/bouton/hop decodes de la trame), symetrique du log RX.
     * Permet de verifier qu'on rejoue bien la trame captee (et de voir le hop emis). */
    int n = (int)strlen(bits);
    if (n >= 64) {
        uint32_t hop = 0, ser = 0; uint8_t btn = 0;
        for (int i = 0; i < 32; i++) if (bits[i]      == '1') hop |= (1u << i);
        for (int i = 0; i < 28; i++) if (bits[32 + i] == '1') ser |= (1u << i);
        for (int i = 0; i < 4;  i++) if (bits[60 + i] == '1') btn |= (1u << i);
        ESP_LOGW(TAG, "TX serial=0x%07X bouton=0x%X hop=0x%08X (%d bits, rafale x%d)",
                 (unsigned)ser, btn, (unsigned)hop, n, frames);
    }
    if (v) {
        tx_params_t p = tx_params_of(v);
        if (radio_tx_device(bits, frames, &p) != 0) {   /* par appareil : porteuse/TE/rpt/rmt de la fiche */
            ESP_LOGE(TAG, "TX '%s' REFUSEE : rien emis (garde de bande)", v->id);
            return false;
        }
    } else {
        radio_tx(bits, frames);              /* trame brute sans volet (rejeu RF debug) */
    }
    return true;
}

/* ── Rejeu BRUT par commande (code fixe OOK, agnostique : CAME, 433 cheap...) ──
 * Le cadre capte de chaque commande est range dans v->rejeu (JSON {f, up, stop, down} ;
 * chaque valeur = impulsions signees +us haut / -us bas). On le rejoue a l'identique, suivi
 * d'un silence inter-trame, repete. Ne touche ni au clone bit-string ni au virtuel. */
#define REJEU_MAX_PULSES 512
/* Trames par appui et silence inter-trame : catalogue, protocole de l'encodeur de rejeu (press.frames,
 * press.gap_us ; 12 ms couvrent le CAME, ~11,5 ms). */

/* Rejoue la trame rangee sous la cle `cmd` (la cle de capture d'un bouton, catalog_button_t.capture) d'un appareil
 * copie. true si emis. L'encodeur est celui de son profil
 * (cfg_device_encoder) : le rejeu brut reemet la capture telle quelle ; le code fixe la decode et reemet une trame
 * PROPRE, construite par la forme que son protocole declare (fixed_code.h). */
static bool rejeu_emit(volet_t *v, const char *cmd) {
    if (!v->rejeu) return false;
    cJSON *j = cJSON_Parse(v->rejeu);
    if (!j) return false;
    /* Frequence d'emission : la fiche (editable dans Modifier, par appareil) prime sur la frequence
     * captee. Permet de faire cohabiter CAME, Profalux et Eveno sur des frequences differentes. */
    uint32_t freq = v->freq_khz ? v->freq_khz : (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItem(j, REPLAY_KEY_FREQ));
    /* `cmd` est la cle du bouton qui porte la commande (cfg_device_button) : un portail a bouton unique
     * rejoue sa trame unique pour Ouvrir, Stop et Fermer parce que son pave le declare (cycle du bouton
     * pas a pas), plus par un repli sur la premiere trame venue. Bouton sans capture : rien emis. */
    const char *csv = cJSON_GetStringValue(cJSON_GetObjectItem(j, cmd));
    bool ok = false;
    /* La modulation est celle de la capture : la forme rangee n'a de sens que dans celle ou elle a ete demodulee. */
    modem_t modem;
    const catalog_encoder_t enc = cfg_device_encoder(v);
    const catalog_protocol_t *proto = catalog_protocol(enc);
    if (!proto || !proto->press_frames || !proto->press_gap_us)
        ESP_LOGE(TAG, "catalogue sans press.frames ni press.gap_us pour l'encodeur de '%s' : rien emis", v->id);
    else if (!cfg_replay_modem(j, &modem))
        ESP_LOGE(TAG, "REJEU '%s' : modulation de la capture illisible par ce firmware, rien emis", v->id);
    else if (csv && *csv && freq) {
        static uint8_t  lvl[REJEU_MAX_PULSES + 1];
        static uint32_t us[REJEU_MAX_PULSES + 1];
        int n = 0;
        for (const char *p = csv; *p && n < REJEU_MAX_PULSES; ) {
            char *end; long d = strtol(p, &end, 10);
            if (end == p) break;
            lvl[n] = d >= 0 ? 1 : 0; us[n] = (uint32_t)(d >= 0 ? d : -d); n++;
            p = end; if (*p == ',') p++;
        }
        uint32_t code = 0;
        const bool fixed = enc == CAT_ENC_FIXED_CODE;
        if (fixed && (fixed_code_decode(&proto->frame, lvl, us, n, &code) != 0
                      || (n = fixed_code_build(&proto->frame, code, lvl, us, REJEU_MAX_PULSES)) == 0)) {
            ESP_LOGE(TAG, "CODE FIXE '%s' cmd=%s : la capture ne se decode pas avec la trame du protocole, rien emis", v->id, cmd);
            n = 0;
        }
        if (n >= 2) {
            lvl[n] = 0; us[n] = proto->press_gap_us; n++;   /* silence inter-trame */
            int r = 0;
            for (int k = 0; k < proto->press_frames && r == 0; k++)
                r = radio_tx_pulses(freq, modem, lvl, us, n);
            if (fixed) ESP_LOGW(TAG, "CODE FIXE '%s' cmd=%s : code 0x%lX (%u bits) a %u kHz, rc=%d",
                                v->id, cmd, (unsigned long)code, (unsigned)proto->frame.bits, (unsigned)freq, r);
            else ESP_LOGW(TAG, "REJEU brut '%s' cmd=%s : %d impulsions a %u kHz en %s, rc=%d",
                          v->id, cmd, n - 1, (unsigned)freq, modulation_name(modem.mod), r);
            ok = (r == 0);
        }
    }
    cJSON_Delete(j);
    return ok;
}

/* Ce que la sauvegarde porte hors du modele : la table d'enrolement (cle "pfx_enrol", shutters_export_json). */
#define BACKUP_KEY_PFX_ENROL "pfx_enrol"
/* Les profils de l'utilisateur : leur fichier (SPIFFS), son plafond, et leur cle dans la sauvegarde. */
#define USER_PROFILES_FILE SPIFFS_BASE "/profiles-user.json"
#define USER_PROFILES_MAX  8192   /* plafond du fichier, et de la place qu'il prend dans la sauvegarde */
#define BACKUP_KEY_USER_PROFILES "user_profiles"
/* Les horaires (sched_task.c) : cle a part, presente seulement s'il y en a. */
#define BACKUP_KEY_SCHED "horaires"
/* La liste des profils de l'utilisateur, telle qu'enregistree ; « [] » sans fichier. */
static char *user_profiles_read(void) {
    char *js = cfg_read_file(USER_PROFILES_FILE, USER_PROFILES_MAX, NULL);
    return js ? js : strdup("[]");
}
static size_t backup_reserved(void) {
    cJSON *t = pfx_enrol_export();
    char *e = t ? cJSON_PrintUnformatted(t) : NULL;
    cJSON_Delete(t);
    size_t n = e ? strlen(e) + strlen(",\"" BACKUP_KEY_PFX_ENROL "\":") : 0;
    free(e);
    /* + les profils de l'utilisateur, au plus USER_PROFILES_MAX (shutters_export_json) */
    char *u = user_profiles_read();
    const size_t up = u ? strlen(u) : 0;
    free(u);
    /* + les horaires, s'il y en a (export_locked) : sans eux dans le compte, une capture pouvait pousser la
     * sauvegarde au-dela de ce que la restauration accepte. */
    cJSON *h = NULL;
    char *hs = sched_export(&h) == 0 && h ? cJSON_PrintUnformatted(h) : NULL;
    cJSON_Delete(h);
    const size_t hn = hs ? strlen(hs) + strlen(",\"" BACKUP_KEY_SCHED "\":") : 0;
    free(hs);
    return n + hn + (up ? up + strlen(",\"" BACKUP_KEY_USER_PROFILES "\":") : 0);
}
/* Rejoue TELLE QUELLE une trame captee (identifiee par serial+hop dans l'anneau RF).
 * Sert au bouton "rejouer" du debug RF : on renvoie la trame brute, sans passer par un volet. */
int shutters_replay_frame(const char *serial, uint32_t hop) {
    if (!serial || !serial[0]) return -1;
    char bits[SH_BITS_LEN] = {0};
    LOCK();
    for (int k = 0; k < s_rf_n; k++) {
        rfrec_t *r = &s_rf[k];
        if (r->serial[0] && !strcmp(r->serial, serial) && r->hop == hop) {   /* reconstruit les 66 bits a la demande */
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
/* La fiche, sinon son profil (cfg_device_tx) ; ce que ni l'une ni l'autre ne dit garde le defaut de la radio. */
static tx_params_t tx_params_of(const volet_t *v) {
    cfg_tx_t t = cfg_device_tx(v, profile_of(v));
    tx_params_t p = { .freq_khz = t.freq_khz, .te_us = t.te_us, .rpt = t.rpt, .rmt = t.rmt };
    return p;
}
/* Garde de bande sur une fiche (#134, etape 7) : sa porteuse, celle de la fiche ou de son profil, n'est couverte par
 * aucune radio de la carte. La fiche GARDE sa valeur (une sauvegarde ou une migration ne la change pas en silence) ;
 * la garde d'emission (cc1101.c) refuse chaque trame, et l'interface montre l'appareil en erreur. */
/* La porteuse sur laquelle l'appareil emet vraiment : un rejeu prend celle de la fiche, sinon celle de SA CAPTURE
 * (rejeu_emit), jamais celle du profil. Capture pas encore relue : inconnue (0). */
static uint32_t emitted_freq_khz(const volet_t *v) {
    if (!cfg_device_is_replay(v)) return tx_params_of(v).freq_khz;
    if (v->freq_khz) return v->freq_khz;
    cJSON *j = v->rejeu ? cJSON_Parse(v->rejeu) : NULL;
    const uint32_t f = j ? (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItem(j, REPLAY_KEY_FREQ)) : 0;
    cJSON_Delete(j);
    return f;
}
static bool out_of_band(const volet_t *v) {
    if (v->central || is_zone(v)) return false;   /* n'emet rien par lui-meme */
    const uint32_t f = emitted_freq_khz(v);
    return f && cc1101_radio_for_khz(f) < 0;
}
/* Au chargement et a la restauration : chaque fiche hors bande est dite, sans etre modifiee. */
static void warn_out_of_band(void) {
    for (int i = 0; i < s_nvolets; i++)
        if (out_of_band(&s_volets[i]))
            ESP_LOGE(TAG, "'%s' : porteuse %u kHz hors des bandes de la carte, gardee ; le boitier n'emettra rien pour cet appareil",
                     s_volets[i].id, (unsigned)emitted_freq_khz(&s_volets[i]));
}

static bool emit_virt_profalux(volet_t *v, catalog_cmd_t cmd) {
    int code = catalog_code(CAT_ENC_KEELOQ, cmd), frames = press_frames(CAT_ENC_KEELOQ);
    if (code == CATALOG_NO_CODE || !frames) { ESP_LOGE(TAG, "catalogue : pas de code KeeLoq pour la commande %d, rien emis", (int)cmd); return false; }
    uint8_t button = (uint8_t)code;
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
    if (radio_tx_device(bits, frames, &p) != 0) {   /* garde de bande : rien n'est parti */
        ESP_LOGE(TAG, "TX VIRT REFUSEE serial=0x%07X btn=0x%X cnt=%u (compteur consomme, rien emis)", (unsigned)v->virt_serial, button, cnt);
        return false;
    }
    ESP_LOGW(TAG, "TX VIRT serial=0x%07X btn=0x%X cnt=%u te=%u",
             (unsigned)v->virt_serial, button, cnt, (unsigned)cc1101_get_tx_te());
    return true;
}

/* Volet VIRTUEL Somfy RTS : GENERE la trame (adresse + code roulant), puis l'emet a
 * 433,42 MHz par le module somfy_tx, sans toucher au chemin Profalux. virt_serial sert
 * d'adresse (24 bits) et virt_counter de code roulant : memes champs que la telecommande
 * virtuelle Profalux, reinterpretes par protocole. Reserve-puis-emet comme Profalux : on
 * persiste le PROCHAIN code AVANT d'emettre (au pire un code saute, jamais un rejeu). */
static bool somfy_emit_cmd(volet_t *v, catalog_cmd_t command) {
    int c = catalog_code(CAT_ENC_SOMFY_RTS, command), frames = press_frames(CAT_ENC_SOMFY_RTS);
    if (c == CATALOG_NO_CODE || !frames) { ESP_LOGE(TAG, "catalogue : pas de code Somfy pour la commande %d, rien emis", (int)command); return false; }
    somfy_rts_cmd_t cmd = (somfy_rts_cmd_t)c;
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
    cfg_tx_t t = cfg_device_tx(v, profile_of(v));   /* porteuse et format : la fiche, sinon le profil */
    const int rc = t.frame_bits == 80 ? somfy_tx_emit80(frame, cmd, frames - 1, t.freq_khz)   /* repetitions apres la 1re */
                                      : somfy_tx_emit(frame, frames - 1, t.freq_khz);
    /* Refusee (porteuse hors des radios de la carte, radio occupee) : rien n'est parti, l'appelant ne simule pas de
     * mouvement. Le code roulant reserve est perdu, comme le veut la regle : un code saute, jamais un rejeu. */
    if (rc != 0) { ESP_LOGE(TAG, "TX SOMFY refusee (%u kHz), rien emis", (unsigned)t.freq_khz); return false; }
    ESP_LOGW(TAG, "TX SOMFY addr=0x%06X cmd=0x%X code=%u",
             (unsigned)(v->virt_serial & SOMFY_RTS_ADDR_MAX), cmd, (unsigned)code);
    return true;
}

/* Emission d'un volet virtuel, aiguillee par son protocole. Profalux/KeeLoq et Somfy RTS
 * (issue #73) sont cables ; chaque protocole porte sa propre radio, sans toucher aux
 * autres. `cmd` est traduite en code par le catalogue, protocole par protocole. Renvoie true si une trame a
 * ete emise : un protocole non cable (ou une trame Profalux non construite) renvoie false, pour
 * que l'appelant ne simule pas un mouvement qui n'a rien envoye au moteur. */
static bool emit_virt(volet_t *v, catalog_cmd_t cmd) {
    switch ((volet_proto_t)v->proto) {
    case VOLET_PROTO_PROFALUX:
        return emit_virt_profalux(v, cmd);
    case VOLET_PROTO_SOMFY_RTS:
        return somfy_emit_cmd(v, cmd);
    default:
        ESP_LOGW(TAG, "volet '%s' : protocole %u pas encore cable, rien emis",
                 v->id, (unsigned)v->proto);
        return false;
    }
}

static void zone_follow(volet_t *z, int dir);   /* (defini plus bas) : les suiveurs d'une zone */

/* Demarre un mouvement (dir=+1 up / -1 down) : UNE rafale (appui), puis le moteur part seul.
 * On integre juste la position ensuite ; l'arret se fait par do_stop (rafale STOP) au bon moment. */
/* target : cible du mouvement (% de fermeture, 0 ou 100 pour une pleine course). Elle ne s'ecrit
 * qu'une fois la rafale partie : ecrite avant, une commande qui echoue (code roulant non enregistre)
 * changeait la cible d'un mouvement EN COURS, que la boucle de tick croyait alors atteinte, et le
 * suivi s'arretait pendant que le moteur continuait (revue de la PR #131). */
/* Emet la commande `cmd` par le bouton de son pave qui la porte (cfg_device_button). false si aucun bouton
 * ne la porte, ou si sa trame manque (clone sans cette trame, rejeu sans cette capture) : la commande est
 * refusee, jamais acquittee sans emission (docs/PROFILES.md, section 7). */
static bool emit_cmd(volet_t *v, catalog_cmd_t cmd) {
    const catalog_button_t *b = cfg_device_button(v, cmd);
    if (!b) {
        ESP_LOGW(TAG, "'%s' : aucun bouton du pave de '%s' ne porte la commande %s, refusee", v->id, v->type, catalog_cmd_name(cmd));
        return false;
    }
    if (cfg_device_is_replay(v)) return rejeu_emit(v, catalog_button_capture(b));   /* rejeu brut par bouton (refuse sans capture relue) */
    /* Un encodeur a codes n'a que des boutons de commande (catalog.c, pad_fits_encoder) : celle du bouton */
    if (b->command < 0 || b->command >= CAT_CMD_COUNT) return false;
    if (v->virt)  return emit_virt(v, (catalog_cmd_t)b->command);
    /* vraie telecommande capturee, par appareil ; sans la trame de ce bouton, rien */
    const char *bits = b->command == CAT_CMD_UP ? v->up : b->command == CAT_CMD_STOP ? v->stop : b->command == CAT_CMD_DOWN ? v->down : NULL;
    return emit_press(v, bits);
}
static bool start_move(volet_t *v, int dir, int target) {
    radio_pause_rx(true);   /* le temps de nos rafales, l'ecoute permanente ne doit pas bloquer le TX */
    const bool sent = emit_cmd(v, dir > 0 ? CAT_CMD_UP : CAT_CMD_DOWN);
    if (!sent) {
        /* Rien n'est parti (protocole non cable) : ne pas enclencher le suivi, sinon la boucle de
         * tick ferait avancer et publier une position que le moteur n'a jamais recue. */
        radio_pause_rx(false);
        return false;
    }
    v->target = target;
    v->dir = dir; v->own_move = true;
    v->last_tick_us = esp_timer_get_time();
    zone_follow(v, dir);
    return true;
}
static bool do_stop(volet_t *v) {
    const bool sent = emit_cmd(v, CAT_CMD_STOP);   /* rafale STOP = fige le moteur a la position voulue */
    if (!sent && v->dir) {
        /* STOP non emis (code roulant non enregistre, voir emit_virt_profalux) : le moteur continue
         * jusqu'a sa butee. On l'y suit, comme un mouvement lance par la vraie telecommande, au lieu
         * de figer une position qu'il a deja depassee (revue de la PR #131). */
        v->target = v->dir > 0 ? 0 : 100; v->own_move = false;
        ESP_LOGE(TAG, "volet '%s' : STOP non emis, suivi jusqu'a la butee", v->id);
        /* Pas de zone_follow : les suiveurs d'une zone obeissent a SA trame, qui n'est pas partie.
         * Ils continuent donc eux aussi jusqu'a leur butee, et gardent leur suivi en cours. */
    } else {
        v->dir = 0; v->target = -1; v->own_move = false; s_pos_dirty = true;   /* fin mouvement : suivi telecommande OK + retenir la position */
        zone_follow(v, 0);
    }
    radio_pause_rx(false);  /* fin de notre commande : on reprend l'ecoute (sync + frame-log) */
    return sent;
}
/* Sync depuis une commande EXTERNE (vraie telecommande) : suit sans emettre.
 * Le moteur part vers la butee (target) ; l'arret intermediaire vient du STOP (freeze). */
static void track_move(volet_t *v, int dir) {
    v->dir = dir; v->own_move = false; v->target = (dir > 0) ? 0 : 100;   /* monter -> fermeture 0, descendre -> 100 */
    v->last_tick_us = esp_timer_get_time();
}
static void freeze(volet_t *v) { v->dir = 0; v->target = -1; v->own_move = false; s_pos_dirty = true; }

/* Integre le mouvement suivi jusqu'a `now` : la position avance au rythme du temps de course (repli si non
 * etalonne). true si la butee ou la cible est atteinte. Partagee par la boucle de suivi et par les appuis successifs
 * d'un portail pas a pas, qui changent de sens sans attendre la boucle. */
#define TRAVEL_FALLBACK_MS 18000   /* course supposee d'un appareil non etalonne */
#define TRAVEL_MIN_MS      500     /* en dessous, le temps de course n'est pas un etalonnage */
static bool integrate_move(volet_t *v, int64_t now) {
    if (v->dir == 0) return false;
    uint32_t travel = v->dir > 0 ? v->travel_up_ms : v->travel_down_ms;
    if (travel < TRAVEL_MIN_MS) travel = TRAVEL_FALLBACK_MS;
    float dms = (now - v->last_tick_us) / 1000.0f;
    v->last_tick_us = now;
    /* Convention : position = % de FERMETURE. 0 = ouvert (haut), 100 = ferme (bas).
     * Monter (dir=+1) DIMINUE la position ; descendre (dir=-1) l'augmente -> d'ou le -=. */
    v->position -= v->dir * (dms / travel) * 100.0f;
    if (v->position < 0) v->position = 0;
    if (v->position > 100) v->position = 100;
    /* cible atteinte ou butee (monter -> vers 0 ; descendre -> vers 100) */
    return (v->dir > 0 && (v->position <= 0   || (v->target >= 0 && v->position <= v->target)))
        || (v->dir < 0 && (v->position >= 100 || (v->target >= 0 && v->position >= v->target)));
}

/* ── Bouton PAS A PAS (portail a bouton unique, docs/PROFILES.md section 5.1 ; #134, etape 5) ──
 * La carte du moteur decide ce que fait chaque appui, selon le cycle que declare le TYPE (catalog_cycle_t,
 * step_cycle.h). Le boitier suit ce cycle comme la telecommande : un ordre ouvrir / fermer / stop devient le nombre
 * d'appuis qui y mene, et chaque appui fait avancer le suivi. Le suivi ne voit ni la telecommande d'origine ni une
 * refermeture automatique : l'une ou l'autre le decale jusqu'a la prochaine fin de course qu'il croit atteindre. */
static const catalog_cycle_t *step_cycle_of(const volet_t *v) {
    if (v->central) return NULL;
    const catalog_pad_t *pad = cfg_device_pad(v);
    return (pad && pad->step.len) ? &pad->step : NULL;
}
static step_state_t step_state(const volet_t *v) {
    return (step_state_t){ .dir = v->dir, .at_open = v->dir == 0 && v->position <= 1, .at_closed = v->dir == 0 && v->position >= 99 };
}
/* Position du cycle : celle suivie, ou, pour une fiche qui ne l'a jamais suivie, celle d'un portail au repos. Ferme,
 * sauf s'il est connu ouvert : un appareil neuf est cree a mi-course (50), et un portail neuf est presque toujours
 * ferme ; le croire ouvert ferait annoncer « fermeture » au premier appui, qui l'ouvre. */
static uint8_t step_next_of(volet_t *v, const catalog_cycle_t *c) {
    if (!v->step_known || v->step_next >= c->len) {
        v->step_next = step_next_at_rest(c, v->position > 1);
        v->step_known = true;
    }
    return v->step_next;
}
/* Fin d'une pleine course que nous avons lancee : en butee ; pour un portail pas a pas, la carte saute le stop qui
 * suivait le mouvement. */
static void end_of_travel(volet_t *v) {
    const catalog_cycle_t *c = step_cycle_of(v);
    if (c) { uint8_t n = step_next_of(v, c); step_travel_end(c, &n); v->step_next = n; }
    v->dir = 0; v->target = -1; v->own_move = false; s_pos_dirty = true; radio_pause_rx(false);
}
/* Un appui : emet la trame du bouton pas a pas, avance le cycle et suit ce que fait le portail. false si rien
 * n'est parti. La trame est celle que ce bouton a captee (sa cle de capture : `up` pour le portail d'avant), pas
 * celle du bouton qui porte la commande d'ouvrir : un profil peut avoir un pas a pas ET un bouton Ouvrir a part. */
static bool step_press_once(volet_t *v, const catalog_cycle_t *c) {
    /* Le mouvement en cours avance jusqu'a cet appui (la boucle de suivi a pu ne pas encore passer). S'il a atteint
     * sa butee, la carte a deja saute le stop. */
    if (integrate_move(v, esp_timer_get_time())) end_of_travel(v);
    radio_pause_rx(true);   /* comme start_move : l'ecoute ne doit pas bloquer le TX */
    const catalog_button_t *sb = catalog_pad_step_button(v->central ? NULL : cfg_device_pad(v));
    if (!sb || !cfg_device_is_replay(v) || !rejeu_emit(v, catalog_button_capture(sb))) {
        ESP_LOGW(TAG, "'%s' : pas de bouton pas a pas capture, appui refuse", v->id);
        radio_pause_rx(false); return false;
    }
    uint8_t n = step_next_of(v, c);
    const int a = step_press(c, &n);
    v->step_next = n; s_pos_dirty = true;   /* retenir la position du cycle au redemarrage */
    if (a == CAT_CMD_UP || a == CAT_CMD_DOWN) {
        v->dir = a == CAT_CMD_UP ? +1 : -1; v->target = a == CAT_CMD_UP ? 0 : 100;
        v->own_move = true; v->last_tick_us = esp_timer_get_time();
    } else {
        v->dir = 0; v->target = -1; v->own_move = false; radio_pause_rx(false);
    }
    ESP_LOGW(TAG, "pas a pas '%s' : appui -> %s (prochain : position %u du cycle)", v->id,
             a == CAT_CMD_UP ? "ouverture" : a == CAT_CMD_DOWN ? "fermeture" : "arret", (unsigned)n);
    return true;
}
/* Appuis encore necessaires pour obtenir `want`, le mouvement en cours avance jusqu'a maintenant. */
static int step_remaining(volet_t *v, const catalog_cycle_t *c, catalog_cmd_t want) {
    if (integrate_move(v, esp_timer_get_time())) end_of_travel(v);
    return step_presses(c, step_next_of(v, c), step_state(v), want);
}
/* Ordre ouvrir / fermer / stop : autant d'appuis que le cycle en demande, espaces de press_gap_ms. Le premier part tout
 * de suite ; les suivants sont PLANIFIES (step_tick, dans la boucle de suivi) : la tache qui a recu l'ordre (serveur
 * web, MQTT) ne l'attend pas, et un ordre suivant (un stop) est traite aussitot. Tout ordre remplace le plan d'avant.
 * 0 : obtenu, ou en route ; SH_CMD_REFUSED : rien emis, ou le cycle n'y mene pas. */
static int step_command(volet_t *v, const catalog_cycle_t *c, catalog_cmd_t want) {
    v->step_planned = false;   /* tout ordre efface les appuis planifies d'un ordre precedent */
    /* Sans temps de course mesure, la fin de course suivie n'est qu'un repli : en deduire plusieurs appuis risquerait
     * d'arreter un portail qu'on voulait fermer. Un appui alors, comme la telecommande, et le suivi reste indicatif.
     * Stop compris : l'immobilite n'est qu'estimee (fin de course de repli), le portail peut rouler encore. */
    if (!cover_travel_ok(v->travel_up_ms) || !cover_travel_ok(v->travel_down_ms)) {
        ESP_LOGW(TAG, "pas a pas '%s' : temps de course non etalonne, un seul appui", v->id);
        return step_press_once(v, c) ? 0 : SH_CMD_REFUSED;
    }
    /* Un arret demande a un portail immobile ne fait rien : un appui le mettrait en marche. Etalonne, son immobilite
     * se deduit d'une course mesuree. */
    if (want == CAT_CMD_STOP && v->dir == 0) return 0;
    int k = step_remaining(v, c, want);
    if (k == 0) return 0;
    if (k < 0) {
        ESP_LOGW(TAG, "pas a pas '%s' : ordre %s refuse, le cycle du type '%s' n'y mene pas", v->id, catalog_cmd_name(want), v->type);
        return SH_CMD_REFUSED;
    }
    if (!step_press_once(v, c)) return SH_CMD_REFUSED;
    if (step_remaining(v, c, want) > 0 && c->len > 1) {
        v->step_planned = true; v->step_want = (int8_t)want; v->step_left = (uint8_t)(c->len - 1);
        v->step_due_us = esp_timer_get_time() + (int64_t)c->press_gap_ms * 1000;
    }
    return 0;
}
/* Boucle de suivi (LOCK pris) : l'appui planifie d'un ordre pas a pas, s'il est du. L'action restante est RECALCULEE a
 * chaque appui : pendant l'attente, le portail peut atteindre une butee, et la carte saute alors le stop prevu ; un
 * nombre d'appuis fige d'avance finirait par un appui de trop. */
static void publish_volet_state(volet_t *v);   /* defini plus bas */
static void sync_defer_counter(uint32_t serial, uint16_t cnt);   /* defini plus bas, avec la synchro inter-cartes */
/* true : un appui est parti (la rafale a pris du temps, l'heure d'avant n'est plus la bonne). */
static bool step_tick(volet_t *v, int64_t now) {
    if (!v->step_planned || now < v->step_due_us) return false;
    const catalog_cmd_t want = (catalog_cmd_t)v->step_want;
    v->step_planned = false;
    const catalog_cycle_t *c = step_cycle_of(v);
    if (!c) return false;   /* type change entre-temps */
    const int k = step_remaining(v, c, want);
    if (k == 0) return false;
    if (k < 0 || !v->step_left) {
        ESP_LOGW(TAG, "pas a pas '%s' : ordre %s abandonne, le cycle du type '%s' n'y mene pas", v->id, catalog_cmd_name(want), v->type);
        return false;
    }
    if (!step_press_once(v, c)) return false;
    publish_volet_state(v);
    /* Un appui planifie part hors de shutters_cmd_synced : l'identite virtuelle partagee avec une autre carte doit
     * quand meme apprendre le compteur consomme, sinon l'autre carte reemettrait des compteurs deja vus. */
    if (v->virt) sync_defer_counter(v->virt_serial, v->virt_counter);
    if (step_remaining(v, c, want) > 0 && v->step_left > 1) {
        v->step_planned = true; v->step_left--;
        /* depuis la fin de la rafale, pas depuis `now` (pris avant) : sinon l'ecart reel entre deux appuis serait
         * press_gap_ms moins la duree de la rafale, et le moteur pourrait ignorer l'appui */
        v->step_due_us = esp_timer_get_time() + (int64_t)c->press_gap_ms * 1000;
    }
    return true;
}
/* Redemarrage pendant une course : la fiche a garde le cycle d'un portail EN MOUVEMENT (le prochain appui est le
 * stop qui suit ce mouvement), mais le suivi repart immobile. La carte du moteur, elle, ne s'est pas arretee : on
 * REPREND la course depuis la position retenue, comme si elle se poursuivait depuis la mise sous tension. La boucle
 * de suivi la mene a sa butee et saute alors le stop, comme la carte. */
static void resume_steps_at_boot(void) {
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *v = &s_volets[i];
        const catalog_cycle_t *c = step_cycle_of(v);
        if (!c || !v->step_known || v->step_next >= c->len || c->act[v->step_next] != CAT_CMD_STOP) continue;
        const int was = c->act[(v->step_next + c->len - 1) % c->len];
        if (was != CAT_CMD_UP && was != CAT_CMD_DOWN) continue;
        v->dir = was == CAT_CMD_UP ? +1 : -1; v->target = was == CAT_CMD_UP ? 0 : 100;
        v->own_move = true; v->last_tick_us = 0;
        ESP_LOGW(TAG, "pas a pas '%s' : redemarrage pendant une %s, la course suivie reprend", v->id, was == CAT_CMD_UP ? "ouverture" : "fermeture");
    }
}
/* Ordre a un appareil (hors centrale) : par le cycle de son bouton pas a pas s'il en a un, sinon par le bouton de
 * chaque commande. `step` : un appui du bouton pas a pas. 0 si emis (ou deja obtenu), SH_CMD_REFUSED sinon. */
static int device_cmd(volet_t *v, const char *cmd, int value) {
    const catalog_cycle_t *c = step_cycle_of(v);
    const int want = catalog_cmd_of(cmd);
    if (c) {
        if (!strcmp(cmd, CMD_STEP)) { v->step_planned = false; return step_press_once(v, c) ? 0 : SH_CMD_REFUSED; }
        if (want == CAT_CMD_UP || want == CAT_CMD_STOP || want == CAT_CMD_DOWN) return step_command(v, c, (catalog_cmd_t)want);
        ESP_LOGW(TAG, "'%s' : commande %s sans objet pour un bouton pas a pas, refusee", v->id, cmd);
        return SH_CMD_REFUSED;
    }
    /* position = % de FERMETURE (0 = ouvert/haut, 100 = ferme/bas). Une commande que l'appareil n'a pas emise (aucun
     * bouton ne la porte, trame absente) est REFUSEE : l'appelant le dit, rien n'est acquitte. */
    bool sent = false;
    if (want == CAT_CMD_UP)        sent = start_move(v, +1, 0);     /* ouvrir : monter vers 0 */
    else if (want == CAT_CMD_DOWN) sent = start_move(v, -1, 100);   /* fermer : descendre vers 100 */
    else if (want == CAT_CMD_STOP) sent = do_stop(v);
    else if (!strcmp(cmd, CMD_POS)) {   /* value = % de fermeture voulu */
        if (value < 0) value = 0;
        if (value > 100) value = 100;
        if (value > v->position + 1)      sent = start_move(v, -1, value);   /* plus ferme -> descendre */
        else if (value < v->position - 1) sent = start_move(v, +1, value);   /* plus ouvert -> monter */
        else { v->target = value; v->dir = 0; sent = true; }
    } else ESP_LOGW(TAG, "'%s' : commande %s inconnue, refusee", v->id, cmd);
    return sent ? 0 : SH_CMD_REFUSED;
}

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
    const catalog_type_t *t = catalog_type(v->type);   /* un type sans position (portail) n'en publie jamais */
    return t && t->positional && s_log_frames && !v->central && !is_zone(v)
        && cover_travel_ok(v->travel_up_ms) && cover_travel_ok(v->travel_down_ms);
}

/* Publie description + position + etat du volet (retained). Appele sous LOCK. La description
 * (attrs : type, positionnel) sert au portail cloud pour choisir la carte ; elle part avec l'etat,
 * donc a chaque changement et a chaque resynchronisation. Publie des que le MQTT local OU le cloud
 * est la : un boitier pilote seulement par le cloud doit aussi montrer ses appareils. */
static void publish_volet_state(volet_t *v) {
    if (!s_mqtt_ready && !mqtt_cloud_is_connected()) return;
    /* attrs : type, positionnel, reglages (~120 o) + le nom echappe (SH_ID_LEN octets, au pire x6 en
     * \\u00XX) + pour une centrale ou une zone, ses membres (slugs entre guillemets). STATIQUES : trop gros
     * pour la pile de la tache appelante, et on est sous LOCK (un seul appelant a la fois). */
    /* Les membres (centrale, zone) et les boutons pulse (appareil simple) ne partent jamais ensemble : la place
     * est celle du plus long. Un bouton : {"id":..,"label":..} avec l'id et le libelle echappes (2 octets par octet
     * au pire, le catalogue refuse les caracteres de controle). */
    #define ATTRS_MEMBERS_LEN (SH_MAX_VOLETS * (SH_ID_LEN + 3))
    #define ATTRS_BUTTONS_LEN (CATALOG_BUTTONS_MAX * (24 + 2 * CATALOG_BUTTON_ID_MAX + 2 * CATALOG_BUTTON_LABEL_MAX))
    static char attrs[160 + 7 * SH_ID_LEN + (ATTRS_BUTTONS_LEN > ATTRS_MEMBERS_LEN ? ATTRS_BUTTONS_LEN : ATTRS_MEMBERS_LEN)],
                member_slugs[SH_MEMBERS_LEN];
    static cover_button_t press[CATALOG_BUTTONS_MAX];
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
    /* ses boutons pulse, publies pour le portail cloud (il ne les montre pas encore : voir le plugin) */
    int n_press = 0;
    const catalog_pad_t *pad = cfg_device_pad(v);
    for (int i = 0; pad && i < pad->count && n_press < CATALOG_BUTTONS_MAX; i++) {
        const catalog_button_t *b = catalog_pad_button(pad, i);
        if (b && b->command == CATALOG_BTN_PULSE) press[n_press++] = (cover_button_t){ .id = b->id, .label = b->label };
    }
    const cover_attrs_t ca = { .type = v->type, .positional = volet_positional(v), .name = v->id, .up_ms = v->travel_up_ms,
                               .down_ms = v->travel_down_ms, .rank = volet_rank(v), .orientation = v->orientation,
                               .role = role, .members = member_slugs, .uid = v->uid, .buttons = press, .n_buttons = n_press };
    if (cover_attrs_json(&ca, attrs, sizeof(attrs)) > 0) {
        snprintf(topic, sizeof(topic), "openprofalux/cover/%s/attrs", slug);
        pub_defer(topic, attrs, 1, 1);
    }
    if (volet_positional(v)) {   /* position publiee seulement si elle se suit (meme regle que la decouverte) */
        snprintf(topic, sizeof(topic), "openprofalux/cover/%s/position", slug);
        snprintf(pl, sizeof(pl), "%d", 100 - (int)(v->position + 0.5f));   /* HA = % d'OUVERTURE (100=ouvert) ; interne = fermeture */
        pub_defer(topic, pl, 0, 1);
    }
    ha_state_str(v, st);
    snprintf(topic, sizeof(topic), "openprofalux/cover/%s/state", slug);
    pub_defer(topic, st, 0, 1);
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

/* Les boutons pulse d'un appareil (docs/PROFILES.md, section 5.1) : une entite button de Home Assistant par bouton,
 * nommee « <appareil> <libelle> ». Un appui publie l'id du bouton sur openprofalux/cover/<slug>/pulse, que
 * shutters_mqtt_on_message rend a shutters_pulse. pl : un tampon de travail de cap octets. Sous LOCK. */
#define TOPIC_PULSE "pulse"
static void announce_buttons(const volet_t *v, const char *slug, const char *devname, char *pl, size_t cap) {
    const catalog_pad_t *pad = v->central ? NULL : cfg_device_pad(v);
    char topic[160];
    for (int i = 0; pad && i < pad->count; i++) {
        const catalog_button_t *b = catalog_pad_button(pad, i);
        if (b->command != CATALOG_BTN_PULSE) continue;
        cJSON *o = cJSON_CreateObject();   /* cJSON : un libelle avec guillemets ne casse pas le JSON */
        if (!o) return;
        char name[SH_ID_LEN + CATALOG_BUTTON_LABEL_MAX + 1], uid[64], cmd_topic[96];
        snprintf(name, sizeof name, "%s %s", v->id, b->label);
        snprintf(uid, sizeof uid, "openprofalux_%s_%s", slug, b->id);
        snprintf(cmd_topic, sizeof cmd_topic, "openprofalux/cover/%s/" TOPIC_PULSE, slug);
        cJSON_AddStringToObject(o, "name", name);
        cJSON_AddStringToObject(o, "unique_id", uid);
        cJSON_AddStringToObject(o, "object_id", uid);
        cJSON_AddStringToObject(o, "command_topic", cmd_topic);
        cJSON_AddStringToObject(o, "payload_press", b->id);
        char avail[64]; snprintf(avail, sizeof avail, "openprofalux/%s/status", s_device);
        cJSON_AddStringToObject(o, "availability_topic", avail);
        cJSON_AddStringToObject(o, "payload_available", "online");
        cJSON_AddStringToObject(o, "payload_not_available", "offline");
        cJSON *d = cJSON_AddObjectToObject(o, "device");
        cJSON *ids = d ? cJSON_AddArrayToObject(d, "identifiers") : NULL;
        if (ids) cJSON_AddItemToArray(ids, cJSON_CreateString("openprofalux"));
        if (d) { cJSON_AddStringToObject(d, "name", devname); cJSON_AddStringToObject(d, "manufacturer", "isno.fr"); cJSON_AddStringToObject(d, "model", "OpenProfalux"); }
        const bool ok = cJSON_PrintPreallocated(o, pl, (int)cap, false);
        cJSON_Delete(o);
        if (!ok) { ESP_LOGW(TAG, "%s : bouton %s, annonce trop longue", v->id, b->id); continue; }
        snprintf(topic, sizeof topic, "homeassistant/%s/%s/config", catalog_component_name(CAT_COMPONENT_BUTTON), uid);
        pub_defer(topic, pl, 1, 1);
    }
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
    /* L'entite vient du TYPE de l'appareil (types[].entity) : sa famille fait le topic, sa classe le
     * device_class. Un type que le catalogue ne declare pas n'est pas annonce : il n'a ni boutons ni entite. */
    const catalog_type_t *type = catalog_type(v->type);
    if (!type) { ESP_LOGW(TAG, "%s : type %s inconnu du catalogue, pas annonce a Home Assistant", v->id, v->type); free(pl); return; }
    /* Ses boutons pulse : une entite button chacun, sous le meme appareil */
    announce_buttons(v, slug, devname, pl, 1536);
    /* La famille button n'a pas d'entite a elle : seulement ses boutons */
    if (type->component == CAT_COMPONENT_BUTTON) { free(pl); return; }
    snprintf(topic, sizeof(topic), "homeassistant/%s/openprofalux_%s/config", catalog_component_name(type->component), slug);
    /* Cles en TOUTES LETTRES (alignees sur OpenXtraflame) ; device PARTAGE (un seul appareil
     * "OpenProfalux" regroupe tous les volets) ; topics command/state SLUGIFIES.
     * optimistic : HA en deduit assumed_state, et son interface laisse alors Ouvrir et Fermer
     * toujours actifs. Sans lui, un volet que HA croit ferme n'a plus de bouton Fermer : une
     * commande ratee, ou une position mal suivie, ne se rattrapait qu'en le remontant d'abord.
     * C'est le cas reel : le moteur ne renvoie rien, l'etat est suppose. HA continue de lire
     * state_topic ; il affiche juste l'etat vise des l'envoi, avant celui du boitier. */
    snprintf(pl, 1536,
        "{\"name\":\"%s\",\"unique_id\":\"openprofalux_%s\",\"object_id\":\"openprofalux_%s\",\"device_class\":\"%s\","
        "\"command_topic\":\"openprofalux/cover/%s/set\","
        "\"payload_open\":\"OPEN\",\"payload_close\":\"CLOSE\",\"payload_stop\":\"STOP\",\"optimistic\":true,"
        "%s"
        "\"state_topic\":\"openprofalux/cover/%s/state\","
        "\"availability_topic\":\"openprofalux/%s/status\",\"payload_available\":\"online\",\"payload_not_available\":\"offline\","
        "\"device\":{\"identifiers\":[\"openprofalux\"],\"name\":\"%s\","
        "\"manufacturer\":\"isno.fr\",\"model\":\"OpenProfalux\",\"configuration_url\":\"%s\"}}",
        v->id, slug, slug, type->device_class, slug, pos, slug, s_device, devname, cu);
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

/* Efface la decouverte HA des boutons pulse d'un appareil, ceux de son pave ACTUEL (announce_buttons). Appelee
 * aussi avant qu'un profil change de pave : ses anciens boutons ne restent pas dans Home Assistant (l'annonce
 * qui suit republie ceux qui restent ; pub_defer garde le dernier message d'un topic). Sous LOCK. */
static void clear_buttons(const volet_t *v, const char *slug) {
    const catalog_pad_t *pad = v->central ? NULL : cfg_device_pad(v);
    for (int i = 0; pad && i < pad->count; i++) {
        const catalog_button_t *b = catalog_pad_button(pad, i);
        if (b->command != CATALOG_BTN_PULSE) continue;
        char btopic[160];
        snprintf(btopic, sizeof btopic, "homeassistant/%s/openprofalux_%s_%s/config", catalog_component_name(CAT_COMPONENT_BUTTON), slug, b->id);
        pub_defer(btopic, "", 0, 1);
    }
}

static void buttons_snapshot(const volet_t *v, struct pulse_ids *out) {
    memset(out, 0, sizeof *out);
    const catalog_pad_t *pad = v->central ? NULL : cfg_device_pad(v);
    for (int i = 0; pad && i < pad->count && out->n < CATALOG_BUTTONS_MAX; i++) {
        const catalog_button_t *b = catalog_pad_button(pad, i);
        if (b->command == CATALOG_BTN_PULSE) snprintf(out->id[out->n++], CATALOG_BUTTON_ID_MAX, "%s", b->id);
    }
}
static void clear_dropped_buttons(const volet_t *v, const struct pulse_ids *before) {
    const catalog_pad_t *pad = v->central ? NULL : cfg_device_pad(v);
    char slug[SH_ID_LEN];
    slugify(slug, sizeof slug, v->id);
    for (int k = 0; k < before->n; k++) {
        const catalog_button_t *b = catalog_pad_button(pad, catalog_pad_find(pad, before->id[k]));
        if (b && b->command == CATALOG_BTN_PULSE) continue;   /* toujours la : l'annonce le garde */
        char btopic[160];
        snprintf(btopic, sizeof btopic, "homeassistant/%s/openprofalux_%s_%s/config", catalog_component_name(CAT_COMPONENT_BUTTON), slug, before->id[k]);
        pub_defer(btopic, "", 0, 1);
    }
}

/* Efface la decouverte HA d'un cover : payload retenu vide sur le topic de config (HA
 * retire alors l'entite) + ses topics d'etat/position/attrs. Sans ca, un volet supprime reste
 * affiche dans Home Assistant (le discovery retenu survit) et sur le portail cloud (attrs retenu,
 * relu a chaque redemarrage du portail). Pas de condition sur la liaison locale : le cloud peut
 * etre connecte sans elle (pub_flush publie sur chaque liaison connectee). Sous LOCK. */
static void clear_one(volet_t *v) {
    char topic[96], slug[SH_ID_LEN];
    slugify(slug, sizeof(slug), v->id);
    for (int c = 0; c < CAT_COMPONENT_COUNT; c++) {   /* sous chaque famille : le type a pu changer depuis l'annonce */
        snprintf(topic, sizeof(topic), "homeassistant/%s/openprofalux_%s/config", catalog_component_name((catalog_component_t)c), slug);
        pub_defer(topic, "", 0, 1);   /* vide + retenu -> HA retire l'entite */
    }
    clear_buttons(v, slug);
    snprintf(topic, sizeof(topic), "openprofalux/cover/%s/state", slug);
    pub_defer(topic, "", 0, 1);
    snprintf(topic, sizeof(topic), "openprofalux/cover/%s/position", slug);
    pub_defer(topic, "", 0, 1);
    snprintf(topic, sizeof(topic), "openprofalux/cover/%s/attrs", slug);
    pub_defer(topic, "", 0, 1);   /* vide = appareil retire pour le portail (fait gone) */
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
    clear_one(&s_volets[idx]);         /* retire l'entite HA (discovery retenu) AVANT de perdre le volet */
    cfg_model_remove(&s_model, idx);   /* libere la liste d'une centrale */
    save_cfg();
    update_listening();   /* plus aucun volet -> coupe l'ecoute permanente */
    UNLOCK();
    pub_flush();          /* pousse l'effacement MQTT hors LOCK */
    if (pfx_virt) pfx_enrol_note_counter(vser, vcnt);   /* table d'enrolement, hors LOCK */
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
            /* un membre qui refuse la commande (aucun bouton ne la porte) ne bloque pas les autres ; un portail
             * pas a pas y obeit par son cycle (ses appuis suivants sont planifies, la diffusion ne les attend pas) */
            const int mc = catalog_cmd_of(cmd);
            if (mc == CAT_CMD_UP || mc == CAT_CMD_DOWN || mc == CAT_CMD_STOP) device_cmd(m, cmd, 0);
            publish_volet_state(m);
        }
        if (!strcmp(cmd, "up")) v->position = 0; else if (!strcmp(cmd, "down")) v->position = 100;
        v->dir = 0;
        publish_volet_state(v);
        UNLOCK(); pub_flush();
        return 0;
    }
    if (!strcmp(cmd, "prog")) {   /* appairage Somfy RTS : emet la commande PROG vers le moteur */
        if (!v->virt || (volet_proto_t)v->proto != VOLET_PROTO_SOMFY_RTS) {
            ESP_LOGW(TAG, "CMD prog refusee : '%s' n'est pas un volet Somfy virtuel", id);
            UNLOCK(); return -1;
        }
        radio_pause_rx(true);
        const catalog_protocol_t *rts = catalog_protocol(CAT_ENC_SOMFY_RTS);   /* commande d'appairage : enrol.command */
        bool sent = rts && rts->enrol.command >= 0 && somfy_emit_cmd(v, (catalog_cmd_t)rts->enrol.command);
        radio_pause_rx(false);
        UNLOCK();
        return sent ? 0 : -1;
    }
    if (!strcmp(cmd, CMD_POS) && is_zone(v)) {   /* zone : pas de position (voir announce_one) */
        ESP_LOGW(TAG, "CMD pos refusee : '%s' est une zone", id);
        UNLOCK(); return -1;
    }
    const int rc = device_cmd(v, cmd, value);
    publish_volet_state(v);
    UNLOCK();
    pub_flush();
    return rc;
}

/* ── Synchro inter-cartes : compteur roulant PARTAGE + verrou d'emission, par MQTT.
 * Deux cartes qui portent la MEME identite virtuelle (meme serial) doivent avancer le MEME compteur,
 * que l'ordre vienne de HA ou de l'UI de l'une d'elles, et ne jamais emettre en meme temps.
 *   openprofalux/counter/<serial>  retained : le compteur ; a la reception on garde le MAX (vc_keep).
 *   openprofalux/busy/<serial>     1/0      : verrou ; un busy recu arme un refus local ~3 s (auto-
 *                                             expire si la carte emettrice plante : jamais de blocage).
 * Les publications se font HORS LOCK (mqtt_pub_raw direct, JAMAIS sous le LOCK, voir pub_defer). ── */
#define SYNC_LOCK_MS   1500u   /* duree max d'une emission : verrou local tenu au plus ce temps */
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
/* Meme publication, SOUS LOCK (boucle de suivi) : differee jusqu'a sa liberation. */
static void sync_defer_counter(uint32_t serial, uint16_t cnt) {
    char t[48], p[8]; sync_topic(t, sizeof t, "counter", serial);
    snprintf(p, sizeof p, "%u", cnt);
    pub_defer(t, p, 0, 1);
}
static void sync_pub_busy(uint32_t serial, bool on) {
    char t[48]; sync_topic(t, sizeof t, "busy", serial);
    mqtt_pub_raw(t, on ? "1" : "0", 0, 0);
}
/* Index du volet VIRTUEL de ce serial, ou -1. Lecture sous LOCK (tableau partage). */
static int sync_idx_by_serial(uint32_t serial) {
    int idx = -1; LOCK();
    for (int i = 0; i < s_nvolets; i++)
        if (s_volets[i].virt && s_volets[i].virt_serial == serial) { idx = i; break; }
    UNLOCK(); return idx;
}

/* Pilotage AVEC synchro : a appeler a la place de shutters_cmd pour un ordre HA ou UI. Pose le
 * verrou (busy=1) AVANT d'emettre, puis publie le compteur et leve le verrou APRES. Refuse
 * (SH_CMD_BUSY) si une emission du meme serial est deja en cours ici ou sur l'autre carte. */
int shutters_cmd_synced(const char *id, const char *cmd, int value) {
    memtrace_window("volet", 6000, false);
    uint32_t serial = 0; int idx = -1;
    LOCK();
    volet_t *v = find_volet(id);
    if (v && v->virt) { serial = v->virt_serial; idx = (int)(v - s_volets); }
    UNLOCK();
    if (idx >= 0 && !s_self_emit[idx] && s_busy_until[idx] && sync_now_ms() < s_busy_until[idx])
        return SH_CMD_BUSY;                              /* une emission de ce serial est deja en cours */
    if (idx >= 0) { s_self_emit[idx] = true; s_busy_until[idx] = sync_now_ms() + SYNC_LOCK_MS; sync_pub_busy(serial, true); }
    memprobe("volet-avant-cmd");
    int rc = shutters_cmd(id, cmd, value);               /* prend le LOCK, emet, avance virt_counter */
    memprobe("volet-apres-cmd");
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

/* Un appui sur un bouton « pulse » d'un appareil copie : sa trame, rejouee une fois, sans suivi de position (un tel
 * bouton n'a pas d'etat). Seul un encodeur de capture en a (catalog.c, pad_fits_encoder) : pas de compteur roulant a
 * synchroniser entre cartes. 0 si emis ; -1 appareil introuvable ; SH_CMD_REFUSED si le bouton n'est pas un bouton
 * press de son pave, ou si sa trame manque. */
int shutters_pulse(const char *id, const char *button) {
    LOCK();
    volet_t *v = find_volet(id);
    if (!v) { UNLOCK(); return -1; }
    const catalog_pad_t *pad = v->central ? NULL : cfg_device_pad(v);
    const catalog_button_t *b = catalog_pad_button(pad, catalog_pad_find(pad, button));
    int rc = SH_CMD_REFUSED;
    if (!b || b->command != CATALOG_BTN_PULSE) ESP_LOGW(TAG, "'%s' : %s n'est pas un bouton pulse de son pave, refuse", v->id, button ? button : "(null)");
    else if (!cfg_device_is_replay(v)) ESP_LOGW(TAG, "'%s' : bouton %s sans capture, refuse", v->id, b->id);
    else {
        radio_pause_rx(true);
        rc = rejeu_emit(v, catalog_button_capture(b)) ? 0 : SH_CMD_REFUSED;
        radio_pause_rx(false);
    }
    UNLOCK();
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
            /* appui planifie d'un ordre pas a pas (portail). Sa rafale a pris du temps et step_press_once a pose
             * last_tick_us apres elle : integrer avec l'heure d'avant donnerait un delta negatif (revue de la PR #156). */
            if (step_tick(v, now)) now = esp_timer_get_time();
            if (v->dir == 0) continue;
            const bool reached = integrate_move(v, now);
            if (reached) {
                if (!v->own_move) freeze(v);                                /* mouvement externe : on fige le suivi */
                else if (v->target > 0 && v->target < 100) do_stop(v);      /* notre commande vers une position INTERMEDIAIRE : STOP pour figer */
                else end_of_travel(v);   /* pleine course : butee, own_move false, retenir la position (et le cycle) */
            }
            /* sinon mouvement en cours : le moteur (le notre, lance par une rafale, ou l'externe)
             * tourne tout seul jusqu'au STOP / butee ; on integre juste la position sans re-emettre */
            /* publie l'etat HA quand la position (entiere) ou la direction change */
            if (reached || (int)(v->position + 0.5f) != v->pub_pos || v->dir != v->pub_dir)
                publish_volet_state(v);
        }
        if (++remotes_ticks * TICK_MS >= REMOTES_SYNC_MS) { remotes_ticks = 0; remotes_sync(); }   /* telecommandes connues (portail) */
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
int shutters_learn_assign(const char *id, const char *action, const char *bits, const char *profile) {
    if (!id || !*id || !bits) return -1;
    LOCK();
    volet_t *v = get_or_create(id);
    if (!v) { UNLOCK(); return -1; }
    uint8_t btn = bits_button(bits);
    if      (!strcmp(action, "up"))   { strlcpy(v->up, bits, SH_BITS_LEN);   v->up_btn = btn; }
    else if (!strcmp(action, "down")) { strlcpy(v->down, bits, SH_BITS_LEN); v->down_btn = btn; }
    else if (!strcmp(action, "stop")) { strlcpy(v->stop, bits, SH_BITS_LEN); v->stop_btn = btn; }
    else { UNLOCK(); return -1; }
    /* une telecommande copiee : le profil choisi a l'ajout, sinon celui de sa marque, s'il n'en a pas. APRES la
     * trame : une fiche vide n'a pas d'encodeur, donc pas de profil (cfg_device_encoder). Des la premiere trame :
     * le profil donne alors son type a la fiche neuve, qu'un profil pose plus tard ne remplacerait plus. */
    const cfg_tx_t radio = keeloq_radio_tx();
    cfg_device_assign_copy_profile(v, &radio, profile);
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
    /* Un volet : le type du numero legacy du volet, celui des fiches qui n'en disent rien (default_type, cfg_model.c).
     * Tout autre type (portail, ou un type ajoute depuis) est refuse, comme avant les cles (#134). */
    const char *shutter = catalog_type_of_legacy(CATALOG_LEGACY_SHUTTER) ?: "";
    LOCK();
    int n = s_nvolets;
    for (int i = 0; i < n; i++)
        devs[i] = (sched_device_t){ s_volets[i].id, s_volets[i].central, !strcmp(s_volets[i].type, shutter), s_volets[i].members };
    sched_target_kind_t k = sched_target_kind(devs, n, id);
    UNLOCK();
    return k;
}

/* Cree (ou convertit) un volet VIRTUEL a partir d'une identite 0x067 enrolee : il apparait
 * dans l'onglet Volets + en cover HA, et pilote le moteur par generation (compteur roulant). */
int shutters_create_virtual(const char *id, uint32_t serial, uint16_t counter, const char *profile) {
    if (!id || !*id) return -1;
    LOCK();
    volet_t *v = get_or_create(id);
    if (!v) { UNLOCK(); return -1; }
    v->virt = true;
    v->proto = VOLET_PROTO_PROFALUX;   /* seul generateur cable aujourd'hui */
    v->virt_serial = serial;
    v->virt_counter = counter;
    /* Le profil CHOISI des la creation : il donne son type a une fiche neuve (boutons, classe Home Assistant).
     * Attribue plus tard, il ne remplacerait plus le type deja pose par le profil generique. Une fiche existante
     * convertie garde son type (cfg_device_assign_profile ne remplace qu'un type vide). */
    assign_profile(v, profile);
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
sh_somfy_create_t shutters_create_virtual_somfy(const char *id, uint32_t address, const char *profile) {
    if (!id || !*id || !address || address > SOMFY_RTS_ADDR_MAX) return SH_SOMFY_INVALID;
    if (strlen(id) >= SH_ID_LEN) return SH_SOMFY_NAME_TOO_LONG;
    /* Une adresse Somfy ne doit JAMAIS ressembler a une identite Profalux 0x067 valide. Sinon un
     * ancien firmware (d'avant le champ `proto`) qui restaure ce volet le prendrait pour un volet
     * virtuel Profalux et emettrait une vraie trame 0x067 sur 868, pouvant commander un moteur
     * Profalux du meme foyer mixte. On refuse ces adresses a la source : le cas devient impossible,
     * y compris sur les firmwares deja deployes. */
    if (pfx_key_for_serial(address, NULL, NULL)) {
        ESP_LOGW(TAG, "volet Somfy '%s' refuse : adresse 0x%06X ressemble a une identite Profalux 0x067",
                 id, (unsigned)address);
        return SH_SOMFY_INVALID;
    }
    LOCK();
    volet_t *v = find_volet(id);
    if (v) {
        bool same = v->virt && v->proto == VOLET_PROTO_SOMFY_RTS && v->virt_serial == address;
        UNLOCK();
        if (!same) ESP_LOGW(TAG, "volet Somfy '%s' refuse : nom deja pris", id);
        return same ? SH_SOMFY_CREATED : SH_SOMFY_NAME_TAKEN;
    }
    v = get_or_create(id);
    if (!v) { UNLOCK(); return SH_SOMFY_INVALID; }
    v->virt = true;
    v->proto = VOLET_PROTO_SOMFY_RTS;
    v->virt_serial = address;
    v->virt_counter = 1;
    /* le profil choisi a l'ajout, sinon celui de la marque : porteuse et format de trame (56 ou 80 bits),
     * tant que la fiche laisse 0. Attribue ici, avant le premier PROG (revue de la PR #156). */
    assign_profile(v, profile);
    save_cfg();
    announce_one(v);
    UNLOCK();
    pub_flush();
    ESP_LOGW(TAG, "volet Somfy '%s' cree : adresse 0x%06X", id, (unsigned)address);
    return SH_SOMFY_CREATED;
}

/* Cree (ou convertit) un appareil a REJEU BRUT : ni clone bit-string, ni virtuel. Les cadres
 * par commande arrivent ensuite par shutters_rejeu_capture. `type` : la cle d'un type du catalogue. */
int shutters_create_rejeu(const char *id, const char *type) {
    if (!id || !*id || !catalog_type(type)) return -1;
    LOCK();
    volet_t *v = get_or_create(id);
    if (!v) { UNLOCK(); return -1; }
    /* Sa capture est dans un fichier que le demarrage n'a pas relu : un document vide l'ecraserait */
    if (!cfg_device_replay_reload(&s_model, v)) { UNLOCK(); return -1; }
    v->virt = false;
    /* Un rejeu sans capture encore : un document vide le dit. Sans lui, la fiche passait pour une copie
     * KeeLoq et recevait le profil d'une telecommande Profalux (constate sur une Super). */
    if (!v->rejeu && !(v->rejeu = cfg_replay_empty())) { UNLOCK(); return -1; }
    strlcpy(v->type, type, sizeof v->type);
    assign_profile(v, NULL);
    save_cfg();
    announce_one(v);
    UNLOCK();
    pub_flush();
    ESP_LOGW(TAG, "appareil rejeu brut '%s' cree (type %s)", id, type);
    return 0;
}

/* Corrige le type d'un appareil DEJA cree, sans reenroler ni recapturer : l'id, l'identite, le compteur
 * et les captures restent. Sert a reparer un type mal attribue. `type` : la cle d'un type du catalogue. */
int shutters_set_type(const char *id, const char *type) {
    if (!id || !*id || !catalog_type(type)) return -1;   /* seulement un type que le catalogue declare */
    LOCK();
    volet_t *v = find_volet(id);
    if (!v) { UNLOCK(); return -1; }
    strlcpy(v->type, type, sizeof v->type);
    save_cfg();
    announce_one(v);   /* republie l'entite (un libelle HA peut dependre du type) */
    UNLOCK();
    pub_flush();
    ESP_LOGW(TAG, "appareil '%s' : type change en %s", id, type);
    return 0;
}

/* Capture le cadre OOK brut d'UNE commande (cmd = "up"/"stop"/"down") sur la radio `radio` et
 * le range dans l'appareil. La capture (~15 s, mutex radio) se fait HORS du LOCK shutters ; le
 * rangement + sauvegarde sous LOCK. Rend le nombre d'impulsions (>0), <=0 si rien / erreur. */
int shutters_rejeu_capture(const char *id, const char *cmd, int radio, uint32_t freq_khz, const char *profile, bool *backup_full) {
    *backup_full = false;
    if (!id || !*id || !cmd || !*cmd) return -1;
    static uint8_t  lvl[REJEU_MAX_PULSES];
    static uint16_t us[REJEU_MAX_PULSES];
    int8_t rssi = 0;
    /* La modulation du profil de l'appareil (une copie la choisit, un protocole natif l'impose) ; sans profil, l'OOK. */
    modem_t modem = MODEM_OOK;
    LOCK();
    volet_t *dev = find_volet(id);
    /* Le profil choisi a l'ajout se pose AVANT la capture : c'est lui qui dit la modulation, et si la capture doit se
     * decoder. Pose apres, la premiere capture d'un appareil neuf se faisait avec le profil devine a sa creation. */
    if (dev && profile && *profile && strcmp(dev->profile, profile)) {
        assign_profile(dev, profile);
        if (!strcmp(dev->profile, profile)) { save_cfg(); announce_one(dev); }
    }
    /* La cle doit etre celle d'un bouton de son pave : une autre ne serait jamais emise, et une cle reservee (la
     * porteuse, la modulation) ecraserait ce que le document de capture dit de lui-meme. */
    const catalog_pad_t *pad = dev ? cfg_device_pad(dev) : NULL;
    bool known = false;
    for (int i = 0; pad && i < pad->count && !known; i++) known = !strcmp(catalog_button_capture(catalog_pad_button(pad, i)), cmd);
    if (!known) {
        UNLOCK();
        ESP_LOGW(TAG, "rejeu capture '%s' : %s n'est la cle d'aucun bouton de son pave, refusee", id, cmd);
        return -1;
    }
    const catalog_profile_t *prof = dev ? catalog_profile(dev->profile) : NULL;
    if (prof) modem = prof->modem;
    const catalog_protocol_t *fixed = prof && prof->encoder == CAT_ENC_FIXED_CODE ? catalog_protocol(prof->encoder) : NULL;
    UNLOCK();
    pub_flush();
    int n = radio_capture_raw_on_freq(radio, freq_khz, modem, 15000, lvl, us, REJEU_MAX_PULSES, &rssi);
    if (n < 2) { ESP_LOGW(TAG, "rejeu capture '%s' cmd=%s : rien (rc=%d)", id, cmd, n); return n <= 0 ? n : -1; }
    /* Code fixe : la capture n'est gardee que si elle se decode avec la trame du protocole ; sinon l'emission ne
     * saurait rien en tirer. On redemande l'appui plutot que de ranger une capture inutilisable. */
    if (fixed) {
        static uint32_t us32[REJEU_MAX_PULSES];
        for (int i = 0; i < n; i++) us32[i] = us[i];
        uint32_t code = 0;
        if (fixed_code_decode(&fixed->frame, lvl, us32, n, &code) != 0) {
            ESP_LOGW(TAG, "rejeu capture '%s' cmd=%s : %d impulsions, aucune trame du protocole", id, cmd, n);
            return SHUTTERS_CAPTURE_UNDECODED;
        }
        ESP_LOGW(TAG, "rejeu capture '%s' cmd=%s : code 0x%lX", id, cmd, (unsigned long)code);
    }
    const char *band = NULL; uint32_t carrier = 0, cur = 0, low = 0, high = 0; uint8_t pn = 0, ver = 0;
    cc1101_radio_info(radio, &band, &carrier, &cur, &low, &high, &pn, &ver);
    uint32_t freq = freq_khz ? freq_khz : (cur ? cur : carrier);   /* freq du profil de marque si fournie, sinon porteuse de la radio */
    LOCK();
    volet_t *v = find_volet(id);
    const size_t reserved = backup_reserved();
    cfg_capture_rc_t rc = v ? cfg_device_store_capture(&s_model, v, cmd, freq, modem, lvl, us, n, reserved) : CFG_CAPTURE_ERR;
    if (rc == CFG_CAPTURE_OK) save_cfg();
    UNLOCK();
    *backup_full = rc == CFG_CAPTURE_BACKUP_FULL;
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
    /* Le type d'une centrale : celui qu'avaient les fiches sans type (mode legacy, numero 0), comme avant
     * les profils ; le cloud en tire les commandes de la centrale. */
    if (!v->type[0]) strlcpy(v->type, catalog_type_of_legacy(CATALOG_LEGACY_SHUTTER) ?: "", sizeof v->type);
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
        if (r->serial[0] && !strcmp(r->serial, serial) && r->hop == hop) {   /* reconstruit les 66 bits */
            build_frame_bits(bits, (uint32_t)strtoul(serial, NULL, 16), r->button, hop); break;
        }
    }
    UNLOCK();
    if (!bits[0]) return -1;
    return shutters_learn_assign(id, action, bits, NULL);   /* prend son propre LOCK */
}

/* Affecte a un volet les commandes d'une telecommande deja captee : pour chaque commande, la trame la plus
 * recente de ce serial dans le journal RF (codes KeeLoq du catalogue). Les commandes absentes du journal restent a
 * apprendre. *learned recoit "up,stop,down" (celles trouvees). Coeur commun de la creation et de
 * l'association : une seule lecture du journal. */
static int assign_from_journal(const char *id, const char *serial, char *learned, size_t cap, const char **why) {
    /* Codes des boutons d'une telecommande KeeLoq : catalogue (protocole de l'encodeur KeeLoq). */
    const struct { const char *action; int btn; } CMD[] = {
        { catalog_cmd_name(CAT_CMD_UP),   catalog_code(CAT_ENC_KEELOQ, CAT_CMD_UP) },
        { catalog_cmd_name(CAT_CMD_STOP), catalog_code(CAT_ENC_KEELOQ, CAT_CMD_STOP) },
        { catalog_cmd_name(CAT_CMD_DOWN), catalog_code(CAT_ENC_KEELOQ, CAT_CMD_DOWN) } };
    char bits[3][SH_BITS_LEN] = {{0}};
    LOCK();
    /* du plus recent au plus ancien : s_rfhead est la prochaine place libre de l'anneau */
    for (int k = 1; k <= s_rf_n; k++) {
        rfrec_t *r = &s_rf[(s_rfhead - k + s_rf_n) % s_rf_n];
        if (!r->serial[0] || strcmp(r->serial, serial)) continue;
        for (int c = 0; c < 3; c++)
            if (!bits[c][0] && r->button == CMD[c].btn)
                build_frame_bits(bits[c], (uint32_t)strtoul(serial, NULL, 16), r->button, r->hop);
    }
    UNLOCK();
    if (!bits[0][0] && !bits[1][0] && !bits[2][0]) { *why = "aucune trame ▲ ■ ▼ de cette telecommande dans le journal RF"; return -1; }
    for (int c = 0; c < 3; c++) {
        if (!bits[c][0]) continue;
        if (shutters_learn_assign(id, CMD[c].action, bits[c], NULL) != 0) { *why = "affectation au volet impossible"; return -1; }
        if (cap) { if (learned[0]) strlcat(learned, ",", cap); strlcat(learned, CMD[c].action, cap); }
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
 * marque=NULL laisse la provenance inchangee, profile=NULL le profil. Une valeur < 0 ou > plafond est
 * ignoree (garde l'actuelle). */
int shutters_set_tx_params(const char *id, uint32_t freq_khz, uint32_t te_us,
                           int rpt, int rmt, int frame_bits, const char *marque, const char *profile) {
    /* Garde de bande a l'enregistrement (#134, etape 7) : une porteuse qu'aucune radio de la carte ne couvre est
     * refusee ici, avant de devenir celle de l'appareil. La garde d'emission (cc1101.c) reste la derniere barriere. */
    if (freq_khz && cc1101_radio_for_khz(freq_khz) < 0) {
        ESP_LOGE(TAG, "'%s' : frequence %u kHz refusee, hors des bandes de la carte", id ? id : "?", (unsigned)freq_khz);
        return SH_TX_OUT_OF_BAND;
    }
    LOCK();
    volet_t *v = find_volet(id);
    if (!v) { UNLOCK(); return -1; }
    if (profile) assign_profile(v, profile);   /* le profil choisi a l'ajout ou a l'edition */
    v->freq_khz = freq_khz;                                  /* 0 = heriter */
    v->te_us    = (te_us && !tx_te_accepted(te_us)) ? v->te_us : te_us;   /* hors plage HCS300 : on garde */
    if (rpt >= TXOVR_INHERIT && rpt <= TXOVR_ON) v->tx_rpt = (uint8_t)rpt;
    if (rmt >= TXOVR_INHERIT && rmt <= TXOVR_ON) v->tx_rmt = (uint8_t)rmt;
    if (frame_bits == 56 || frame_bits == 80) v->frame_bits = (uint8_t)frame_bits;   /* Somfy ; autre = inchange */
    if (marque) strlcpy(v->marque, marque, SH_ID_LEN);
    cfg_device_inherit_equal(v, profile_of(v));   /* egal au profil : herite, pour suivre ses corrections */
    save_cfg();
    UNLOCK();
    return 0;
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
 * sa position quand la VRAIE telecommande l'actionne. Appele sous LOCK. */
static void track_shutter_position(const char *shex, uint8_t button) {
    for (int i = 0; i < s_nvolets; i++) {
        volet_t *v = &s_volets[i];
        bool mine = false;
        for (int j = 0; j < v->n_serials; j++) if (!strcmp(v->serials[j], shex)) { mine = true; break; }
        if (!mine) continue;
        /* Profalux = appui + stop : ▲/▼ lance le moteur vers la butee, STOP le fige.
         * On demarre le suivi au 1er appui (repetitions du burst ignorees), on fige au STOP. */
        if (v->stop_btn && button == v->stop_btn) {
            /* Toujours, meme si la zone est deja a l'arret : un suiveur plus lent qu'elle roule
             * encore quand elle a atteint sa butee estimee, et le STOP de la piece l'arrete aussi.
             * zone_follow ne fige que les suiveurs en mouvement : les repetitions sont sans effet. */
            zone_follow(v, 0);
            freeze(v);
        } else if (v->up_btn && button == v->up_btn) {
            if (!v->own_move && v->dir != +1) { track_move(v, +1); zone_follow(v, +1); }
        } else if (v->down_btn && button == v->down_btn) {
            if (!v->own_move && v->dir != -1) { track_move(v, -1); zone_follow(v, -1); }
        }
        /* v->own_move : notre propre echo (meme serial rejoue) -> ignore.
         * PAS de break : un meme serial (telecommande GENERALE) peut piloter plusieurs volets
         * -> on met a jour l'etat de TOUS les volets qui portent ce serial (sync HA correcte). */
    }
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
        int slot = s_rfhead;   /* emplacement -> topic MQTT recuperable frames/log/<slot> */
        rfrec_t *r = &s_rf[s_rfhead];
        time_t now = time(NULL);
        uint32_t t = (now > 1600000000) ? (uint32_t)now : 0;   /* epoch si SNTP synchro, sinon 0 */
        r->t = t; r->button = button; r->hop = hop; r->rssi = rssi;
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
    track_shutter_position(shex, button);   /* toujours (idempotent sur les repetitions) */
    UNLOCK();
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
    /* Type et profil par leur cle du catalogue : l'interface y lit libelles, boutons et reglages. */
    if (v->type[0])    cJSON_AddStringToObject(o, "type", v->type);
    if (v->profile[0]) cJSON_AddStringToObject(o, "profile", v->profile);
    if (v->virt) {   /* volet a telecommande virtuelle -> pas d'apprentissage */
        cJSON_AddBoolToObject(o, "virt", true);
        bool somfy = (volet_proto_t)v->proto == VOLET_PROTO_SOMFY_RTS;
        cJSON_AddStringToObject(o, "proto", somfy ? "somfy" : "profalux");
        char vhex[SH_SERIAL_LEN];
        /* Profalux : identite 0x067 sur 7 quartets. Somfy : adresse 24 bits sur 6 quartets. */
        snprintf(vhex, sizeof(vhex), somfy ? "0x%06X" : "0x%07X",
                 (unsigned)(somfy ? (v->virt_serial & SOMFY_RTS_ADDR_MAX) : v->virt_serial));
        cJSON_AddStringToObject(o, "virt_serial", vhex);
    }
    if (v->central) cJSON_AddBoolToObject(o, "central", true);
    if (out_of_band(v)) cJSON_AddBoolToObject(o, "out_of_band", true);   /* garde de bande : rien ne sera emis */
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
    if (cfg_device_is_replay(v)) {   /* meme si sa capture n'a pas pu etre relue : on la recapture en rejeu */
        cJSON_AddBoolToObject(o, "rejeu", true);
        cJSON *rc = cJSON_AddObjectToObject(o, "rejeu_cmds");
        cJSON *rj = v->rejeu ? cJSON_Parse(v->rejeu) : NULL;
        if (rj) {
            /* une cle par bouton de son pave (catalog_button_capture : `up` pour le portail d'avant, l'id d'un bouton
             * pulse) : l'interface juge chaque bouton capte par SA cle, pas seulement les trois commandes */
            const catalog_pad_t *pad = v->central ? NULL : cfg_device_pad(v);
            for (int i = 0; pad && i < pad->count; i++) {
                const char *key = catalog_button_capture(catalog_pad_button(pad, i));
                const char *s = key ? cJSON_GetStringValue(cJSON_GetObjectItem(rj, key)) : NULL;
                if (s && *s && !cJSON_GetObjectItem(rc, key)) cJSON_AddBoolToObject(rc, key, true);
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
    if (s_cfg_unsaved) cJSON_AddBoolToObject(root, "unsaved", true);   /* config non enregistree : voir save_cfg */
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

/* ── Profils de l'utilisateur (docs/PROFILES.md, section 5 ; issue #134, section 9) ──
 * Des profils DERIVES, ecrits par l'utilisateur, dans un fichier du SPIFFS : ils survivent a la mise a jour et ne
 * prennent rien a la NVS. Le lecteur du catalogue les controle champ par champ (catalog_load_user) ; ici s'ajoutent
 * ce qu'il ne sait pas : la bande de la carte, et les appareils qui les utilisent. Tout passe SOUS LOCK : le catalogue
 * est lu par l'emission et le suivi. */
#define PROFILE_KEY_TEST   "test"
#define TEST_KEY_STATUS    "status"
#define TEST_UNTESTED      "untested"
static char s_uprof_err[CATALOG_ERR_MAX];   /* raison du dernier refus, rendue a l'interface */

/* Vrai si la radio de la bande du profil (radio.band, heritee de sa base) couvre sa porteuse. Une autre radio de la
 * carte ne suffit pas : la capture et l'interface choisissent la radio par la bande du profil. */
static bool profile_in_its_band(const catalog_profile_t *p) {
    for (int r = 0; r < cc1101_radio_count(); r++) {
        const char *band = NULL;
        uint32_t lo = 0, hi = 0;
        if (cc1101_radio_info(r, &band, NULL, NULL, &lo, &hi, NULL, NULL) == 0 && band && !strcmp(band, p->band))
            return p->freq_khz >= lo && p->freq_khz <= hi;
    }
    return false;   /* la carte n'a pas de radio dans cette bande */
}
/* Profil utilisateur dont la porteuse sort de la radio de sa bande, NULL sinon. */
static const catalog_profile_t *user_profile_out_of_band(void) {
    for (int i = catalog_builtin_count(); ; i++) {
        const catalog_profile_t *p = catalog_profile_at(i);
        if (!p) return NULL;
        if (!profile_in_its_band(p)) return p;
    }
}
/* Au demarrage, avant la configuration (ses fiches les designent) : un profil que le lecteur refuse (sa base a
 * disparu a la mise a jour) est saute, et ses appareils gardent son nom (cfg_device_assign_profile). */
static void user_profiles_load(void) {
    char *js = user_profiles_read();
    char err[CATALOG_ERR_MAX];
    const int skipped = js ? catalog_load_user(js, false, err, sizeof err) : 0;
    if (skipped) ESP_LOGE(TAG, "profils utilisateur : %d refuse(s) au demarrage (%s)", skipped, err);
    const catalog_profile_t *oob = user_profile_out_of_band();
    if (oob) ESP_LOGE(TAG, "profil '%s' : porteuse %u kHz hors de la radio %s de la carte",
                      oob->id, (unsigned)oob->freq_khz, oob->band);
    free(js);
}
char *shutters_user_profiles_json(void) {
    LOCK(); char *js = user_profiles_read(); UNLOCK();
    return js;
}
/* Remplace la liste : controlee entiere (lecteur, puis bande), puis ecrite. Refusee, l'ancienne est remise. LOCK pris. */
/* Ecrit la nouvelle liste si le catalogue l'accepte. Des profils deja refuses (base retiree du firmware, sauvegarde
 * restauree) peuvent y rester : ils ne bloquent ni leur suppression, ni l'enregistrement des autres. La liste passe si
 * elle n'a pas plus de refus que l'ancienne, et si le profil enregistre (saved, NULL pour une suppression) se charge. */
static int user_profiles_replace(cJSON *list, const char *old, const char *saved) {
    char *js = cJSON_PrintUnformatted(list);
    if (!js) { snprintf(s_uprof_err, sizeof s_uprof_err, "plus de memoire"); return -1; }
    int rc = 0;
    char e[CATALOG_ERR_MAX];
    const int before = catalog_load_user(old, false, e, sizeof e);
    const int after = strlen(js) < USER_PROFILES_MAX ? catalog_load_user_focus(js, saved, s_uprof_err, sizeof s_uprof_err) : -1;
    const catalog_profile_t *p = saved ? catalog_profile(saved) : NULL;
    if (strlen(js) >= USER_PROFILES_MAX) { snprintf(s_uprof_err, sizeof s_uprof_err, "trop de profils (plafond %u o)", USER_PROFILES_MAX); rc = -1; }
    else if (after < 0 || after > before || (saved && !(p && p->user))) rc = -1;   /* la raison est dans s_uprof_err */
    /* Seul le profil enregistre : un autre, deja la (sauvegarde restauree), ne bloque ni une suppression ni un ajout. */
    else if (p && !profile_in_its_band(p)) {
        snprintf(s_uprof_err, sizeof s_uprof_err, "%u kHz : hors de la radio %s de cette carte (bande heritee de la base)",
                 (unsigned)p->freq_khz, p->band);
        rc = -1;
    }
    else if (!cfg_write_file(USER_PROFILES_FILE, js, strlen(js))) { snprintf(s_uprof_err, sizeof s_uprof_err, "ecriture impossible"); rc = -1; }
    if (rc) catalog_load_user(old, false, e, sizeof e);   /* la liste d'avant, telle qu'elle se chargeait */
    else s_uprof_err[0] = 0;                              /* un refus d'un autre profil, deja la, n'est pas le sien */
    free(js);
    return rc;
}
int shutters_user_profile_save(const char *profile_json, const char **why) {
    *why = s_uprof_err; s_uprof_err[0] = 0;
    cJSON *prof = profile_json ? cJSON_Parse(profile_json) : NULL;
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(prof, "id"));
    if (!cJSON_IsObject(prof) || !id) { cJSON_Delete(prof); snprintf(s_uprof_err, sizeof s_uprof_err, "profil illisible"); return -1; }
    /* Un profil ecrit ou modifie part « non teste », sauf s'il dit lui-meme qu'il l'est (docs/PROFILES.md, section 7). */
    if (!cJSON_GetObjectItemCaseSensitive(prof, PROFILE_KEY_TEST)) {
        cJSON *t = cJSON_AddObjectToObject(prof, PROFILE_KEY_TEST);
        if (t) cJSON_AddStringToObject(t, TEST_KEY_STATUS, TEST_UNTESTED);
    }
    LOCK();
    char *old = user_profiles_read();
    cJSON *list = old ? cJSON_Parse(old) : NULL;
    int rc = -1;
    if (!cJSON_IsArray(list)) snprintf(s_uprof_err, sizeof s_uprof_err, "liste des profils illisible");
    else {
        int at = -1, i = 0;
        const cJSON *e;
        cJSON_ArrayForEach(e, list) { if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(e, "id")) ?: "", id)) at = i; i++; }
        if (at >= 0) cJSON_ReplaceItemInArray(list, at, prof); else cJSON_AddItemToArray(list, prof);
        prof = NULL;   /* appartient a la liste */
        /* les boutons de CHAQUE appareil avant que le catalogue change : un profil qui derive de celui-ci change de
         * pave lui aussi. Apres, ceux qui ont disparu quittent Home Assistant. */
        static struct pulse_ids before[SH_MAX_VOLETS];
        for (int k = 0; k < s_nvolets; k++) buttons_snapshot(&s_volets[k], &before[k]);
        rc = user_profiles_replace(list, old, id);
        for (int k = 0; k < s_nvolets; k++) clear_dropped_buttons(&s_volets[k], &before[k]);
        /* il suit son profil ; un appareil d'un profil qui en derive se reannonce si ses boutons ont change (un nom seul
         * change sur un derive ne se voit pas ici : il suivra a sa prochaine annonce) */
        if (rc == 0) for (int k = 0; k < s_nvolets; k++) {
            struct pulse_ids now;
            buttons_snapshot(&s_volets[k], &now);
            if (!strcmp(s_volets[k].profile, id) || memcmp(&now, &before[k], sizeof now)) announce_one(&s_volets[k]);
        }
    }
    UNLOCK();
    pub_flush();
    if (rc == 0) ESP_LOGI(TAG, "profil utilisateur '%s' enregistre", id);   /* avant la liberation : id vit dans la liste */
    cJSON_Delete(prof); cJSON_Delete(list); free(old);
    return rc;
}
/* Supprime un profil utilisateur. Refuse s'il est utilise : par un appareil, ou par un profil qui en derive. */
int shutters_user_profile_delete(const char *id, const char **why) {
    *why = s_uprof_err; s_uprof_err[0] = 0;
    if (!id || !id[0]) { snprintf(s_uprof_err, sizeof s_uprof_err, "profil absent"); return -1; }
    LOCK();
    char *old = user_profiles_read();
    cJSON *list = old ? cJSON_Parse(old) : NULL;
    int rc = -1, at = -1, i = 0, users = 0;
    for (int k = 0; k < s_nvolets; k++) users += !strcmp(s_volets[k].profile, id);
    const cJSON *e;
    const char *child = NULL;
    cJSON_ArrayForEach(e, list) {
        if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(e, "id")) ?: "", id)) at = i;
        if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(e, "inherits")) ?: "", id)) child = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(e, "id"));
        i++;
    }
    if (at < 0) snprintf(s_uprof_err, sizeof s_uprof_err, "%s n'est pas un profil utilisateur", id);
    else if (users) snprintf(s_uprof_err, sizeof s_uprof_err, "utilise par %d appareil(s)", users);
    else if (child) snprintf(s_uprof_err, sizeof s_uprof_err, "le profil %s en derive", child);
    else { cJSON_DeleteItemFromArray(list, at); rc = user_profiles_replace(list, old, NULL); }
    UNLOCK();
    cJSON_Delete(list); free(old);
    if (rc == 0) ESP_LOGI(TAG, "profil utilisateur '%s' supprime", id);
    return rc;
}

/* ── Sauvegarde / restauration (telecommandes + noms + trames de reference + calibration) ── */
/* La sauvegarde entiere, SOUS LOCK : elle sert aussi de copie de retour avant une restauration (shutters_import_json). */
static char *export_locked(void) {
    /* Les horaires (sched_task.c), cle a part et seulement s'il y en a : sans programme, l'export reste identique a
     * l'octet. Faute de memoire pour eux, ou pour les ajouter, la sauvegarde echoue (NULL : build_with_retry la
     * refait, puis l'erreur remonte) au lieu de partir sans eux : restaurer ce fichier les perdrait. Leur verrou se
     * prend sous celui des volets, ordre permis (sched_task.c, s_mtx). */
    cJSON *h = NULL;
    if (sched_export(&h) != 0) return NULL;
    char *js = cfg_model_export(&s_model);
    /* + la table d'enrolement des volets virtuels (cle a part, ignoree par cfg_model_import) */
    cJSON *root = js ? cJSON_Parse(js) : NULL;
    if (!root) {
        if (!h) return js;   /* sans horaires a ajouter : comme avant */
        cJSON_Delete(h); free(js); return NULL;
    }
    free(js);
    cJSON_AddItemToObject(root, BACKUP_KEY_PFX_ENROL, pfx_enrol_export());
    /* + les profils de l'utilisateur : ses appareils les designent, ils se restaurent avec eux. La liste est la meme
     * vide : restaurer une sauvegarde qui n'en a aucun les retire, et « Revenir » rend ceux d'avant, sans en garder. */
    char *up = user_profiles_read();
    cJSON *ul = up ? cJSON_Parse(up) : NULL;
    free(up);
    if (cJSON_IsArray(ul)) cJSON_AddItemToObject(root, BACKUP_KEY_USER_PROFILES, ul); else cJSON_Delete(ul);
    if (h && !cJSON_AddItemToObject(root, BACKUP_KEY_SCHED, h)) { cJSON_Delete(h); cJSON_Delete(root); return NULL; }
    js = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return js;
}
char *shutters_export_json(void) {
    LOCK();
    char *js = export_locked();
    UNLOCK();
    return js;
}
/* Copie de la config d'avant la derniere restauration (Systeme > Sauvegarde, "Revenir"). */
#define PREV_CFG_FILE SPIFFS_BASE "/config-avant.json"
#define PREV_CFG_MAX  CFG_BACKUP_MAX   /* meme plafond que la restauration : la copie s'y relit */

int shutters_import_json(const char *js, const char **err) {
    *err = "format";
    cJSON *root = js ? cJSON_Parse(js) : NULL;
    /* Une sauvegarde, et rien d'autre : l'export des trames (meme onglet), {} ou []
     * passaient, et remettaient toute la config a zero avant de n'importer rien. */
    if (!cfg_model_is_backup(root)) { cJSON_Delete(root); return -1; }
    /* Les horaires (sched_task.c) d'abord : illisibles, toute la restauration est refusee AVANT de
     * rien changer, plutot qu'une config restauree sans ses horaires. */
    char sched_err[96] = "";
    if (sched_backup_check(cJSON_GetObjectItem(root, BACKUP_KEY_SCHED), sched_err, sizeof(sched_err)) != 0) {
        cJSON_Delete(root);
        *err = "horaires"; return -1;
    }
    LOCK();
    /* Copie de la config courante, pour pouvoir revenir en arriere. Sans copie, on ne
     * remplace pas une config qui a des volets ; sans volet, il n'y a rien a perdre. */
    char *prev = export_locked();
    const bool copied = prev && cfg_write_file(PREV_CFG_FILE, prev, strlen(prev));
    free(prev);
    if (!copied && s_nvolets > 0) {
        UNLOCK(); cJSON_Delete(root);
        ESP_LOGE(TAG, "restauration annulee : copie de la config actuelle impossible");
        *err = "copie"; return -1;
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
    /* Les profils de l'utilisateur AVANT les fiches, qui les designent. Une sauvegarde sans eux (d'avant les profils
     * utilisateur) garde ceux du boitier ; un profil que ce firmware refuse est saute, comme au demarrage. */
    const cJSON *ul = cJSON_GetObjectItem(root, BACKUP_KEY_USER_PROFILES);
    if (cJSON_IsArray(ul)) {
        char *uj = cJSON_PrintUnformatted(ul);
        char uerr[CATALOG_ERR_MAX];
        if (uj && strlen(uj) < USER_PROFILES_MAX && cfg_write_file(USER_PROFILES_FILE, uj, strlen(uj))) {
            const int skipped = catalog_load_user(uj, false, uerr, sizeof uerr);
            if (skipped) ESP_LOGE(TAG, "restauration : %d profil(s) utilisateur refuse(s) (%s)", skipped, uerr);
        } else ESP_LOGE(TAG, "restauration : profils utilisateur non ecrits, ceux du boitier restent");
        free(uj);
    }
    cfg_model_import(&s_model, root);
    warn_out_of_band();   /* une sauvegarde peut porter une porteuse hors bande : gardee, jamais emise */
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
    pfx_enrol_import(cJSON_GetObjectItem(root, BACKUP_KEY_PFX_ENROL));
    /* Absente : horaires actuels gardes. Un echec d'ecriture compte comme celui de la config. */
    esp_err_t sched_saved = sched_import(cJSON_GetObjectItem(root, BACKUP_KEY_SCHED));
    for (int i = 0; i < s_nvolets; i++) if (is_pfx_virt(&s_volets[i])) pfx_enrol_unconfirm(s_volets[i].virt_serial);
    /* L'echec d'ecriture remonte a l'UI : une restauration repondait "ok" meme
     * quand la NVS pleine l'empechait de survivre au redemarrage. */
    esp_err_t saved = save_cfg();
    for (int i = 0; i < s_nvolets; i++) announce_one(&s_volets[i]);   /* re-publie les covers HA restaures */
    update_listening();
    UNLOCK();
    pub_flush();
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
    int rc = shutters_import_json(js, err);
    free(js);
    return rc;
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
    const esp_app_desc_t *d = esp_app_get_description();
    switch (ha_install_decide(d ? d->version : NULL, ota_latest_version(), ota_latest_url(), ota_busy())) {
    case HA_INSTALL_NOW:
        ESP_LOGW(TAG, "HA -> installer MAJ %s : %s", ota_latest_version(), ota_latest_url());
        /* « en cours » des le clic : la poignee de main TLS du telechargement prend ~8 s (ATOM) */
        s_upd_pct = 0;
        LOCK(); publish_update_state(); UNLOCK();
        pub_flush();
        if (!ota_pull_async(ota_latest_url())) {
            ESP_LOGE(TAG, "HA -> installation non lancee (memoire)");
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

void shutters_mqtt_announce(const char *device) {
    LOCK();
    strlcpy(s_device, (device && *device) ? device : "op", sizeof(s_device));
    s_mqtt_ready = true;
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
    /* NB : plus de flush en masse du ring ici. Les frames/log/<slot> sont QoS1 RETAINED
     * (le broker les garde deja) + persistees en SPIFFS ; re-pousser tout le ring (jusqu'a
     * 1000 QoS1) SOUS LOCK dans la tache MQTT tenait le LOCK trop longtemps -> httpd/commandes
     * figes ("plante"). Les nouvelles trames sont publiees en direct par shutters_on_rx. */
    ESP_LOGI(TAG, "HA discovery publiee pour %d cover(s), device=%s", s_nvolets, s_device);
}

/* Connexion cloud (re)etablie : le portail n'a rien vu de ce qui s'est passe avant, et un appareil
 * qui ne bouge pas ne republie rien. On republie description et etat de chaque appareil. */
void shutters_cloud_resync(void) { s_resync_pending = true; bulk_spawn(); }   /* -> resync_all, dans sh_bulk */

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
 * la pile vraiment utilisee. */
#define BULK_STACK 3072
static TaskHandle_t s_bulk_task = NULL;   /* non NULL = la tache tourne ou va tourner */
static portMUX_TYPE s_bulk_mux = portMUX_INITIALIZER_UNLOCKED;

static void bulk_task(void *arg) {
    (void)arg;
    for (;;) {
        if (s_announce_pending) { s_announce_pending = false; announce_all(); }
        if (s_resync_pending)   { s_resync_pending = false; resync_all(); }
        if (s_sched_pending)    { s_sched_pending = false; publish_sched(true, false); }   /* horaires changes */
        /* fin decidee sous la meme section que la creation : une demande posee entre-temps
         * trouve soit cette tache encore la (elle boucle), soit la place libre (nouvelle tache) */
        taskENTER_CRITICAL(&s_bulk_mux);
        bool more = s_announce_pending || s_resync_pending || s_sched_pending;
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
    if (!s_announce_pending && !s_resync_pending && !s_sched_pending) return;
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
            if (s_volets[i].virt && s_volets[i].virt_serial == serial) {
                uint16_t keep = vc_keep(rx, s_volets[i].virt_counter);
                if (keep != s_volets[i].virt_counter) { s_volets[i].virt_counter = keep; save_cfg(); }
                break;
            }
        UNLOCK();
        return;
    }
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
    /* Un appui sur un bouton pulse (entite button de HA) : le message est l'id du bouton */
    if (!strcmp(sub, TOPIC_PULSE)) {
        char button[CATALOG_BUTTON_ID_MAX];
        if (len <= 0 || len >= (int)sizeof button) { ESP_LOGW(TAG, "pulse '%s' : bouton de taille %d refuse", id, len); return; }
        memcpy(button, data, (size_t)len); button[len] = 0;
        if (shutters_pulse(id, button) != 0) ESP_LOGW(TAG, "pulse '%s' : bouton %s refuse", id, button);
        return;
    }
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
        shutters_cmd_synced(id, CMD_POS, 100 - atoi(payload));   /* HA envoie le % d'ouverture -> on convertit en fermeture */
    }
}

/* L'ecoute radio est necessaire pour DEUX raisons independantes :
 *  - suivre la position via une vraie telecommande  -> des qu'au moins un volet est appris,
 *  - collecter le dataset slide                      -> si l'option "capture" est ON.
 * On ecoute donc si l'une OU l'autre est vraie. */
static void update_listening(void) {
    /* Ecoute permanente = uniquement si l'option est activee. Evite la saturation
     * (boucle RMT sur le bruit OOK) en usage normal. L'apprentissage et le rejeu
     * n'en dependent pas ; seuls le RF debug live, le suivi de position via la vraie
     * telecommande et le dataset MQTT necessitent cette ecoute. */
    radio_set_listening(s_log_frames);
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

/* Dispatch d'une trame recue par la tache radio -> sync position + frame-log. */
static void on_air(const char *bits, uint32_t serial, uint8_t button, uint32_t hop, int8_t rssi) {
    shutters_on_rx(bits, serial, button, rssi, hop);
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
        if (!r->serial[0] || ring_contains(r->serial, r->hop)) continue;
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
    user_profiles_load();   /* avant la config : ses fiches designent ces profils */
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
    radio_start(on_air);   /* tache radio prete (arbitre TX) */
    update_listening();    /* ecoute si des volets sont deja appris (suivi position) ou si capture ON */
    ESP_LOGI(TAG, "init : %d volets, %d telecommandes, ecoute permanente=%s", s_nvolets, s_nremotes, s_log_frames ? "ON" : "OFF");
}
