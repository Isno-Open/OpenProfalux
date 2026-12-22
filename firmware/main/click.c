/* Voir click.h. */
#include "click.h"

#include <stdio.h>
#include <string.h>

#include "cover_attrs.h"   /* cover_slug : la seule regle de slug */
#include "shutters.h"
#include "tls_pool.h"

#define HA_DEVICE "openprofalux"   /* l'appareil commun des boitiers dans HA (shutters.c) */

/* Une poignee de main TLS a la fois (tls_pool.h), comme la verification de mise a jour. */
static bool get(const char *url, oic_sink_t sink, void *ctx) {
    const bool turn = tls_turn_take(TLS_TURN_WAIT_MS);
    const bool ok = oic_https_get(url, sink, ctx);
    if (turn) tls_turn_give();
    return ok;
}
static bool publish(const char *topic, const char *payload) { return shutters_publish(topic, payload, true); }
/* Avant la premiere connexion MQTT, le nom du boitier n'est pas connu : l'annonce generale refera tout. */
static bool box(oic_box_t *b) {
    char device[sizeof b->label], slug[sizeof b->uid - sizeof HA_DEVICE];
    if (!shutters_mqtt_names(device, sizeof device, b->label, sizeof b->label)) return false;
    cover_slug(slug, sizeof slug, device);
    snprintf(b->base, sizeof b->base, "openprofalux/%s", device);
    snprintf(b->availability, sizeof b->availability, "openprofalux/%s/status", device);
    snprintf(b->uid, sizeof b->uid, HA_DEVICE "_%s", slug);
    strlcpy(b->via_device, HA_DEVICE, sizeof b->via_device);
    return true;
}

void click_apply(const char *choice, bool display_on) {
    static const oic_service_host_t HOST = { .get = get, .publish = publish, .announce_soon = shutters_click_changed, .box = box, .nvs_namespace = "cfg" };
    oic_service_apply(&HOST, choice, display_on);
}
