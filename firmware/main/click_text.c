/* Voir click_text.h. */
#include "click_text.h"

#include <stdio.h>
#include <string.h>

#include "cover_attrs.h"   /* cover_slug : la seule regle de slug */
#include "json_out.h"

#define CLICK_PREFIX "click."
#define SLUG_MAX 40
#define HA_DEVICE "openprofalux"   /* l'appareil commun des boitiers dans HA (shutters.c) */

void click_entity_slug(const oic_entity_t *e, char *out, size_t cap) {
    const char *name = strncmp(e->name, CLICK_PREFIX, sizeof CLICK_PREFIX - 1) == 0 ? e->name + sizeof CLICK_PREFIX - 1 : e->name;
    cover_slug(out, cap, name);
}

static bool fits(int n, size_t cap) { return n > 0 && (size_t)n < cap; }

bool click_topic(const char *device, const oic_entity_t *e, char *out, size_t cap) {
    char slug[SLUG_MAX] = "status";
    if (e) click_entity_slug(e, slug, sizeof slug);
    return fits(snprintf(out, cap, "openprofalux/%s/click/%s", device, slug), cap);
}

/* Identifiant unique : le boitier et la mesure, sans espace ni accent. */
static bool unique_id(const char *device, const oic_entity_t *e, char *out, size_t cap) {
    char box[SLUG_MAX], slug[SLUG_MAX];
    cover_slug(box, sizeof box, device);
    click_entity_slug(e, slug, sizeof slug);
    return fits(snprintf(out, cap, "openprofalux_%s_click_%s", box, slug), cap);
}

bool click_config_topic(const char *device, const oic_entity_t *e, char *out, size_t cap) {
    char uid[CLICK_TOPIC_MAX];
    return unique_id(device, e, uid, sizeof uid) && fits(snprintf(out, cap, "homeassistant/sensor/%s/config", uid), cap);
}

static void availability(json_out_t *j, const char *topic) {
    json_out_obj_begin(j, NULL);
    json_out_str(j, "topic", topic);
    json_out_obj_end(j);
}

size_t click_config(const char *device, const char *label, const oic_click_t *click, const oic_entity_t *e, char *out, size_t cap) {
    char topic[CLICK_TOPIC_MAX], status[CLICK_TOPIC_MAX], box[CLICK_TOPIC_MAX], uid[CLICK_TOPIC_MAX], sub[CLICK_TOPIC_MAX], name[80];
    if (!click_topic(device, e, topic, sizeof topic) || !click_topic(device, NULL, status, sizeof status)
        || !unique_id(device, e, uid, sizeof uid) || !fits(snprintf(box, sizeof box, "openprofalux/%s/status", device), sizeof box)) return 0;
    char slug[SLUG_MAX];
    cover_slug(slug, sizeof slug, device);
    if (!fits(snprintf(sub, sizeof sub, "openprofalux_%s_click", slug), sizeof sub)) return 0;
    snprintf(name, sizeof name, "%s, %s", label, click->name);
    json_out_t j;
    json_out_init(&j, out, cap);
    json_out_obj_begin(&j, NULL);
    json_out_str(&j, "name", e->label_fr);
    json_out_str(&j, "unique_id", uid);
    json_out_str(&j, "object_id", uid);
    json_out_str(&j, "state_topic", topic);
    if (OIC_DEVICE_CLASS[e->cls][0]) json_out_str(&j, "device_class", OIC_DEVICE_CLASS[e->cls]);
    if (e->state_class[0]) json_out_str(&j, "state_class", e->state_class);
    if (e->unit[0]) json_out_str(&j, "unit_of_measurement", e->unit);
    if (e->diagnostic) json_out_str(&j, "entity_category", "diagnostic");
    json_out_str(&j, "availability_mode", "all");
    json_out_arr_begin(&j, "availability");   /* online / offline : les valeurs par defaut de HA */
    availability(&j, box);
    availability(&j, status);
    json_out_arr_end(&j);
    json_out_obj_begin(&j, "device");
    json_out_arr_begin(&j, "identifiers");
    json_out_str(&j, NULL, sub);
    json_out_arr_end(&j);
    json_out_str(&j, "name", name);
    json_out_str(&j, "manufacturer", "MikroElektronika");
    json_out_str(&j, "model", click->name);
    json_out_str(&j, "model_id", click->mpn);
    json_out_str(&j, "via_device", HA_DEVICE);
    json_out_obj_end(&j);
    json_out_obj_end(&j);
    size_t n = json_out_end(&j);
    return n == JSON_OUT_BAD || n >= cap ? 0 : n;
}

void click_value(const oic_entity_t *e, float value, char *out, size_t cap) { snprintf(out, cap, "%.*f", e->precision, (double)value); }
