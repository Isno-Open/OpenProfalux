/* Voir entities.h. Les enums de display_view.h ont l'ordre des `values` d'entities.yaml : le banc le verifie. */
#include "entities.h"

#include <stdio.h>
#include <string.h>

#define FULLY 100

static bool number(oic_value_t *out, float v) { out->number = v; return true; }
static bool text(oic_value_t *out, const char *t) {
    if (!t || !t[0]) return false;
    snprintf(out->text, sizeof out->text, "%s", t);
    return true;
}
/* Un instant : l'heure si l'horloge est reglee, et un nombre qui change avec lui, jamais 0. */
static bool moment(oic_value_t *out, time_t at, uint32_t uptime_s) {
    struct tm t;
    if (at >= DISPLAY_CLOCK_VALID_EPOCH && localtime_r(&at, &t)) strftime(out->text, sizeof out->text, "%H:%M", &t);
    return number(out, (float)uptime_s + 1);
}
static const char *band(const entities_state_t *s, int radio) {
    return radio >= 0 && radio < s->radio_count ? s->radios[radio].band : NULL;
}

static bool radio_value(const entities_state_t *s, const char *name, oic_value_t *out) {
    for (int i = 0; i < s->radio_count; i++) {
        const size_t n = strlen(s->radios[i].band);
        if (strncmp(name, s->radios[i].band, n) != 0 || name[n] != '.') continue;
        const char *what = name + n + 1;
        if (strcmp(what, "rssi") == 0) return s->radios[i].heard && number(out, s->radios[i].dbm);
        if (strcmp(what, "ready") == 0) return number(out, s->radios[i].ready);
        if (strcmp(what, "frequency") == 0) return number(out, (float)s->radios[i].khz / 1000);
    }
    return false;
}
static bool frame_value(const entities_state_t *s, const char *name, oic_value_t *out) {
    const display_frame_t *f = &s->box.frame;
    if (!f->has) return false;
    if (strcmp(name, "time") == 0) return moment(out, s->box.frame_time, s->box.frame_uptime_s);
    if (strcmp(name, "band") == 0) return text(out, band(s, f->radio));
    if (strcmp(name, "protocol") == 0) return number(out, f->proto);
    if (strcmp(name, "shutter") == 0) return text(out, f->name);
    if (strcmp(name, "action") == 0) return number(out, f->action);
    if (strcmp(name, "button") == 0) return number(out, f->button);
    if (strcmp(name, "rssi") == 0) return number(out, f->rssi_dbm);
    return false;
}
static bool order_value(const entities_state_t *s, const char *name, oic_value_t *out) {
    const display_shutter_t *v = &s->box.shutter;
    if (!s->box.has_cmd) return false;
    if (strcmp(name, "time") == 0) return moment(out, s->box.cmd_time, s->box.cmd_uptime_s);
    if (strcmp(name, "shutter") == 0) return text(out, s->box.cmd_name);
    if (strcmp(name, "action") == 0) return number(out, s->box.action);
    if (strcmp(name, "origin") == 0) return number(out, v->origin);
    if (strcmp(name, "band") == 0) return text(out, band(s, v->radio));
    if (strcmp(name, "opening") == 0) return v->closed_pct >= 0 && number(out, (float)(FULLY - v->closed_pct));   /* le firmware compte la fermeture */
    if (strcmp(name, "move") == 0) return number(out, v->move);
    return false;
}
static bool network_value(const entities_state_t *s, const char *name, oic_value_t *out) {
    if (strcmp(name, "state") == 0) return number(out, s->box.net);
    if (strcmp(name, "address") == 0) return text(out, s->box.ip);
    if (strcmp(name, "host") == 0) return text(out, s->box.host);
    if (strcmp(name, "rssi") == 0) return s->rssi < 0 && number(out, (float)s->rssi);
    return false;
}

bool entities_value(const entities_state_t *s, const char *entity, oic_value_t *out) {
    static const struct { const char *family; bool (*value)(const entities_state_t *, const char *, oic_value_t *); } FAMILIES[] = {
        { "radio.", radio_value }, { "rx.last.", frame_value }, { "order.", order_value }, { "network.", network_value },
    };
    for (size_t i = 0; i < sizeof FAMILIES / sizeof FAMILIES[0]; i++) {
        const size_t n = strlen(FAMILIES[i].family);
        if (strncmp(entity, FAMILIES[i].family, n) == 0) return FAMILIES[i].value(s, entity + n, out);
    }
    return false;
}
