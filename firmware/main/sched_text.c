/* sched_text : voir sched_text.h. */
#include "sched_text.h"
#include "json_out.h"

#include <stdio.h>
#include <string.h>

const char *const SCHED_DAY_TXT[7] = { "lun.", "mar.", "mer.", "jeu.", "ven.", "sam.", "dim." };
const char *const SCHED_ACTION_TXT[SCHED_ACTION_COUNT] = {
    [SCHED_UP] = "ouvrir", [SCHED_DOWN] = "fermer", [SCHED_STOP] = "stop", [SCHED_POS] = "position" };

#define SCHED_DAYS 7
#define SCHED_RANGE_MIN 3   /* au moins trois jours qui se suivent : un intervalle, « lun.-mer. » */

void sched_hhmm(int m, char out[6]) {
    unsigned u = (m < 0) ? 0u : (m >= SCHED_DAY_MINUTES) ? SCHED_DAY_MINUTES - 1u : (unsigned)m;   /* 2 chiffres de chaque cote */
    snprintf(out, 6, "%02u:%02u", (u / 60u) % 24u, u % 60u);
}

/* Ajoute a buf (deja long de *at) ; faux si ca ne tient pas. */
static bool add(char *buf, size_t len, size_t *at, const char *s) {
    int k = snprintf(buf + *at, len - *at, "%s", s);
    if (k < 0 || (size_t)k >= len - *at) return false;
    *at += (size_t)k;
    return true;
}

int sched_days_text(uint8_t days, char *buf, size_t len) {
    if (!buf || !len) return -1;
    size_t at = 0;
    buf[0] = '\0';
    days &= SCHED_ALL_DAYS;
    if (days == SCHED_ALL_DAYS) return add(buf, len, &at, "tous les jours") ? (int)at : -1;
    if (!days) return add(buf, len, &at, "aucun jour") ? (int)at : -1;
    bool first = true;
    for (int d = 0; d < SCHED_DAYS;) {
        if (!(days & (1u << d))) { d++; continue; }
        int end = d;
        while (end + 1 < SCHED_DAYS && (days & (1u << (end + 1)))) end++;
        if (!first && !add(buf, len, &at, ", ")) return -1;
        first = false;
        if (end - d + 1 >= SCHED_RANGE_MIN) {
            if (!add(buf, len, &at, SCHED_DAY_TXT[d]) || !add(buf, len, &at, "-") || !add(buf, len, &at, SCHED_DAY_TXT[end])) return -1;
        } else {
            for (int k = d; k <= end; k++)
                if ((k > d && !add(buf, len, &at, ", ")) || !add(buf, len, &at, SCHED_DAY_TXT[k])) return -1;
        }
        d = end + 1;
    }
    return (int)at;
}

int sched_label(const sched_prog_t *p, char *buf, size_t len) {
    if (!p || !buf || !len || p->action >= SCHED_ACTION_COUNT) return -1;
    char days[SCHED_LABEL_LEN], h[6];
    if (sched_days_text(p->days, days, sizeof(days)) < 0) return -1;
    sched_hhmm(p->minute, h);
    char target[SCHED_TARGET_LEN];
    snprintf(target, sizeof(target), "%.*s", (int)strnlen(p->target, SCHED_TARGET_LEN - 1), p->target);
    int n = p->action == SCHED_POS
        ? snprintf(buf, len, "%s %s %s %u %% %s", days, h, SCHED_ACTION_TXT[p->action], (unsigned)p->value, target)
        : snprintf(buf, len, "%s %s %s %s", days, h, SCHED_ACTION_TXT[p->action], target);
    return (n < 0 || (size_t)n >= len) ? -1 : n;
}

int sched_switch_payload(const char *data, int len) {
    if (!data || len < 0) return -1;
    if ((size_t)len == strlen(SCHED_SWITCH_ON) && !memcmp(data, SCHED_SWITCH_ON, (size_t)len)) return 1;
    if ((size_t)len == strlen(SCHED_SWITCH_OFF) && !memcmp(data, SCHED_SWITCH_OFF, (size_t)len)) return 0;
    return -1;
}

