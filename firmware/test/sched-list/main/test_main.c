/* Banc de la liste des horaires publiee pour le portail (sched/list), sur PC : le texte de GET /api/sched, fabrique
 * par sched_task.c compile tel quel. Voir README.md. Rend 0 si tout passe, 1 sinon. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "cloud_topic.h"   /* OPF_ROOT */
#include "json_out.h"
#include "mqtt_rx.h"
#include "reference.h"
#include "sched_task.h"
#include "sched_text.h"
#include "shutters.h"

static int g_fail = 0;
static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
}


/* ── Comparaison a la reference figee (reference.c, les arbres cJSON d'avant json_out) ── */
#define CASES        5000          /* listes tirees au hasard, par texte compare */
#define SEED         0x5C4ED001u   /* graine fixe : un echec se rejoue a l'identique */
#define DAY_FIRST    20000u        /* jours civils tires dans une plage quelconque */
#define DAY_SPAN     4000u
static uint32_t g_rng = SEED;
static uint32_t rnd(uint32_t below) {   /* xorshift32, assez pour varier les entrees */
    g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5;
    return below ? g_rng % below : g_rng;
}
/* Un texte de 1 a max octets : souvent lisible, souvent n'importe quel octet non nul (controles, guillemet, barre
 * oblique inverse, octets UTF-8 et invalides) : tout ce que l'echappement doit traiter comme cJSON. */
static void random_text(char *out, size_t max) {
    size_t len = 1 + rnd((uint32_t)max);
    bool printable = rnd(2);
    for (size_t i = 0; i < len; i++) out[i] = (char)(printable ? ' ' + rnd(95) : 1 + rnd(255));
    out[len] = 0;
}
static void random_prog(sched_prog_t *p) {
    memset(p, 0, sizeof(*p));
    p->on = rnd(2); p->days = (uint8_t)rnd(SCHED_ALL_DAYS + 1); p->minute = (uint16_t)rnd(SCHED_DAY_MINUTES);
    random_text(p->target, SCHED_TARGET_LEN - 1);
    p->action = (uint8_t)rnd(SCHED_ACTION_COUNT); p->value = (uint8_t)rnd(UINT8_MAX + 1); p->vary = rnd(2);
}
static const sched_target_kind_t KINDS[] = { SCHED_TARGET_NONE, SCHED_TARGET_SHUTTER, SCHED_TARGET_CENTRAL, SCHED_TARGET_ZONE,
                                             SCHED_TARGET_NOT_SHUTTER, SCHED_TARGET_CENTRAL_MIXED, SCHED_TARGET_ZONE_MIXED };
typedef struct {
    sched_prog_t progs[SCHED_MAX]; uint32_t last[SCHED_MAX]; sched_target_kind_t kinds[SCHED_MAX]; sched_status_t s;
} status_case_t;
static void random_status(status_case_t *c, int n) {
    memset(c, 0, sizeof(*c));
    c->s = (sched_status_t){ .progs = c->progs, .last = c->last, .kinds = c->kinds, .n = n,
        .opts = { rnd(2), (uint8_t)(SCHED_JITTER_MIN + rnd(SCHED_JITTER_MAX - SCHED_JITTER_MIN + 1)) },
        .synced = rnd(4) != 0, .day = DAY_FIRST + rnd(DAY_SPAN), .wday = (int)rnd(7), .minute = (int)rnd(SCHED_DAY_MINUTES) };
    for (int i = 0; i < n; i++) {
        random_prog(&c->progs[i]);
        c->kinds[i] = KINDS[rnd(sizeof(KINDS) / sizeof(KINDS[0]))];
        uint32_t pick = rnd(4);   /* deja fait aujourd'hui, hier, jamais, ou un jour quelconque */
        c->last[i] = pick == 0 ? c->s.day : pick == 1 ? c->s.day - 1 : pick == 2 ? SCHED_NEVER : rnd(0);
    }
}
/* Le texte du rédacteur (deux passes, comme le firmware) ; NULL si sa longueur ne peut se dire. */
static char *written_status(const sched_status_t *s) {
    size_t len = sched_status_write(s, NULL, 0);
    char *js = len == JSON_OUT_BAD ? NULL : malloc(len + 1);
    if (js && sched_status_write(s, js, len + 1) != len) { free(js); js = NULL; }
    return js;
}
static bool same_text(const char *a, const char *b) { return a && b && !strcmp(a, b); }

