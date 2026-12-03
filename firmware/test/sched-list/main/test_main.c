/* Banc de la liste des horaires publiee pour le portail (sched/list), sur PC : le texte de GET /api/sched, fabrique
 * par sched_task.c compile tel quel. Voir README.md. Rend 0 si tout passe, 1 sinon. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "cloud_topic.h"   /* OPF_ROOT */
#include "mqtt_rx.h"
#include "sched_task.h"
#include "sched_text.h"
#include "shutters.h"

static int g_fail = 0;
static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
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

    printf(g_fail ? "\n%d test(s) en echec\n" : "\nTous les tests sched-list passent\n", g_fail);
    return g_fail ? 1 : 0;
}
