/* Entite « update » de Home Assistant : voir ha_update.h. */
#include "ha_update.h"

#include <stdio.h>
#include <string.h>

int ha_update_state_json(char *buf, size_t len, const ha_update_state_t *s) {
    const char *inst = (s->installed && s->installed[0]) ? s->installed : "?";
    const char *latest = (s->latest && s->latest[0]) ? s->latest : inst;
    bool busy = s->percent != HA_UPDATE_IDLE;
    char pct[8] = "null";   /* HA attend null hors installation */
    if (busy) snprintf(pct, sizeof(pct), "%d", s->percent);
    int n = snprintf(buf, len,
        "{\"installed_version\":\"%s\",\"latest_version\":\"%s\",\"title\":\"OpenProfalux\","
        "\"release_url\":\"https://github.com/Isno-Open/OpenProfalux/releases\","
        "\"in_progress\":%s,\"update_percentage\":%s}",
        inst, latest, busy ? "true" : "false", pct);
    return (n < 0 || (size_t)n >= len) ? -1 : n;
}

int ha_update_percent(uint32_t written, uint32_t total) {
    if (total == 0) return 0;
    if (written >= total) return HA_UPDATE_PCT_MAX;
    return (int)((uint64_t)written * HA_UPDATE_PCT_MAX / total);
}

bool ha_update_should_publish(int last, int pct) {
    if (last == HA_UPDATE_IDLE) return true;              /* debut : HA passe en « installation » */
    if (pct == HA_UPDATE_PCT_MAX) return last != pct;     /* fin du telechargement, une seule fois */
    return pct >= last + HA_UPDATE_STEP_PCT;
}

ha_install_t ha_install_decide(const char *installed, const char *latest, const char *latest_url, bool busy) {
    if (busy) return HA_INSTALL_BUSY;
    if (!latest_url || !latest_url[0] || !latest || !latest[0]) return HA_INSTALL_AFTER_CHECK;
    if (installed && !strcmp(installed, latest)) return HA_INSTALL_UP_TO_DATE;
    return HA_INSTALL_NOW;
}