/* Les volets du firmware, vus d'ici : toute cible est un volet, et aucun ordre ne part (la tache n'est pas lancee). */
sched_target_kind_t shutters_target_kind(const char *id) { (void)id; return SCHED_TARGET_SHUTTER; }
int shutters_cmd_synced(const char *id, const char *cmd, int value) { (void)id; (void)cmd; (void)value; return 0; }

#define TARGET_CHARS (SCHED_TARGET_LEN - 1)   /* la plus longue cible : 23 caracteres */
#define WORST_CHAR   '\x01'                   /* un caractere de controle : 6 octets une fois echappe (\u0001) */
#define ALL_DAYS     127
#define LAST_MINUTE  "23:59"
#define ESP_MQTT_CHUNK 1024                   /* tampon d'esp-mqtt par defaut : taille des morceaux recus */
#define SET_TOPIC    OPF_ROOT SCHED_TOPIC_SET
#define LONG_ACTION  "down"                   /* une action de l'API parmi les plus longues */

/* Le document que recoit sched_set_json (POST /api/sched, sched/set) : SCHED_MAX programmes identiques, chaque champ
 * a sa plus longue ecriture. La cible est faite de target_char. */
static char *full_list(char target_char) {
    char target[TARGET_CHARS + 1];
    memset(target, target_char, TARGET_CHARS);
    target[TARGET_CHARS] = 0;
    cJSON *root = cJSON_CreateObject(), *arr = cJSON_AddArrayToObject(root, "programmes");
    cJSON_AddBoolToObject(root, "presence", false);                 /* false s'ecrit plus long que true */
    cJSON_AddNumberToObject(root, "ecart", SCHED_JITTER_MAX);
    for (int i = 0; i < SCHED_MAX; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddBoolToObject(e, "actif", true);                     /* actif, tous les jours : heure du jour et fait */
        cJSON_AddNumberToObject(e, "jours", ALL_DAYS);
        cJSON_AddStringToObject(e, "heure", LAST_MINUTE);
        cJSON_AddStringToObject(e, "cible", target);
        cJSON_AddStringToObject(e, "action", LONG_ACTION);
        cJSON_AddNumberToObject(e, "position", SCHED_POS_MAX);
        cJSON_AddBoolToObject(e, "varier", false);
        cJSON_AddItemToArray(arr, e);
    }
    char *js = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return js;
}

/* Enregistre la liste puis rend le texte de GET /api/sched (a liberer), NULL si l'enregistrement est refuse. */
static char *saved_then_listed(const char *body) {
    char err[128] = "";
    sched_set_rc_t rc = sched_set_json(body, err, sizeof(err));
    if (rc != SCHED_SET_OK) { printf("       refuse : %s\n", err); return NULL; }
    return sched_status_json();
}

/* Le texte rendu porte-t-il bien le pire cas annonce : SCHED_MAX programmes, chacun avec sa cible entiere, son heure
 * du jour et son etat, et le prochain declenchement ? Sinon la mesure porterait sur moins que le pire. */
static bool is_full(const char *js, char target_char) {
    cJSON *root = cJSON_Parse(js);
    const cJSON *arr = cJSON_GetObjectItem(root, "programmes");
    bool ok = root && cJSON_GetArraySize(arr) == SCHED_MAX && cJSON_GetObjectItem(root, "prochain")
              && cJSON_GetObjectItem(root, "maintenant") && cJSON_GetObjectItem(root, "limites");
    const cJSON *e;
    cJSON_ArrayForEach(e, arr) {
        const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(e, "cible"));
        ok = ok && t && strlen(t) == TARGET_CHARS && t[0] == target_char && cJSON_GetObjectItem(e, "aujourdhui")
             && cJSON_GetObjectItem(e, "fait") && cJSON_GetObjectItem(e, "cible_type");
    }
    cJSON_Delete(root);
    return ok;
}

