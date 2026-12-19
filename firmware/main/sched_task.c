/* sched_task : voir sched_task.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "sched_task.h"
#include "sched.h"
#include "sched_text.h"
#include "json_out.h"
#include "shutters.h"
#include "bootloader_random.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_random.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

_Static_assert(SCHED_TARGET_LEN == SH_ID_LEN, "sched.h : SCHED_TARGET_LEN doit valoir SH_ID_LEN");

static const char *TAG = "horaires";
/* sched_action_t -> commande de shutters_cmd_synced, valeur du champ « action » de l'API. */
static const char *const ACTION_CMD[SCHED_ACTION_COUNT] = {
    [SCHED_UP] = "up", [SCHED_DOWN] = "down", [SCHED_STOP] = "stop", [SCHED_POS] = "pos" };
#define TIME_SYNCED_MIN 1600000000   /* en dessous : heure pas encore synchronisee (SNTP) */
/* Cles NVS (espace cfg). Les horaires y sont en binaire (sched_pack) ; NVS_KEY_JSON est la chaine JSON des
 * versions de developpement, relue une fois au demarrage puis effacee. */
#define NVS_KEY      "sched_bin"
#define NVS_KEY_JSON "sched"
#define NVS_KEY_SEED "sched_seed"   /* graine de la simulation de presence (sched_seed_t, blob de SCHED_SEED_LEN o) */

/* Verrou des horaires. Ordre : on ne prend JAMAIS le verrou des volets en le tenant
 * (shutters_target_kind, shutters_cmd_synced hors verrou), car la restauration appelle sched_import
 * en tenant celui des volets : l'ordre inverse les bloquerait l'un l'autre. */
static SemaphoreHandle_t s_mtx;
/* Verrou des ECRIVAINS (API, MQTT local et cloud, restauration) : lire l'etat, le modifier, l'ecrire et l'appliquer
 * forment une seule operation. Sans lui, une commande ciblee qui copie la liste, puis une autre qui change un
 * programme, puis la premiere qui enregistre sa copie, effacait le changement de la seconde (revue Codex de #171).
 * Ordre : il peut etre pris SOUS le verrou des volets (la restauration), donc on ne prend JAMAIS celui des volets en
 * le tenant : les controles de cible (shutters_target_kind) se font avant. Il englobe s_mtx, jamais l'inverse. */
static SemaphoreHandle_t s_wr;
static void writer_take(void) { if (s_wr) xSemaphoreTake(s_wr, portMAX_DELAY); }
static void writer_give(void) { if (s_wr) xSemaphoreGive(s_wr); }
static sched_prog_t s_progs[SCHED_MAX];
static int s_n;
static sched_opts_t s_opts = { false, SCHED_JITTER_DEF };
/* Generation de la liste (SCHED_JSON_GENERATION, sched.h) : tiree au demarrage, avancee par apply(), sous s_mtx. Ne
 * change que sous le verrou des ecrivains aussi (apply n'est appele que par eux) : qui le tient la lit stable. */
static uint32_t s_gen;
/* Graine de la simulation de presence (sched_seed_t, sched.h) : propre au boitier et secrete. Ecrite une seule fois,
 * par load_seed() au debut de sched_start(), avant la tache, le serveur web et MQTT ; ensuite seulement lue. */
static sched_seed_t s_seed;

/* Jour de la derniere execution, par programme. En RTC_NOINIT : survit a un redemarrage voulu
 * comme a un plantage, donc pas de double ordre si le boitier redemarre juste apres un programme
 * (le rattrapage le relancerait). Perdu a la coupure de courant : sans importance. */
#define LAST_MAGIC 0x48525331u   /* "HRS1" */
static RTC_NOINIT_ATTR uint32_t s_last_magic;
static RTC_NOINIT_ATTR uint32_t s_last[SCHED_MAX];

/* Prevenu apres chaque changement applique (API, MQTT, restauration) : HA et le portail republient l'etat. */
static sched_change_cb_t s_on_change;
void sched_set_change_cb(sched_change_cb_t cb) { s_on_change = cb; }
static void changed(void) { if (s_on_change) s_on_change(); }

