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
static const uint32_t GENERATIONS[] = { 0, 1, 20, 4294967295u };   /* bornes, et toute autre tiree au hasard */
static uint32_t random_generation(void) { return rnd(2) ? GENERATIONS[rnd(sizeof(GENERATIONS) / sizeof(GENERATIONS[0]))] : rnd(0); }
/* Une graine de la simulation de presence par liste : l'heure decalee du jour doit etre celle de CETTE graine. */
static sched_seed_t random_seed(void) {
    sched_seed_t s;
    for (int i = 0; i < SCHED_SEED_LEN; i++) s.bytes[i] = (uint8_t)rnd(UINT8_MAX + 1);
    return s;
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
        .seed = random_seed(),
        .synced = rnd(4) != 0, .day = DAY_FIRST + rnd(DAY_SPAN), .wday = (int)rnd(7), .minute = (int)rnd(SCHED_DAY_MINUTES),
        .generation = random_generation() };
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
/* Le texte de la reference figee, plus le seul changement voulu depuis : la generation en dernier champ
 * (SCHED_JSON_GENERATION). A liberer ; NULL si la reference n'a rien rendu. */
static char *plus_generation(char *ref, uint32_t generation) {
    if (!ref) return NULL;
    size_t len = strlen(ref);
    char *out = malloc(len + 40);
    if (out) snprintf(out, len + 40, "%.*s,\"%s\":%u}", (int)len - 1, ref, SCHED_JSON_GENERATION, (unsigned)generation);
    free(ref);
    return out;
}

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

/* La generation des horaires en vigueur, lue dans le texte de GET /api/sched (comme le portail et l'interface). */
static double listed_generation(void) {
    char *js = sched_status_json();
    cJSON *root = js ? cJSON_Parse(js) : NULL;
    const cJSON *g = cJSON_GetObjectItem(root, SCHED_JSON_GENERATION);
    double v = cJSON_IsNumber(g) ? g->valuedouble : -1;
    cJSON_Delete(root); free(js);
    return v;
}
/* Le document, avec la generation en vigueur (ce qu'envoie qui vient de lire la liste) ; a liberer. */
static char *with_generation(const char *body, double generation) {
    cJSON *root = cJSON_Parse(body);
    cJSON_DeleteItemFromObject(root, SCHED_JSON_GENERATION);
    cJSON_AddNumberToObject(root, SCHED_JSON_GENERATION, generation);
    char *js = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return js;
}
/* Enregistre la liste (avec la generation en vigueur) puis rend le texte de GET /api/sched (a liberer), NULL si
 * l'enregistrement est refuse. */
