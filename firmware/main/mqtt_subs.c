/* Abonnements regroupes : voir mqtt_subs.h. */
#include "mqtt_subs.h"
#include <stdbool.h>
#include <string.h>

int mqtt_sub_pack(const char *prefix, const char *const *suffix, int count, int from,
                  char *buf, size_t cap, const char **out, int out_max, int *packed) {
    *packed = 0;
    if (from < 0 || from >= count) return count;
    size_t plen = strlen(prefix), used = 0, wire = 0;
    int i = from;
    while (i < count && *packed < out_max) {
        size_t len = plen + strlen(suffix[i]);
        bool fits = used + len + 1 <= cap && wire + MQTT_SUB_WIRE(len) <= MQTT_SUB_PACKET_MAX;
        if (!fits) {
            if (*packed == 0) return -1;   /* un sujet qui ne tient pas seul : jamais envoye, on le dit */
            break;
        }
        memcpy(buf + used, prefix, plen);
        strcpy(buf + used + plen, suffix[i]);
        out[(*packed)++] = buf + used;
        used += len + 1;
        wire += MQTT_SUB_WIRE(len);
        i++;
    }
    return i;
}
