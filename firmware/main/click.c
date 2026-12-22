/* Voir click.h. */
#include "click.h"

#include <math.h>
#include <string.h>

#include "cJSON.h"
#include "click_text.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "oic_runtime.h"
#include "shutters.h"

#define STATUS_ONLINE  "online"
#define STATUS_OFFLINE "offline"
#define VALUES_MAX 8

static const char *TAG = "click";
static const char *const STATE_NAME[] = { [OIC_STATE_OFF] = "off", [OIC_STATE_MISSING] = "missing", [OIC_STATE_RUNNING] = "running" };

_Static_assert(sizeof CLICK_CHOICE_AUTO == sizeof OIC_AUTO, "le reglage automatique est celui d'OpenIsnoClick");

/* Les dernieres mesures, sous s_mux : ecrites par la tache de la Click, lues par l'interface et les annonces. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static struct { const oic_entity_t *entity; float value; } s_last[VALUES_MAX];
static char s_choice[CLICK_CHOICE_MAX] = CLICK_CHOICE_NONE;
static bool s_display_on;
static const oic_click_t *s_announced;   /* la Click dont HA connait les mesures */

bool click_choice_ok(const char *choice) {
    return choice && (!strcmp(choice, CLICK_CHOICE_AUTO) || !strcmp(choice, CLICK_CHOICE_NONE) || oic_click_find(choice));
}

static void on_value(const oic_entity_t *e, float value, void *ctx) {
    (void)ctx;
    bool first = false;
    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < VALUES_MAX; i++) {
        if (s_last[i].entity && s_last[i].entity != e) continue;
        first = !s_last[i].entity || isnan(s_last[i].value) != isnan(value);
        s_last[i].entity = e;
        s_last[i].value = value;
        break;
    }
    portEXIT_CRITICAL(&s_mux);
    /* Apparue ou disparue : annonce et etat complets, par la tache d'annonces. Sinon, la seule mesure. */
    if (first) shutters_click_changed();
    else if (!isnan(value)) {
        char device[CLICK_CHOICE_MAX], topic[CLICK_TOPIC_MAX], text[CLICK_VALUE_MAX];
        shutters_device_name(device, sizeof device);
        click_value(e, value, text, sizeof text);
        if (click_topic(device, e, topic, sizeof topic)) shutters_publish(topic, text, true);
    }
}

void click_apply(const char *choice, bool display_on) {
    if (!click_choice_ok(choice)) choice = CLICK_CHOICE_AUTO;   /* une Click retiree du catalogue depuis */
    if (!strcmp(choice, s_choice) && display_on == s_display_on) return;
    oic_stop();
    portENTER_CRITICAL(&s_mux);
    memset(s_last, 0, sizeof s_last);
    portEXIT_CRITICAL(&s_mux);
    strlcpy(s_choice, choice, sizeof s_choice);
    s_display_on = display_on;
    if (!display_on && strcmp(choice, CLICK_CHOICE_NONE) != 0) {
        esp_err_t e = oic_start(choice, on_value, NULL);
        if (e != ESP_OK && e != ESP_ERR_NOT_FOUND) ESP_LOGE(TAG, "%s : %s", choice, esp_err_to_name(e));
    }
    shutters_click_changed();
}

void click_publish_all(const char *device, const char *label) {
#if OIC_CLICK_COUNT > 0
    char topic[CLICK_TOPIC_MAX], text[CLICK_VALUE_MAX];
    const oic_click_t *now = oic_state() == OIC_STATE_RUNNING ? oic_current() : NULL;
    char *config = malloc(CLICK_CONFIG_MAX);
    if (!config) return;   /* HA garde l'annonce d'avant ; la prochaine connexion la refait */
    /* Effacer une annonce fait oublier a HA les reglages de l'entite : seulement si l'utilisateur a retire la Click
     * (« aucune », ou l'ecran a sa place), ou si une AUTRE est branchee. Debranchee, elle devient indisponible. */
    const bool removed = s_display_on || !strcmp(s_choice, CLICK_CHOICE_NONE);
    for (size_t c = 0; c < OIC_CLICK_COUNT; c++) {
        const oic_click_t *click = &OIC_CLICKS[c];
        for (size_t i = 0; i < click->entity_count; i++) {
            const oic_entity_t *e = &click->entities[i];
            if (!click_config_topic(device, e, topic, sizeof topic)) continue;
            if (click == now) {
                if (click_config(device, label, click, e, config, CLICK_CONFIG_MAX)) shutters_publish(topic, config, true);
            } else if (removed || (s_announced == click && now)) {
                shutters_publish(topic, "", true);
            }
        }
    }
    free(config);
    if (now) s_announced = now;
    if (click_topic(device, NULL, topic, sizeof topic)) shutters_publish(topic, removed ? "" : now ? STATUS_ONLINE : STATUS_OFFLINE, true);
    for (int i = 0; now && i < VALUES_MAX; i++) {
        portENTER_CRITICAL(&s_mux);
        const oic_entity_t *e = s_last[i].entity;
        float value = s_last[i].value;
        portEXIT_CRITICAL(&s_mux);
        if (!e || isnan(value) || !click_topic(device, e, topic, sizeof topic)) continue;
        click_value(e, value, text, sizeof text);
        shutters_publish(topic, text, true);
    }
#else
    (void)device; (void)label;
#endif
}

char *click_status_json(void) {
    cJSON *root = cJSON_CreateObject();
    const oic_click_t *click = oic_current();
    cJSON_AddBoolToObject(root, "available", OIC_CLICK_COUNT > 0);
    cJSON_AddStringToObject(root, "choice", s_choice);
    cJSON_AddStringToObject(root, "state", STATE_NAME[oic_state()]);
    if (click) cJSON_AddStringToObject(root, "name", click->name);
    cJSON *values = cJSON_AddArrayToObject(root, "values");
    for (int i = 0; i < VALUES_MAX; i++) {
        portENTER_CRITICAL(&s_mux);
        const oic_entity_t *e = s_last[i].entity;
        float value = s_last[i].value;
        portEXIT_CRITICAL(&s_mux);
        if (!e || isnan(value)) continue;
        char text[CLICK_VALUE_MAX];
        click_value(e, value, text, sizeof text);
        cJSON *v = cJSON_CreateObject();
        cJSON_AddStringToObject(v, "label", e->label_fr);
        cJSON_AddStringToObject(v, "value", text);
        cJSON_AddStringToObject(v, "unit", e->unit);
        cJSON_AddItemToArray(values, v);
    }
    cJSON *list = cJSON_AddArrayToObject(root, "clicks");
#if OIC_CLICK_COUNT > 0
    for (size_t i = 0; i < OIC_CLICK_COUNT; i++) {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "id", OIC_CLICKS[i].id);
        cJSON_AddStringToObject(c, "name", OIC_CLICKS[i].name);
        cJSON_AddItemToArray(list, c);
    }
#else
    (void)list;
#endif
    char *js = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return js;
}