int main(void) {
    printf("Banc sched-list\n");
    sched_start();

    /* T0 : pire cas. Chaque champ a sa plus longue ecriture, les cibles en caracteres de controle. */
    char *body = full_list(WORST_CHAR);
    char *worst = saved_then_listed(body);
    check(worst && is_full(worst, WORST_CHAR), "T0 pire cas : 16 programmes complets, cibles entieres, prochain declenchement");
    size_t worst_len = worst ? strlen(worst) : 0;
    printf("       pire cas : %zu o, borne declaree SCHED_STATUS_JSON_MAX = %d o\n", worst_len, SCHED_STATUS_JSON_MAX);
    check(worst && worst_len <= SCHED_STATUS_JSON_MAX, "T1 pire cas sous SCHED_STATUS_JSON_MAX (verifie contre les files d'emission dans shutters.c)");

    /* T2 : la liste publiee se renvoie telle quelle par sched/set (le portail la modifie puis la renvoie). Elle arrive
     * en morceaux du tampon d'esp-mqtt, reassembles par mqtt_rx jusqu'a MQTT_RX_MAX, que mqtt_bridge.c pose a
     * SCHED_STATUS_JSON_MAX (check_wiring.py le verifie) ; puis les champs calcules (cible_type, aujourdhui, fait,
     * prochain, limites) sont ignores, rien n'est refuse ni change. */
    mqtt_rx_t rx = { 0 };
    mqtt_rx_rc_t rc = MQTT_RX_DROP;
    int total = (int)worst_len;
    for (int at = 0; worst && at < total; at += ESP_MQTT_CHUNK) {
        int len = total - at < ESP_MQTT_CHUNK ? total - at : ESP_MQTT_CHUNK;
        rc = mqtt_rx_feed(&rx, at ? NULL : SET_TOPIC, at ? 0 : (int)strlen(SET_TOPIC), worst + at, len, at, total,
                          SCHED_STATUS_JSON_MAX);
        if (rc == MQTT_RX_DROP) break;
    }
    check(total > ESP_MQTT_CHUNK && rc == MQTT_RX_DONE && rx.total == total && !memcmp(rx.buf, worst, (size_t)total),
          "T2 la liste publiee, renvoyee par sched/set en morceaux, est reassemblee entiere");
    char *again = rc == MQTT_RX_DONE ? saved_then_listed(rx.buf) : NULL;
    mqtt_rx_release(&rx);
    cJSON *before = worst ? cJSON_Parse(worst) : NULL, *after = again ? cJSON_Parse(again) : NULL;
    check(again && is_full(again, WORST_CHAR)
          && cJSON_Compare(cJSON_GetObjectItem(before, "programmes"), cJSON_GetObjectItem(after, "programmes"), true),
          "T2 puis acceptee par sched_set_json, ses programmes restent identiques");
    cJSON_Delete(before); cJSON_Delete(after);
    free(again); free(worst); free(body);

    /* T3 : cas courant, des noms de volets ordinaires de 23 caracteres. */
    body = full_list('x');
    char *usual = saved_then_listed(body);
    check(usual && is_full(usual, 'x') && strlen(usual) <= worst_len, "T3 noms ordinaires : plus court que le pire cas");
    if (usual) printf("       noms ordinaires : %zu o\n", strlen(usual));
    free(usual); free(body);

    /* T4 : aucun programme. */
    char *none = saved_then_listed("{\"presence\":false,\"ecart\":20,\"programmes\":[]}");
    cJSON *root = none ? cJSON_Parse(none) : NULL;
    check(root && cJSON_GetArraySize(cJSON_GetObjectItem(root, "programmes")) == 0 && cJSON_GetObjectItem(root, "limites"),
          "T4 aucun programme : liste vide, limites presentes");
    cJSON_Delete(root); free(none);


    /* T5 : la liste ecrite au fil de l'eau est celle de l'arbre cJSON d'avant, octet pour octet : pire cas, liste
     * vide, et CASES listes tirees au hasard (0 a SCHED_MAX programmes, cibles de tout octet, heure synchronisee ou
     * non, natures de cible, jours deja faits). */
    status_case_t *c = malloc(sizeof(*c));
    int same = 0, compared = 0; size_t longest = 0;
    for (int k = 0; k < CASES + 2; k++) {
        random_status(c, k == 0 ? 0 : k == 1 ? SCHED_MAX : (int)rnd(SCHED_MAX + 1));
        if (k == 1) {   /* le pire cas de T0, entree a la main */
            for (int i = 0; i < SCHED_MAX; i++) {
                c->progs[i] = (sched_prog_t){ .on = true, .days = SCHED_ALL_DAYS, .minute = SCHED_DAY_MINUTES - 1,
                                              .action = SCHED_DOWN, .value = SCHED_POS_MAX };
                memset(c->progs[i].target, WORST_CHAR, TARGET_CHARS);
                c->kinds[i] = SCHED_TARGET_NONE; c->last[i] = c->s.day;
            }
            c->s.synced = true; c->s.opts = (sched_opts_t){ false, SCHED_JITTER_MAX };
        }
        char *ref = ref_status_json(&c->s), *mine = written_status(&c->s);
        compared++;
        if (same_text(ref, mine)) same++;
        else if (compared - same == 1) printf("       premier ecart (cas %d) :\n       ref  %s\n       neuf %s\n", k, ref, mine);
        if (mine && strlen(mine) > longest) longest = strlen(mine);
        free(ref); free(mine);
    }
    printf("       %d listes comparees, %d identiques a l'octet, la plus longue %zu o\n", compared, same, longest);
    check(same == compared, "T5 sched_status_write : meme texte que l'arbre cJSON d'avant, a l'octet, sur toutes les listes");

    /* T6 : l'etat publie pour HA (sched/state), de meme. */
    same = 0;
    for (int k = 0; k < CASES; k++) {
        random_status(c, (int)rnd(SCHED_MAX + 1));
        size_t len = sched_state_write(c->progs, c->s.n, &c->s.opts, NULL, 0);
        char *mine = len == JSON_OUT_BAD ? NULL : malloc(len + 1);
        if (mine && sched_state_write(c->progs, c->s.n, &c->s.opts, mine, len + 1) != len) { free(mine); mine = NULL; }
        char *ref = ref_state_json(c->progs, c->s.n, &c->s.opts);
        if (same_text(ref, mine)) same++;
        free(ref); free(mine);
    }
    check(same == CASES, "T6 sched_state_write : meme texte que l'arbre cJSON d'avant, a l'octet");

    /* T7 : l'annonce HA d'un interrupteur, de meme (noms de volets et du boitier de tout octet). */
    same = 0;
    for (int k = 0; k < CASES; k++) {
        char name[64], dev[64], uid[32], tpl[64];
        random_text(name, sizeof(name) - 1); random_text(dev, sizeof(dev) - 1);
        random_text(uid, sizeof(uid) - 1); random_text(tpl, sizeof(tpl) - 1);
        const sched_ha_switch_t sw = { .name = name, .unique_id = uid, .command_topic = SET_TOPIC, .state_topic = OPF_ROOT SCHED_TOPIC_STATE,
            .value_template = tpl, .icon = "mdi:calendar-clock", .availability_topic = "openprofalux/op/status",
            .payload_available = "online", .payload_not_available = "offline", .device_identifier = "openprofalux",
            .device_name = dev, .manufacturer = "isno.fr", .model = "OpenProfalux" };
        size_t len = sched_ha_switch_write(&sw, NULL, 0);
        char *mine = len == JSON_OUT_BAD ? NULL : malloc(len + 1);
        if (mine && sched_ha_switch_write(&sw, mine, len + 1) != len) { free(mine); mine = NULL; }
        char *ref = ref_ha_switch_json(&sw);
        if (same_text(ref, mine)) same++;
        free(ref); free(mine);
    }
    check(same == CASES, "T7 sched_ha_switch_write : meme texte que l'arbre cJSON d'avant, a l'octet");

    /* T8 : un tampon trop court ne deborde pas, rend la longueur entiere et un debut de texte termine par zero ;
     * une imbrication fausse se dit (JSON_OUT_BAD) au lieu de rendre un texte casse. */
    random_status(c, SCHED_MAX);
    char *whole = written_status(&c->s);
    size_t whole_len = whole ? strlen(whole) : 0, cap = whole_len / 2;
    char *half = malloc(cap);
    size_t told = half ? sched_status_write(&c->s, half, cap) : 0;
    check(whole && half && told == whole_len && strlen(half) == cap - 1 && !strncmp(half, whole, cap - 1),
          "T8 tampon trop court : longueur entiere rendue, debut du texte seul, zero final");
    free(half); free(whole); free(c);
    json_out_t j; char small[8];
    json_out_init(&j, small, sizeof(small)); json_out_obj_begin(&j, NULL);
    bool open_left = json_out_end(&j) == JSON_OUT_BAD;
    json_out_init(&j, small, sizeof(small)); json_out_obj_end(&j);
    bool closed_twice = json_out_end(&j) == JSON_OUT_BAD;
    json_out_init(&j, NULL, 0);
    for (int d = 0; d < JSON_OUT_DEPTH; d++) json_out_arr_begin(&j, NULL);
    for (int d = 0; d < JSON_OUT_DEPTH; d++) json_out_arr_end(&j);
    bool too_deep = json_out_end(&j) == JSON_OUT_BAD;
    check(open_left && closed_twice && too_deep, "T8 niveau laisse ouvert, ferme de trop, ou trop profond : JSON_OUT_BAD");

    printf(g_fail ? "\n%d test(s) en echec\n" : "\nTous les tests sched-list passent\n", g_fail);
    return g_fail ? 1 : 0;
}