int sched_program_from_topic(const char *rest) {
    if (!rest || rest[0] < '1' || rest[0] > '9') return -1;   /* pas de zero en tete, pas de signe */
    int n = 0, i = 0;
    for (; rest[i] >= '0' && rest[i] <= '9'; i++) {
        n = n * 10 + (rest[i] - '0');
        if (n > SCHED_MAX) return -1;
    }
    if (strcmp(rest + i, SCHED_PROGRAM_SET_SUFFIX)) return -1;
    return n - 1;
}

size_t sched_state_write(const sched_prog_t *progs, int n, const sched_opts_t *o, uint32_t generation, char *buf, size_t cap) {
    json_out_t j;
    json_out_init(&j, buf, cap);
    json_out_obj_begin(&j, NULL);
    json_out_bool(&j, "presence", o->presence);
    json_out_int(&j, "ecart", o->jitter);
    json_out_int(&j, "max", SCHED_MAX);
    json_out_arr_begin(&j, "programmes");
    for (int i = 0; i < n; i++) {
        char label[SCHED_LABEL_LEN];
        if (sched_label(&progs[i], label, sizeof(label)) < 0) { json_out_end(&j); return JSON_OUT_BAD; }
        json_out_obj_begin(&j, NULL);
        json_out_int(&j, "index", i + 1);
        json_out_bool(&j, "actif", progs[i].on);
        json_out_str(&j, "libelle", label);
        json_out_obj_end(&j);
    }
    json_out_arr_end(&j);
    json_out_int(&j, SCHED_JSON_GENERATION, generation);
    json_out_obj_end(&j);
    return json_out_end(&j);
}

size_t sched_ha_switch_write(const sched_ha_switch_t *s, char *buf, size_t cap) {
    json_out_t j;
    json_out_init(&j, buf, cap);
    json_out_obj_begin(&j, NULL);
    json_out_str(&j, "name", s->name);
    json_out_str(&j, "unique_id", s->unique_id);
    json_out_str(&j, "object_id", s->unique_id);
    json_out_str(&j, "command_topic", s->command_topic);
    json_out_str(&j, "state_topic", s->state_topic);
    json_out_str(&j, "value_template", s->value_template);
    json_out_str(&j, "payload_on", SCHED_SWITCH_ON);
    json_out_str(&j, "payload_off", SCHED_SWITCH_OFF);
    json_out_str(&j, "icon", s->icon);
    json_out_str(&j, "availability_topic", s->availability_topic);
    json_out_str(&j, "payload_available", s->payload_available);
    json_out_str(&j, "payload_not_available", s->payload_not_available);
    json_out_obj_begin(&j, "device");
    json_out_arr_begin(&j, "identifiers");
    json_out_str(&j, NULL, s->device_identifier);
    json_out_arr_end(&j);
    json_out_str(&j, "name", s->device_name);
    json_out_str(&j, "manufacturer", s->manufacturer);
    json_out_str(&j, "model", s->model);
    json_out_obj_end(&j);
    json_out_obj_end(&j);
    return json_out_end(&j);
}

void sched_retry_failed(sched_retry_t *r, uint32_t now_ms) {
    if (r->armed) return;   /* un essai attend deja : le delai ne grandit qu'a un echec d'essai */
    r->delay_ms = !r->delay_ms ? SCHED_RETRY_FIRST_MS
                : r->delay_ms >= SCHED_RETRY_MAX_MS / 2 ? SCHED_RETRY_MAX_MS : r->delay_ms * 2;
    r->armed = true;
    r->at_ms = now_ms + r->delay_ms;
}

void sched_retry_done(sched_retry_t *r) { *r = (sched_retry_t){ 0 }; }

bool sched_retry_due(sched_retry_t *r, uint32_t now_ms) {
    if (!r->armed || (int32_t)(now_ms - r->at_ms) < 0) return false;
    r->armed = false;
    return true;
}