static bool now_local(uint32_t *day, int *wday, int *minute) {
    time_t now = time(NULL);
    if (now < TIME_SYNCED_MIN) return false;
    struct tm t; localtime_r(&now, &t);
    *day = sched_day(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    *wday = (t.tm_wday + 6) % 7;          /* 0 = lundi */
    *minute = t.tm_hour * 60 + t.tm_min;
    return true;
}

/* ── JSON : le meme format dans l'API et dans l'export ──
 * {"presence":false,"ecart":20,"programmes":[{"actif":true,"jours":31,"heure":"07:30",
 *   "cible":"Volet bureau","action":"down","position":0,"varier":true}]}  (jours : bit 0 = lundi)
 * Chaque ajout est controle : sans memoire, NULL plutot qu'un document incomplet (un programme ou un champ en
 * moins), qui partirait pour entier dans une sauvegarde ou vers l'interface. */
static cJSON *to_json(const sched_prog_t *progs, int n, const sched_opts_t *o) {
    cJSON *root = cJSON_CreateObject(), *arr = NULL;
    bool ok = root && cJSON_AddBoolToObject(root, "presence", o->presence) && cJSON_AddNumberToObject(root, "ecart", o->jitter)
              && (arr = cJSON_AddArrayToObject(root, "programmes"));
    for (int i = 0; ok && i < n; i++) {
        const sched_prog_t *p = &progs[i];
        char h[6]; sched_hhmm(p->minute, h);
        cJSON *e = cJSON_CreateObject();
        if (!e || !cJSON_AddItemToArray(arr, e)) { cJSON_Delete(e); ok = false; break; }   /* e appartient a root ensuite */
        ok = cJSON_AddBoolToObject(e, "actif", p->on) && cJSON_AddNumberToObject(e, "jours", p->days)
             && cJSON_AddStringToObject(e, "heure", h) && cJSON_AddStringToObject(e, "cible", p->target)
             && cJSON_AddStringToObject(e, "action", ACTION_CMD[p->action]) && cJSON_AddNumberToObject(e, "position", p->value)
             && cJSON_AddBoolToObject(e, "varier", p->vary);
    }
    if (!ok) { cJSON_Delete(root); return NULL; }
    return root;
}

/* Un champ booleen obligatoire : vrai s'il est present et booleen (*out recoit sa valeur). L'API remplace tout : un
 * champ absent ou mal type (1, "oui") est refuse, jamais remplace en silence par une valeur par defaut. */
static bool bool_field(const cJSON *o, const char *key, bool *out) {
    const cJSON *v = cJSON_GetObjectItem(o, key);
    *out = cJSON_IsTrue(v);
    return cJSON_IsBool(v);
}

/* Lit un document horaires. check_targets : verifier que chaque cible existe (saisie) ; a la
 * restauration et au demarrage, les volets peuvent ne pas etre encore la : on garde tout. */
static int parse(const cJSON *root, sched_prog_t *progs, int *n, sched_opts_t *o, bool check_targets,
                 char *err, size_t errlen) {
    if (!cJSON_IsObject(root)) { snprintf(err, errlen, "format"); return -1; }
    /* Le document remplace TOUT : chaque champ est obligatoire. Un corps partiel (sans la liste, ou sans l'ecart)
     * effacerait sinon les programmes ou remettrait l'ecart par defaut, sans le dire. */
    if (!bool_field(root, "presence", &o->presence)) { snprintf(err, errlen, "presence absente ou invalide"); return -1; }
    /* Les nombres sont bornes AVANT d'etre convertis (sched_int_in), et rien n'est ramene en
     * silence dans les bornes : une valeur hors bornes est refusee, avec la raison. */
    const cJSON *jit = cJSON_GetObjectItem(root, "ecart");
    int j = SCHED_JITTER_DEF;
    if (!(cJSON_IsNumber(jit) && sched_int_in(jit->valuedouble, SCHED_JITTER_MIN, SCHED_JITTER_MAX, &j))) {
        snprintf(err, errlen, "écart de présence absent ou hors de %d à %d min", SCHED_JITTER_MIN, SCHED_JITTER_MAX);
        return -1;
    }
    o->jitter = (uint8_t)j;
    const cJSON *arr = cJSON_GetObjectItem(root, "programmes");
    int k = 0;
    if (!cJSON_IsArray(arr)) { snprintf(err, errlen, "liste des programmes absente"); return -1; }
    if (cJSON_GetArraySize(arr) > SCHED_MAX) { snprintf(err, errlen, "%d programmes au plus", SCHED_MAX); return -1; }
    const cJSON *e;
    cJSON_ArrayForEach(e, arr) {
        sched_prog_t *p = &progs[k];
        memset(p, 0, sizeof(*p));
        if (!cJSON_IsObject(e)) { snprintf(err, errlen, "programme %d : format", k + 1); return -1; }
        if (!bool_field(e, "actif", &p->on) || !bool_field(e, "varier", &p->vary)) {
            snprintf(err, errlen, "programme %d : actif ou varier absent ou invalide", k + 1); return -1;
        }
        const cJSON *days = cJSON_GetObjectItem(e, "jours");
        int d = 0;
        if (!(cJSON_IsNumber(days) && sched_int_in(days->valuedouble, 0, SCHED_ALL_DAYS, &d))) {
            snprintf(err, errlen, "programme %d : jours invalides", k + 1); return -1;
        }
        p->days = (uint8_t)d;
        int hh = -1, mm = -1, used = 0;
        const char *time_str = cJSON_GetStringValue(cJSON_GetObjectItem(e, "heure"));
        if (!time_str || sscanf(time_str, "%2d:%2d%n", &hh, &mm, &used) != 2 || time_str[used]
            || hh < 0 || hh > 23 || mm < 0 || mm > 59) {
            snprintf(err, errlen, "programme %d : heure invalide", k + 1); return -1;
        }
        p->minute = (uint16_t)(hh * 60 + mm);
        const char *c = cJSON_GetStringValue(cJSON_GetObjectItem(e, "cible"));
        if (!c || strlen(c) >= sizeof(p->target)) { snprintf(err, errlen, "programme %d : cible invalide", k + 1); return -1; }
        strcpy(p->target, c);
        const char *a = cJSON_GetStringValue(cJSON_GetObjectItem(e, "action"));
        p->action = SCHED_ACTION_COUNT;   /* inconnue : refusee par sched_check */
        for (int i = 0; a && i < SCHED_ACTION_COUNT; i++) if (!strcmp(a, ACTION_CMD[i])) p->action = (uint8_t)i;
        /* La position : obligatoire et bornee pour l'action position (absente, elle partirait a 0 %, grand ouvert) ;
         * ailleurs elle ne sert pas, et une valeur hors bornes compte pour 0. */
        const cJSON *pos = cJSON_GetObjectItem(e, "position");
        int v = 0;
        if (!(cJSON_IsNumber(pos) && sched_int_in(pos->valuedouble, 0, SCHED_POS_MAX, &v))) {
            if (p->action == SCHED_POS) {
                snprintf(err, errlen, "programme %d : position absente ou hors de 0 à %d %%", k + 1, SCHED_POS_MAX); return -1;
            }
            v = 0;
        }
        p->value = (uint8_t)v;
        const char *why = sched_check(p, check_targets ? shutters_target_kind(p->target) : SCHED_TARGET_SHUTTER);
        if (why) { snprintf(err, errlen, "programme %d : %s", k + 1, why); return -1; }
        k++;
    }
    *n = k;
    return 0;
}

/* Efface une cle, absente comprise. */
static esp_err_t erase_key(nvs_handle_t h, const char *key) {
    esp_err_t e = nvs_erase_key(h, key);
    return e == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : e;
}
/* Ecrit les horaires en NVS, en binaire (sched_pack, 500 o au plus) : une chaine JSON (environ 2 Ko pour 16
 * programmes) devait tenir dans une seule page de la NVS, un blob peut s'etendre sur plusieurs. Rend l'erreur,
 * pour que rien ne soit applique sans etre ecrit : un horaire actif en memoire mais perdu au redemarrage
 * tromperait l'utilisateur (meme regle que la restauration). */
static esp_err_t save_nvs(const sched_prog_t *progs, int n, const sched_opts_t *o) {
    nvs_handle_t h;
    esp_err_t e = nvs_open("cfg", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        if (n == 0 && !o->presence && o->jitter == SCHED_JITTER_DEF) {
            e = erase_key(h, NVS_KEY);   /* rien a garder : la NVS reste comme avant */
        } else {
            uint8_t *buf = malloc(SCHED_PACK_MAX);   /* sur le tas : il ne sert qu'un instant */
            size_t len = buf ? sched_pack(progs, n, o, buf, SCHED_PACK_MAX) : 0;
            e = len ? nvs_set_blob(h, NVS_KEY, buf, len) : ESP_ERR_NO_MEM;
            free(buf);
        }
        if (e == ESP_OK) e = erase_key(h, NVS_KEY_JSON);   /* l'ancienne chaine, s'il en reste une */
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (e != ESP_OK) ESP_LOGE(TAG, "enregistrement NVS : %s", esp_err_to_name(e));
    return e;
}

/* Remplace les horaires en memoire. Les jours de derniere execution viennent de sched_carry_last : chaque
 * programme inchange garde le sien (reenregistrer ne le relance pas), un programme dont l'heure du jour est deja
 * passee est note « fait aujourd'hui » (enregistrer a 07:31 un programme de 07:30 ne le lance pas). */
static void apply(const sched_prog_t *progs, int n, const sched_opts_t *o) {
    uint32_t day = 0; int wday = 0, minute = 0;
    bool synced = now_local(&day, &wday, &minute);
    uint32_t last[SCHED_MAX];
    for (int i = 0; i < SCHED_MAX; i++) last[i] = SCHED_NEVER;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    sched_carry_last(progs, n, s_progs, s_last, s_n, synced, day, minute, o, &s_seed, last);
    memcpy(s_progs, progs, (size_t)n * sizeof(*progs));
    memcpy(s_last, last, sizeof(last));
    s_n = n; s_opts = *o;
    s_gen++;   /* un changement accepte : toute liste lue avant lui est perimee */
    xSemaphoreGive(s_mtx);
}

static void task(void *arg) {
    (void)arg;
    for (;;) {
        uint32_t day; int wday, minute;
        if (now_local(&day, &wday, &minute)) {
            for (int i = 0; i < SCHED_MAX; i++) {
                sched_prog_t p = { 0 }; int at = 0; bool go = false; uint32_t prev = SCHED_NEVER;
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                if (i < s_n && sched_due(&s_progs[i], i, day, wday, minute, &s_opts, &s_seed, s_last[i])) {
                    prev = s_last[i];
                    s_last[i] = day; p = s_progs[i]; at = sched_minute_for(&p, i, day, &s_opts, &s_seed); go = true;
                }
                xSemaphoreGive(s_mtx);
                if (!go) continue;
                /* La cible a pu changer depuis l'enregistrement (portail ajoute a une centrale) : on
                 * recontrole. Hors de tout verrou des horaires, comme l'ordre qui suit. */
                const char *why = sched_check(&p, shutters_target_kind(p.target));
                if (why) { ESP_LOGW(TAG, "horaire %d : %s, rien execute", i + 1, why); continue; }
                /* Le meme chemin que l'interface et HA (verrou d'emission partage entre cartes). */
                int rc = shutters_cmd_synced(p.target, ACTION_CMD[p.action], p.value);
                if (rc == SH_CMD_BUSY) {
                    /* Radio de ce volet occupee : nouvel essai dans 5 s, dans le rattrapage de
                     * SCHED_CATCHUP minutes, si le programme n'a pas change entre-temps. */
                    xSemaphoreTake(s_mtx, portMAX_DELAY);
                    if (i < s_n && s_last[i] == day && sched_same_program(&s_progs[i], &p)) s_last[i] = prev;
                    xSemaphoreGive(s_mtx);
                    ESP_LOGW(TAG, "horaire %d : %s occupe, nouvel essai", i + 1, p.target);
                    continue;
                }
                char h[6]; sched_hhmm(at, h);
                char extra[24] = "";
                if (p.action == SCHED_POS) snprintf(extra, sizeof(extra), " %d %%", p.value);
                if (rc == 0) ESP_LOGI(TAG, "horaire %d : %s %s%s a %s%s", i + 1, p.target, SCHED_ACTION_TXT[p.action], extra, h,
                                      at != p.minute ? " (simulation de presence)" : "");
                else ESP_LOGW(TAG, "horaire %d : '%s' a refuse l'ordre (%d), rien execute", i + 1, p.target, rc);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

/* Charge la graine de la simulation de presence (s_seed), ou en tire une neuve si elle est absente ou illisible
 * (taille fausse, lecture en erreur) : jamais une graine nulle ni commune a tous les boitiers. */
static void load_seed(void) {
    nvs_handle_t h;
    size_t sz = sizeof(s_seed.bytes);
    if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
        bool ok = nvs_get_blob(h, NVS_KEY_SEED, s_seed.bytes, &sz) == ESP_OK && sz == sizeof(s_seed.bytes);
        nvs_close(h);
        if (ok) return;
    }
    /* Les horaires demarrent avant le Wi-Fi (main.c), et sans radio allumee le generateur materiel n'est que
     * pseudo-aleatoire (doc ESP-IDF, « Random Number Generation ») : sa source d'entropie interne (bruit de la
     * reference de l'ADC, sans aucune broche) est allumee le temps du tirage, puis coupee avant que le Wi-Fi, l'ADC
     * ou l'I2S ne servent. */
    bootloader_random_enable();
    esp_fill_random(s_seed.bytes, sizeof(s_seed.bytes));
    bootloader_random_disable();
    esp_err_t e = nvs_open("cfg", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, NVS_KEY_SEED, s_seed.bytes, sizeof(s_seed.bytes));
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    /* Non enregistree, elle sert quand meme jusqu'au prochain demarrage, plutot qu'une graine nulle. Sa valeur n'est
     * jamais journalisee. */
    if (e != ESP_OK) ESP_LOGE(TAG, "graine de presence non enregistree (%s) : une autre sera tiree au prochain demarrage", esp_err_to_name(e));
    else ESP_LOGI(TAG, "graine de presence tiree et enregistree");
}

void sched_start(void) {
    s_mtx = xSemaphoreCreateMutex();
    s_wr = xSemaphoreCreateMutex();
    /* Sans verrous, rien ne tient (API, MQTT, sauvegarde, tache) : arret net et journalise ici, plutot qu'un
     * plantage plus tard sur un verrou nul. Au demarrage, la memoire ne manque pas en temps normal. */
    configASSERT(s_mtx);
    configASSERT(s_wr);
    load_seed();   /* avant la tache et avant toute heure du jour calculee (API, MQTT) */
    s_gen = esp_random();   /* pas zero : voir SCHED_JSON_GENERATION (sched.h) */
    if (s_last_magic != LAST_MAGIC) {
        for (int i = 0; i < SCHED_MAX; i++) s_last[i] = SCHED_NEVER;
        s_last_magic = LAST_MAGIC;
    }
    /* Chaque echec est journalise : des horaires enregistres mais pas charges ne doivent pas passer pour une liste vide. */
    sched_prog_t *tmp = malloc(SCHED_MAX * sizeof(*tmp));
    if (!tmp) ESP_LOGE(TAG, "memoire insuffisante au demarrage : horaires enregistres NON charges (gardes en NVS)");
    int n = 0; sched_opts_t o = s_opts;
    bool loaded = false, from_json = false;
    nvs_handle_t h; size_t sz = 0;
    if (tmp && nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, NVS_KEY, NULL, &sz) == ESP_OK) {
            uint8_t *buf = sz <= SCHED_PACK_MAX ? malloc(sz) : NULL;
            if (sz <= SCHED_PACK_MAX && !buf) {
                ESP_LOGE(TAG, "memoire insuffisante au demarrage : horaires enregistres NON charges (gardes en NVS)");
            } else {
                loaded = buf && nvs_get_blob(h, NVS_KEY, buf, &sz) == ESP_OK && sched_unpack(buf, sz, tmp, &n, &o) == 0;
                if (!loaded) ESP_LOGE(TAG, "horaires illisibles en NVS (%u o) : ignores", (unsigned)sz);
            }
            free(buf);
        } else if (nvs_get_str(h, NVS_KEY_JSON, NULL, &sz) == ESP_OK && sz > 1) {
            /* Versions de developpement : la liste en JSON texte, relue ici puis reecrite en binaire. */
            char *js = malloc(sz); char err[96] = "memoire insuffisante";
            cJSON *root = js && nvs_get_str(h, NVS_KEY_JSON, js, &sz) == ESP_OK ? cJSON_Parse(js) : NULL;
            loaded = from_json = js && parse(root, tmp, &n, &o, false, err, sizeof(err)) == 0;
            if (!loaded) ESP_LOGE(TAG, "horaires illisibles en NVS (%s) : ignores", err);
            cJSON_Delete(root);
            free(js);
        }
        nvs_close(h);
    }
    if (loaded) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        memcpy(s_progs, tmp, (size_t)n * sizeof(*tmp)); s_n = n; s_opts = o;
        xSemaphoreGive(s_mtx);   /* s_last garde ce qui a deja tourne (RTC) */
        ESP_LOGI(TAG, "%d programme(s), simulation de presence %s", n, o.presence ? "ACTIVE" : "inactive");
        if (from_json && save_nvs(tmp, n, &o) == ESP_OK) ESP_LOGI(TAG, "horaires reecrits en binaire");
    }
    free(tmp);
    if (xTaskCreate(task, "horaires", 6144, NULL, 4, NULL) != pdPASS)
        ESP_LOGE(TAG, "tache des horaires NON lancee (memoire insuffisante) : aucun programme ne partira");
}

const char *sched_action_word(int action) { return action >= 0 && action < SCHED_ACTION_COUNT ? ACTION_CMD[action] : NULL; }

/* L'ordre des champs est celui que produisait l'arbre cJSON (to_json, puis les ajouts de l'etat) : le texte est le
 * meme a l'octet, ce que firmware/test/sched-list verifie contre l'ancienne fabrication. */
size_t sched_status_write(const sched_status_t *s, char *buf, size_t cap) {
    json_out_t j;
    json_out_init(&j, buf, cap);
    json_out_obj_begin(&j, NULL);
    json_out_bool(&j, "presence", s->opts.presence);
    json_out_int(&j, "ecart", s->opts.jitter);
    json_out_arr_begin(&j, "programmes");
    for (int i = 0; i < s->n; i++) {
        const sched_prog_t *p = &s->progs[i];
        char h[6]; sched_hhmm(p->minute, h);
        json_out_obj_begin(&j, NULL);
        json_out_bool(&j, "actif", p->on);
        json_out_int(&j, "jours", p->days);
        json_out_str(&j, "heure", h);
        json_out_str(&j, "cible", p->target);
        json_out_str(&j, "action", sched_action_word(p->action));
        json_out_int(&j, "position", p->value);
        json_out_bool(&j, "varier", p->vary);
        json_out_int(&j, "cible_type", s->kinds[i]);
        if (s->synced && (p->days & (1u << s->wday))) {
            sched_hhmm(sched_minute_for(p, i, s->day, &s->opts, &s->seed), h);
            json_out_str(&j, "aujourdhui", h);
            json_out_bool(&j, "fait", s->last[i] == s->day);
        }
        json_out_obj_end(&j);
    }
    json_out_arr_end(&j);
    json_out_bool(&j, "synchro", s->synced);
    /* Les bornes du boitier : l'interface les lit au lieu de les recopier. */
    json_out_obj_begin(&j, "limites");
    json_out_int(&j, "programmes", SCHED_MAX);
    json_out_int(&j, "ecart_min", SCHED_JITTER_MIN);
    json_out_int(&j, "ecart_max", SCHED_JITTER_MAX);
    json_out_int(&j, "position_max", SCHED_POS_MAX);
    json_out_obj_end(&j);
    if (s->synced) {
        char h[6], now[16]; sched_hhmm(s->minute, h);
        snprintf(now, sizeof(now), "%s %s", SCHED_DAY_TXT[s->wday], h);
        json_out_str(&j, "maintenant", now);
        int d = 0, at = 0;
        int i = sched_next(s->progs, s->n, s->day, s->wday, s->minute, &s->opts, &s->seed, s->last, &d, &at);
        if (i >= 0) {
            sched_hhmm(at, h);
            json_out_obj_begin(&j, "prochain");
            json_out_int(&j, "programme", i + 1);
            json_out_int(&j, "dans_jours", d);
            json_out_str(&j, "jour", SCHED_DAY_TXT[(s->wday + d) % 7]);
            json_out_str(&j, "heure", h);
            json_out_obj_end(&j);
        }
    }
    json_out_int(&j, SCHED_JSON_GENERATION, s->generation);
    json_out_obj_end(&j);
    return json_out_end(&j);
}

/* Copie de travail de sched_status_json, sur le tas : elle ne sert qu'un instant. */
typedef struct {
    sched_prog_t        progs[SCHED_MAX];
    uint32_t            last[SCHED_MAX];
    sched_target_kind_t kinds[SCHED_MAX];
} status_work_t;

char *sched_status_json(void) {
    status_work_t *w = malloc(sizeof(*w));
    if (!w) return NULL;
    sched_status_t s = { .progs = w->progs, .last = w->last, .kinds = w->kinds };
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s.n = s_n; s.opts = s_opts; s.seed = s_seed; s.generation = s_gen;
    memcpy(w->progs, s_progs, sizeof(w->progs)); memcpy(w->last, s_last, sizeof(w->last));
    xSemaphoreGive(s_mtx);
    for (int i = 0; i < s.n; i++) w->kinds[i] = shutters_target_kind(w->progs[i].target);   /* hors du verrou des horaires */
    s.synced = now_local(&s.day, &s.wday, &s.minute);
    /* Deux passes : la longueur, puis le texte dans un tampon a sa juste taille. Plus d'arbre cJSON (environ 14 Ko
     * pour 16 programmes), ni de tampon de SCHED_STATUS_JSON_MAX rendu ensuite : le plus grand bloc demande est le
     * texte lui-meme. Un texte plus long que SCHED_STATUS_JSON_MAX est refuse au lieu de partir sur sched/list sans
     * entrer dans les files d'emission (voir shutters.c). */
    size_t len = sched_status_write(&s, NULL, 0);
    char *js = NULL;
    if (len == JSON_OUT_BAD || len > SCHED_STATUS_JSON_MAX) {
        ESP_LOGE(TAG, "liste des horaires plus longue que SCHED_STATUS_JSON_MAX (%d o) : non rendue", SCHED_STATUS_JSON_MAX);
    } else if ((js = malloc(len + 1)) && sched_status_write(&s, js, len + 1) != len) {
        free(js); js = NULL;   /* les horaires sont copies : la seconde passe ecrit le meme texte, sinon rien */
    }
    free(w);
    return js;
}

/* Le chemin unique d'un changement : ecrire d'abord, n'appliquer que ce qui est ecrit (tout ou rien), puis prevenir.
 * L'API, les commandes MQTT (liste entiere ou commande ciblee) et HA y passent tous. */
static sched_set_rc_t commit(const sched_prog_t *progs, int n, const sched_opts_t *o, char *err, size_t errlen) {
    if (save_nvs(progs, n, o) != ESP_OK) {
        snprintf(err, errlen, "horaires non enregistrés : mémoire du boîtier pleine ou en erreur, rien n'a changé");
        return SCHED_SET_NOT_SAVED;
    }
    apply(progs, n, o);
    ESP_LOGI(TAG, "horaires enregistres : %d programme(s), simulation de presence %s", n, o->presence ? "ACTIVE" : "inactive");
    changed();
    return SCHED_SET_OK;
}

/* La generation d'un document recu (SCHED_JSON_GENERATION) : vrai si elle est la, entiere, sur 32 bits. Bornee
 * AVANT d'etre convertie (un 1e300 ne passe pas par un entier). */
static bool generation_field(const cJSON *root, uint32_t *out) {
    const cJSON *g = cJSON_GetObjectItem(root, SCHED_JSON_GENERATION);
    if (!cJSON_IsNumber(g) || !(g->valuedouble >= 0 && g->valuedouble <= (double)UINT32_MAX)) return false;
    *out = (uint32_t)g->valuedouble;
    return (double)*out == g->valuedouble;
}

sched_set_rc_t sched_set_json(const char *body, char *err, size_t errlen) {
    sched_prog_t *tmp = malloc(SCHED_MAX * sizeof(*tmp));
    if (!tmp) { snprintf(err, errlen, "mémoire du boîtier insuffisante"); return SCHED_SET_NOT_SAVED; }
    int n = 0; sched_opts_t o = { false, SCHED_JITTER_DEF };
    uint32_t gen = 0;
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    sched_set_rc_t rc = parse(root, tmp, &n, &o, true, err, errlen) == 0 ? SCHED_SET_OK : SCHED_SET_REFUSED;   /* cibles verifiees hors verrou */
    if (rc == SCHED_SET_OK && !generation_field(root, &gen)) {
        snprintf(err, errlen, "liste sans génération : relisez la liste du boîtier avant de l'envoyer");
        rc = SCHED_SET_REFUSED;
    }
    cJSON_Delete(root);
    if (rc == SCHED_SET_OK) {
        writer_take();   /* comparer puis ecrire d'un seul tenant : aucun changement ne passe entre les deux */
        if (gen != s_gen) {
            snprintf(err, errlen, "liste périmée : les horaires ont changé sur le boîtier depuis sa lecture, rien n'a changé");
            rc = SCHED_SET_REFUSED;
        } else {
            rc = commit(tmp, n, &o, err, errlen);   /* liste entiere : rien a relire */
        }
        writer_give();
    }
    free(tmp);
    return rc;
}

int sched_snapshot(sched_prog_t *progs, sched_opts_t *o, uint32_t *generation) {
    if (!s_mtx) { *o = s_opts; if (generation) *generation = s_gen; return 0; }   /* avant sched_start (le reseau demarre apres, voir main.c) : rien */
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int n = s_n;
    memcpy(progs, s_progs, (size_t)n * sizeof(*progs));
    *o = s_opts;
    if (generation) *generation = s_gen;
    xSemaphoreGive(s_mtx);
    return n;
}

sched_set_rc_t sched_set_presence(bool on, char *err, size_t errlen) {
    sched_prog_t *tmp = malloc(SCHED_MAX * sizeof(*tmp));
    if (!tmp) { snprintf(err, errlen, "mémoire du boîtier insuffisante"); return SCHED_SET_NOT_SAVED; }
    writer_take();   /* lire, modifier, ecrire : d'un seul tenant */
    sched_opts_t o; int n = sched_snapshot(tmp, &o, NULL);
    o.presence = on;
    sched_set_rc_t rc = commit(tmp, n, &o, err, errlen);
    writer_give();
    free(tmp);
    return rc;
}

sched_set_rc_t sched_set_program_on(int idx, bool on, char *err, size_t errlen) {
    sched_prog_t *tmp = malloc(SCHED_MAX * sizeof(*tmp));
    if (!tmp) { snprintf(err, errlen, "mémoire du boîtier insuffisante"); return SCHED_SET_NOT_SAVED; }
    sched_opts_t o; int n = sched_snapshot(tmp, &o, NULL);
    sched_set_rc_t rc = SCHED_SET_REFUSED;
    if (idx < 0 || idx >= n) { snprintf(err, errlen, "programme %d absent", idx + 1); free(tmp); return rc; }
    /* Activer : la cible doit encore se programmer, comme a la saisie (un portail ajoute a une centrale). Le
     * controle prend le verrou des volets : AVANT celui des ecrivains (voir s_wr). */
    char target[SCHED_TARGET_LEN];
    memcpy(target, tmp[idx].target, sizeof(target));
    const char *why = on ? sched_check(&tmp[idx], shutters_target_kind(target)) : NULL;
    if (why) { snprintf(err, errlen, "programme %d : %s", idx + 1, why); free(tmp); return rc; }
    writer_take();
    n = sched_snapshot(tmp, &o, NULL);   /* relu sous le verrou : la liste a pu changer depuis le controle */
    if (idx >= n || strncmp(tmp[idx].target, target, SCHED_TARGET_LEN)) {
        snprintf(err, errlen, "programme %d modifié entre-temps, rien n'a changé", idx + 1);
    } else {
        tmp[idx].on = on;
        rc = commit(tmp, n, &o, err, errlen);
    }
    writer_give();
    free(tmp);
    return rc;
}

int sched_export(cJSON **out) {
    *out = NULL;
    sched_prog_t *cp = malloc(SCHED_MAX * sizeof(*cp));
    if (!cp) return -1;
    int n; sched_opts_t o;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    n = s_n; o = s_opts; memcpy(cp, s_progs, SCHED_MAX * sizeof(*cp));
    xSemaphoreGive(s_mtx);
    if (n) *out = to_json(cp, n, &o);
    free(cp);
    return n && !*out ? -1 : 0;   /* des programmes, mais pas de memoire pour les ecrire : une erreur, pas une absence */
}

int sched_backup_check(const cJSON *h, char *err, size_t errlen) {
    if (!h) return 0;   /* sauvegarde sans horaires : rien a verifier */
    sched_prog_t *tmp = malloc(SCHED_MAX * sizeof(*tmp));
    if (!tmp) { snprintf(err, errlen, "mémoire"); return -1; }
    int n = 0; sched_opts_t o = { false, SCHED_JITTER_DEF };
    int rc = parse(h, tmp, &n, &o, false, err, errlen);   /* les volets restaures ne sont pas encore la */
    free(tmp);
    if (rc != 0) ESP_LOGE(TAG, "restauration refusee : horaires illisibles (%s)", err);
    return rc;
}

esp_err_t sched_import(const cJSON *h) {
    if (!h) return ESP_OK;   /* absente : horaires actuels gardes */
    sched_prog_t *tmp = malloc(SCHED_MAX * sizeof(*tmp));
    int n = 0; sched_opts_t o = { false, SCHED_JITTER_DEF }; char err[96] = "memoire";
    if (!tmp || parse(h, tmp, &n, &o, false, err, sizeof(err)) != 0) {
        /* sched_backup_check l'a deja refuse en temps normal : seul un manque de memoire arrive ici. */
        ESP_LOGE(TAG, "restauration : horaires illisibles (%s), horaires actuels gardes", err);
        esp_err_t why = tmp ? ESP_ERR_INVALID_ARG : ESP_ERR_NO_MEM;
        free(tmp);
        return why;
    }
    /* Tout ou rien, comme a l'enregistrement : ecrire d'abord, n'appliquer que ce qui est ecrit. Sous le verrou des
     * ecrivains, pris ici sous celui des volets (ordre permis, voir s_wr). */
    writer_take();
    esp_err_t saved = save_nvs(tmp, n, &o);
    if (saved == ESP_OK) { apply(tmp, n, &o); changed(); }   /* sous le verrou des volets : le rappel n'en prend aucun */
    writer_give();
    free(tmp);
    ESP_LOGI(TAG, "restauration : %d programme(s)%s", n, saved == ESP_OK ? "" : " (NON enregistres, horaires actuels gardes)");
    return saved;
}
