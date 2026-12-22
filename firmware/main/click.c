/* Voir click.h. */
#include "click.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "click_text.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "oic_runtime.h"
#include "shutters.h"
#include "tls_pool.h"

#define STATUS_ONLINE  "online"
#define STATUS_OFFLINE "offline"
#define MEASURES_MAX 8                 /* une Click en rend au plus autant (schema d'OpenIsnoClick) */
#define CATALOG_STACK 8192
#define NVS_ANNOUNCED "click_ha"       /* mesures que HA connait (click_list_add) */
#define ANNOUNCED_MAX (MEASURES_MAX * CLICK_SLUG_MAX)

static const char *TAG = "click";
static const char *const STATE_NAME[] = {
    [OIC_STATE_OFF] = "off", [OIC_STATE_MISSING] = "missing", [OIC_STATE_WAITING] = "waiting",
    [OIC_STATE_NO_ROOM] = "no_room", [OIC_STATE_FETCHING] = "fetching", [OIC_STATE_RUNNING] = "running",
};
_Static_assert(sizeof CLICK_CHOICE_AUTO == sizeof OIC_AUTO, "le reglage automatique est celui d'OpenIsnoClick");
_Static_assert(CLICK_CHOICE_MAX == OIC_ID_MAX, "un id tient dans le reglage");

/* Les mesures de la Click `s_id`, sous s_mux : ecrites par sa tache, lues par l'interface et les annonces. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static click_measure_t s_measures[MEASURES_MAX];
static int s_count;
static char s_id[OIC_ID_MAX];
static char s_choice[CLICK_CHOICE_MAX] = CLICK_CHOICE_NONE;
static bool s_display_on;

bool click_choice_ok(const char *choice) {
    const size_t n = choice ? strlen(choice) : 0;
    return n && n < CLICK_CHOICE_MAX && strspn(choice, "abcdefghijklmnopqrstuvwxyz0123456789-") == n;
}

static int measures(click_measure_t out[MEASURES_MAX]) {
    portENTER_CRITICAL(&s_mux);
    const int n = s_count;
    memcpy(out, s_measures, sizeof s_measures);
    portEXIT_CRITICAL(&s_mux);
    return n;
}

static void on_value(const oic_click_t *click, const oic_entity_t *e, float value) {
    click_measure_t m = { .precision = e->precision, .diagnostic = e->diagnostic, .value = value };
    click_slug(e->name, m.slug, sizeof m.slug);
    strlcpy(m.label, e->label_fr, sizeof m.label);
    strlcpy(m.unit, e->unit, sizeof m.unit);
    strlcpy(m.device_class, e->device_class, sizeof m.device_class);
    strlcpy(m.state_class, e->state_class, sizeof m.state_class);
    bool news;
    int i = 0;
    portENTER_CRITICAL(&s_mux);
    if (strcmp(s_id, click->id) != 0) { s_count = 0; strlcpy(s_id, click->id, sizeof s_id); }
    while (i < s_count && strcmp(s_measures[i].slug, m.slug) != 0) i++;
    news = i == s_count || isnan(s_measures[i].value) != isnan(value);
    if (i < MEASURES_MAX) { s_measures[i] = m; if (i == s_count) s_count++; }
    portEXIT_CRITICAL(&s_mux);
    /* Apparue ou disparue : annonce et etat complets, par la tache d'annonces. Sinon, la seule mesure. */
    if (news) shutters_click_changed();
    else if (!isnan(value)) {
        char device[CLICK_CHOICE_MAX], topic[CLICK_TOPIC_MAX], text[CLICK_VALUE_MAX];
        shutters_device_name(device, sizeof device);
        click_value(&m, text, sizeof text);
        if (click_topic(device, m.slug, topic, sizeof topic)) shutters_publish(topic, text, true);
    }
}

/* Une poignee de main TLS a la fois (tls_pool.h), comme la verification de mise a jour. */
static bool get(const char *url, oic_sink_t sink, void *ctx) {
    const bool turn = tls_turn_take(TLS_TURN_WAIT_MS);
    const bool ok = oic_https_get(url, sink, ctx);
    if (turn) tls_turn_give();
    return ok;
}

void click_network_ready(void) { oic_network_ready(); }

void click_apply(const char *choice, bool display_on) {
    static const oic_host_calls_t CALLS = { .get = get, .on_value = on_value, .on_change = shutters_click_changed };
    if (!click_choice_ok(choice)) choice = CLICK_CHOICE_AUTO;
    if (!strcmp(choice, s_choice) && display_on == s_display_on) return;
    oic_stop();
    portENTER_CRITICAL(&s_mux);
    s_count = 0;
    s_id[0] = 0;
    strlcpy(s_choice, choice, sizeof s_choice);
    s_display_on = display_on;
    portEXIT_CRITICAL(&s_mux);
    if (!display_on && strcmp(choice, CLICK_CHOICE_NONE) != 0) {
        const esp_err_t e = oic_start(choice, &CALLS);
        if (e != ESP_OK && e != ESP_ERR_NOT_SUPPORTED) ESP_LOGE(TAG, "%s : %s", choice, esp_err_to_name(e));
    }
    shutters_click_changed();
}

