/* Adresse du broker dans la sauvegarde : sans les identifiants qu'une adresse peut porter
 * (mqtt://user:pass@hote:1883 -> mqtt://hote:1883). Le fichier se partage, le mot de passe n'y va jamais. Pur. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* Tailles des reglages du broker en NVS (cfg/mqtt_uri, cfg/mqtt_user), zero final compris. */
#define MQTT_URI_MAX  160
#define MQTT_USER_MAX 128

static inline bool mqtt_uri_public(const char *uri, char *out, size_t n) {
    const char *scheme = uri ? strstr(uri, "://") : NULL;
    const char *host = scheme ? scheme + 3 : uri;
    const char *at = host ? strrchr(host, '@') : NULL;   /* le DERNIER : un mot de passe peut contenir un @ */
    if (at) host = at + 1;
    if (!host || !*host || !out || n == 0) return false;
    const int w = snprintf(out, n, "%.*s%s", scheme ? (int)(scheme + 3 - uri) : 0, uri, host);
    return w > 0 && (size_t)w < n;
}