static char *saved_then_listed(const char *plain) {
    char err[128] = "";
    char *body = with_generation(plain, listed_generation());
    sched_set_rc_t rc = sched_set_json(body, err, sizeof(err));
    free(body);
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
    const double boot_generation = listed_generation();   /* avant tout changement : le tirage du demarrage */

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
    char err2[128] = "";
    char *again = rc == MQTT_RX_DONE && sched_set_json(rx.buf, err2, sizeof(err2)) == SCHED_SET_OK ? sched_status_json() : NULL;   /* telle quelle, sa generation comprise */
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



    /* T9 : la generation de la liste. Publiee dans la liste et dans l'etat (la meme), exigee a l'enregistrement : une
     * liste sans elle, ou avec une autre que celle du boitier (lue avant un changement), est refusee sans rien
     * changer ; chaque changement accepte la fait avancer, d'un seul pas, en passant de 2^32 - 1 a 0. */
    const char *plain = "{\"presence\":false,\"ecart\":20,\"programmes\":[]}";
    char *none_body = saved_then_listed(plain);   /* liste vide, generation connue */
    free(none_body);
    double g0 = listed_generation();
    sched_prog_t progs[SCHED_MAX]; sched_opts_t opts; uint32_t snap = 0;
    sched_snapshot(progs, &opts, &snap);
    size_t slen = sched_state_write(progs, 0, &opts, snap, NULL, 0);
    char *state = malloc(slen + 1);
    sched_state_write(progs, 0, &opts, snap, state, slen + 1);
    cJSON *sroot = cJSON_Parse(state);
    check(g0 >= 0 && (double)snap == g0 && cJSON_GetNumberValue(cJSON_GetObjectItem(sroot, SCHED_JSON_GENERATION)) == g0,
          "T9 la liste (GET /api/sched, sched/list) et l'etat (sched/state) portent la meme generation");
    cJSON_Delete(sroot); free(state);
    char err[128] = "";
    sched_set_rc_t rc_absent = sched_set_json(plain, err, sizeof(err));
    printf("       sans generation : %s\n", err);
    char *stale = with_generation(plain, g0 == UINT32_MAX ? 0 : g0 + 1);
    sched_set_rc_t rc_stale = sched_set_json(stale, err, sizeof(err));
    printf("       perimee : %s\n", err);
    free(stale);
    bool odd_refused = true;
    const double ODD[] = { -1, 0.5, 1e300, 4294967296.0 };
    for (size_t k = 0; k < sizeof(ODD) / sizeof(ODD[0]); k++) {
        char *b = with_generation(plain, ODD[k]);
        odd_refused = odd_refused && sched_set_json(b, err, sizeof(err)) == SCHED_SET_REFUSED;
        free(b);
    }
    check(rc_absent == SCHED_SET_REFUSED && rc_stale == SCHED_SET_REFUSED && odd_refused && listed_generation() == g0,
          "T9 sans generation, perimee, ou hors des entiers de 32 bits : refusee, rien ne change");
    char *fresh = with_generation(plain, g0);
    sched_set_rc_t rc_fresh = sched_set_json(fresh, err, sizeof(err));
    double g1 = listed_generation();
    sched_set_rc_t rc_replay = sched_set_json(fresh, err, sizeof(err));   /* la meme, renvoyee apres son propre changement */
    free(fresh);
    check(rc_fresh == SCHED_SET_OK && g1 == (g0 == UINT32_MAX ? 0 : g0 + 1) && rc_replay == SCHED_SET_REFUSED,
          "T9 a jour : acceptee, la generation avance d'un pas ; renvoyee une seconde fois, elle est perimee");
    sched_set_rc_t rc_presence = sched_set_presence(true, err, sizeof(err));
    double g2 = listed_generation();
    check(rc_presence == SCHED_SET_OK && g2 == (g1 == UINT32_MAX ? 0 : g1 + 1), "T9 une commande ciblee (presence) fait avancer la generation aussi");
    printf("       generations : demarrage %.0f, puis %.0f, %.0f, %.0f\n", boot_generation, g0, g1, g2);
    check(boot_generation == (double)STUB_RANDOM && g0 < boot_generation,
          "T9 la generation part du tirage du demarrage (esp_random), puis passe de 2^32 - 1 a 0 sans s'arreter");

    /* T5 : la liste ecrite au fil de l'eau est celle de l'arbre cJSON d'avant, octet pour octet, plus la generation
     * en dernier champ (le seul changement voulu, plus_generation) : pire cas, liste vide, et CASES listes tirees au hasard (0 a SCHED_MAX programmes, cibles de tout octet, heure synchronisee ou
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
            c->s.synced = true; c->s.opts = (sched_opts_t){ false, SCHED_JITTER_MAX }; c->s.generation = UINT32_MAX;
        }
        char *ref = plus_generation(ref_status_json(&c->s), c->s.generation), *mine = written_status(&c->s);
        compared++;
        if (same_text(ref, mine)) same++;
        else if (compared - same == 1) printf("       premier ecart (cas %d) :\n       ref  %s\n       neuf %s\n", k, ref, mine);
        if (mine && strlen(mine) > longest) longest = strlen(mine);
        free(ref); free(mine);
    }
    printf("       %d listes comparees, %d identiques a l'octet, la plus longue %zu o\n", compared, same, longest);
    check(same == compared, "T5 sched_status_write : meme texte que l'arbre cJSON d'avant (plus la generation), a l'octet, sur toutes les listes");

    /* T6 : l'etat publie pour HA (sched/state), de meme. */
    same = 0;
    for (int k = 0; k < CASES; k++) {
        random_status(c, (int)rnd(SCHED_MAX + 1));
        size_t len = sched_state_write(c->progs, c->s.n, &c->s.opts, c->s.generation, NULL, 0);
        char *mine = len == JSON_OUT_BAD ? NULL : malloc(len + 1);
        if (mine && sched_state_write(c->progs, c->s.n, &c->s.opts, c->s.generation, mine, len + 1) != len) { free(mine); mine = NULL; }
        char *ref = plus_generation(ref_state_json(c->progs, c->s.n, &c->s.opts), c->s.generation);
        if (same_text(ref, mine)) same++;
        free(ref); free(mine);
    }
    check(same == CASES, "T6 sched_state_write : meme texte que l'arbre cJSON d'avant (plus la generation), a l'octet");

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