/* Ce que HA connait deja. Lu et ecrit par la seule tache d'annonces. */
static void announced_load(char *list) {
    nvs_handle_t h;
    size_t n = ANNOUNCED_MAX;
    list[0] = 0;
    if (nvs_open("cfg", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_str(h, NVS_ANNOUNCED, list, &n) != ESP_OK) list[0] = 0;
    nvs_close(h);
}
static void announced_save(const char *list) {
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READWRITE, &h) != ESP_OK) return;
    if (list[0]) nvs_set_str(h, NVS_ANNOUNCED, list);
    else nvs_erase_key(h, NVS_ANNOUNCED);
    nvs_commit(h);
    nvs_close(h);
}

void click_publish_all(const char *device, const char *label) {
    char topic[CLICK_TOPIC_MAX], text[CLICK_VALUE_MAX], before[ANNOUNCED_MAX], after[ANNOUNCED_MAX] = "", slug[CLICK_SLUG_MAX];
    click_measure_t *m = malloc(sizeof(click_measure_t[MEASURES_MAX]));
    char *config = malloc(CLICK_CONFIG_MAX);
    oic_info_t info;
    if (!m || !config) { free(m); free(config); return; }   /* HA garde l'annonce d'avant ; la prochaine la refait */
    announced_load(before);
    const int n = measures(m);
    const bool running = oic_info(&info) && n > 0;
    /* Effacer une annonce fait oublier a HA les reglages de l'entite : seulement si l'utilisateur a retire la Click
     * (« aucune », ou l'ecran a sa place), ou si une AUTRE est branchee. Debranchee, elle devient indisponible. */
    const bool removed = s_display_on || !strcmp(s_choice, CLICK_CHOICE_NONE);
    for (int i = 0; running && i < n; i++) {
        if (!click_config_topic(device, m[i].slug, topic, sizeof topic) || !click_config(device, label, info.name, info.mpn, &m[i], config, CLICK_CONFIG_MAX)) continue;
        if (!click_list_add(after, sizeof after, m[i].slug)) continue;
        shutters_publish(topic, config, true);
    }
    if (running || removed) {
        for (const char *at = before; *at; at += strcspn(at, ","), at += *at == ',') {
            const size_t len = strcspn(at, ",");
            if (len >= sizeof slug) continue;
            memcpy(slug, at, len);
            slug[len] = 0;
            if (click_listed(after, slug)) continue;
            if (click_config_topic(device, slug, topic, sizeof topic)) shutters_publish(topic, "", true);
            if (click_topic(device, slug, topic, sizeof topic)) shutters_publish(topic, "", true);
        }
        if (strcmp(before, after) != 0) announced_save(after);
    }
    /* Un boitier qui n'a jamais eu de Click ne publie rien. */
    if ((running || before[0]) && click_topic(device, NULL, topic, sizeof topic))
        shutters_publish(topic, removed ? "" : running ? STATUS_ONLINE : STATUS_OFFLINE, true);
    for (int i = 0; running && i < n; i++) {
        if (isnan(m[i].value) || !click_topic(device, m[i].slug, topic, sizeof topic)) continue;
        click_value(&m[i], text, sizeof text);
        shutters_publish(topic, text, true);
    }
    free(m);
    free(config);
}

char *click_status_json(void) {
    click_measure_t *m = malloc(sizeof(click_measure_t[MEASURES_MAX]));
    cJSON *root = cJSON_CreateObject();
    oic_info_t info;
    char *js = NULL;
    if (m && root) {
        const int n = measures(m);
        const bool running = oic_info(&info);
        cJSON_AddStringToObject(root, "choice", s_choice);
        cJSON_AddStringToObject(root, "state", STATE_NAME[oic_state()]);
        if (running) { cJSON_AddStringToObject(root, "id", info.id); cJSON_AddStringToObject(root, "name", info.name); }
        cJSON *values = cJSON_AddArrayToObject(root, "values");
        for (int i = 0; running && i < n; i++) {
            char text[CLICK_VALUE_MAX];
            if (isnan(m[i].value)) continue;
            click_value(&m[i], text, sizeof text);
            cJSON *v = cJSON_CreateObject();
            cJSON_AddStringToObject(v, "label", m[i].label);
            cJSON_AddStringToObject(v, "value", text);
            cJSON_AddStringToObject(v, "unit", m[i].unit);
            cJSON_AddItemToArray(values, v);
        }
        js = cJSON_PrintUnformatted(root);
    }
    free(m);
    cJSON_Delete(root);
    return js;
}

/* Les ecrans se choisissent autrement (display.h) : l'interface les ajoute elle-meme. */
static void add_offer(const oic_offer_t *o, void *array) {
    if (o->display) return;
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "id", o->id);
    cJSON_AddStringToObject(c, "name", o->name);
    cJSON_AddItemToArray(array, c);
}
typedef struct { SemaphoreHandle_t done; char *js; } catalog_job_t;
static void catalog_task(void *arg) {
    catalog_job_t *job = arg;
    cJSON *root = cJSON_CreateObject(), *list = root ? cJSON_AddArrayToObject(root, "clicks") : NULL;
    if (list && oic_each_offer(get, add_offer, list)) job->js = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}
/* Une tache a part : la poignee de main TLS ne tient pas dans la pile du serveur web (6 Ko). */
char *click_catalog_json(void) {
    catalog_job_t job = { .done = xSemaphoreCreateBinary() };
    if (!job.done) return NULL;
    if (xTaskCreate(catalog_task, "click_cat", CATALOG_STACK, &job, 3, NULL) == pdPASS) xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    return job.js;
}
