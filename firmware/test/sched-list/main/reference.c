/* Reference du banc : les textes des horaires tels que le firmware les fabriquait AVANT json_out (arbres cJSON,
 * commit 0c2789b : sched_task.c to_json et sched_status_json, shutters.c sched_state_json et
 * announce_sched_switch). Copie FIGEE, adaptee seulement pour prendre ses entrees en parametres : le banc compare
 * la nouvelle ecriture a celle-ci, octet pour octet, sur des listes variees. Ne pas la faire suivre le firmware :
 * un changement voulu du texte se fait des deux cotes, dans le meme commit, et se voit ici. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "reference.h"
#include "sched_text.h"

static cJSON *to_json(const sched_prog_t *progs, int n, const sched_opts_t *o) {
    cJSON *root = cJSON_CreateObject(), *arr = NULL;
    bool ok = root && cJSON_AddBoolToObject(root, "presence", o->presence) && cJSON_AddNumberToObject(root, "ecart", o->jitter)
              && (arr = cJSON_AddArrayToObject(root, "programmes"));
    for (int i = 0; ok && i < n; i++) {
        const sched_prog_t *p = &progs[i];
        char h[6]; sched_hhmm(p->minute, h);
        cJSON *e = cJSON_CreateObject();
        if (!e || !cJSON_AddItemToArray(arr, e)) { cJSON_Delete(e); ok = false; break; }
        ok = cJSON_AddBoolToObject(e, "actif", p->on) && cJSON_AddNumberToObject(e, "jours", p->days)
             && cJSON_AddStringToObject(e, "heure", h) && cJSON_AddStringToObject(e, "cible", p->target)
             && cJSON_AddStringToObject(e, "action", sched_action_word(p->action)) && cJSON_AddNumberToObject(e, "position", p->value)
             && cJSON_AddBoolToObject(e, "varier", p->vary);
    }
    if (!ok) { cJSON_Delete(root); return NULL; }
    return root;
}

char *ref_status_json(const sched_status_t *s) {
    const sched_prog_t *cp = s->progs;
    int n = s->n; sched_opts_t o = s->opts;
    bool synced = s->synced; uint32_t day = s->day; int wday = s->wday, minute = s->minute;
    cJSON *root = to_json(cp, n, &o), *lim = NULL;
    bool ok = root && cJSON_AddBoolToObject(root, "synchro", synced)
              && (lim = cJSON_AddObjectToObject(root, "limites")) && cJSON_AddNumberToObject(lim, "programmes", SCHED_MAX)
              && cJSON_AddNumberToObject(lim, "ecart_min", SCHED_JITTER_MIN) && cJSON_AddNumberToObject(lim, "ecart_max", SCHED_JITTER_MAX)
              && cJSON_AddNumberToObject(lim, "position_max", SCHED_POS_MAX);
    if (ok && synced) {
        char h[6], now[16]; sched_hhmm(minute, h);
        snprintf(now, sizeof(now), "%s %s", SCHED_DAY_TXT[wday], h);
        ok = cJSON_AddStringToObject(root, "maintenant", now) != NULL;
    }
    cJSON *arr = ok ? cJSON_GetObjectItem(root, "programmes") : NULL;
    for (int i = 0; ok && i < n; i++) {
        cJSON *e = cJSON_GetArrayItem(arr, i);
        sched_target_kind_t kind = s->kinds[i];
        ok = e && cJSON_AddNumberToObject(e, "cible_type", kind);
        if (ok && synced && (cp[i].days & (1u << wday))) {
            char h[6]; sched_hhmm(sched_minute_for(&cp[i], i, day, &o, &s->seed), h);
            ok = cJSON_AddStringToObject(e, "aujourdhui", h) && cJSON_AddBoolToObject(e, "fait", s->last[i] == day);
        }
    }
    int d = 0, at = 0;
    int i = ok && synced ? sched_next(cp, n, day, wday, minute, &o, &s->seed, s->last, &d, &at) : -1;
    if (i >= 0) {
        char h[6]; sched_hhmm(at, h);
        cJSON *next = cJSON_AddObjectToObject(root, "prochain");
        ok = next && cJSON_AddNumberToObject(next, "programme", i + 1) && cJSON_AddNumberToObject(next, "dans_jours", d)
             && cJSON_AddStringToObject(next, "jour", SCHED_DAY_TXT[(wday + d) % 7]) && cJSON_AddStringToObject(next, "heure", h);
    }
    char *js = ok ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    return js;
}

char *ref_state_json(const sched_prog_t *progs, int n, const sched_opts_t *o) {
    cJSON *root = cJSON_CreateObject(), *arr = NULL;
    bool ok = root && cJSON_AddBoolToObject(root, "presence", o->presence) && cJSON_AddNumberToObject(root, "ecart", o->jitter)
              && cJSON_AddNumberToObject(root, "max", SCHED_MAX) && (arr = cJSON_AddArrayToObject(root, "programmes"));
    for (int i = 0; ok && i < n; i++) {
        char label[SCHED_LABEL_LEN];
        cJSON *e = cJSON_CreateObject();
        if (!e || !cJSON_AddItemToArray(arr, e)) { cJSON_Delete(e); ok = false; break; }
        ok = sched_label(&progs[i], label, sizeof(label)) >= 0 && cJSON_AddNumberToObject(e, "index", i + 1)
             && cJSON_AddBoolToObject(e, "actif", progs[i].on) && cJSON_AddStringToObject(e, "libelle", label);
    }
    char *js = ok ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    return js;
}

char *ref_ha_switch_json(const sched_ha_switch_t *s) {
    cJSON *c = cJSON_CreateObject(), *dev = NULL, *ids = NULL;
    bool ok = c && cJSON_AddStringToObject(c, "name", s->name) && cJSON_AddStringToObject(c, "unique_id", s->unique_id)
              && cJSON_AddStringToObject(c, "object_id", s->unique_id) && cJSON_AddStringToObject(c, "command_topic", s->command_topic)
              && cJSON_AddStringToObject(c, "state_topic", s->state_topic)
              && cJSON_AddStringToObject(c, "value_template", s->value_template)
              && cJSON_AddStringToObject(c, "payload_on", SCHED_SWITCH_ON) && cJSON_AddStringToObject(c, "payload_off", SCHED_SWITCH_OFF)
              && cJSON_AddStringToObject(c, "icon", s->icon) && cJSON_AddStringToObject(c, "availability_topic", s->availability_topic)
              && cJSON_AddStringToObject(c, "payload_available", s->payload_available)
              && cJSON_AddStringToObject(c, "payload_not_available", s->payload_not_available)
              && (dev = cJSON_AddObjectToObject(c, "device")) && (ids = cJSON_AddArrayToObject(dev, "identifiers"))
              && cJSON_AddItemToArray(ids, cJSON_CreateString(s->device_identifier)) && cJSON_AddStringToObject(dev, "name", s->device_name)
              && cJSON_AddStringToObject(dev, "manufacturer", s->manufacturer) && cJSON_AddStringToObject(dev, "model", s->model);
    char *pl = ok ? cJSON_PrintUnformatted(c) : NULL;
    cJSON_Delete(c);
    return pl;
}
