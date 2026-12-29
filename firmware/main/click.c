/* Voir click.h. */
#include "click.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "box_state.h"
#include "cc1101.h"
#include "cover_attrs.h"   /* cover_slug : la seule regle de slug */
#include "entities.h"
#include "hardware_config.h"
#include "shutters.h"
#include "mqtt_bridge.h"   /* tls_guest_begin */
#include "wifi_bridge.h"

#define STATE_LIFE_US (100 * 1000)   /* une image demande une trentaine de valeurs : toutes du meme instant */
#define HEARD_US      (1000 * 1000)  /* une fenetre d'ecoute dure 250 ms : sans niveau neuf depuis, la radio n'ecoute plus */
#define HA_DEVICE "openprofalux"   /* l'appareil commun des boitiers dans HA (shutters.c) */

/* Le tour TLS et la memoire du cloud, comme la verification de mise a jour (tls_guest_begin). */
static bool get(const char *url, oic_sink_t sink, void *ctx) {
    const tls_guest_t guest = tls_guest_begin();
    const bool ok = oic_https_get(url, sink, ctx);
    tls_guest_end(guest);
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

/* Les radios : le dernier niveau publie par l'ecoute (cc1101_rx_level), jamais une lecture de la puce. */
static void read_radios(entities_state_t *s, int64_t now) {
    static uint32_t seen[ENTITIES_RADIOS_MAX];
    static int64_t heard_at[ENTITIES_RADIOS_MAX];
    cc1101_rx_level_enable(true);   /* quelqu'un le demande : l'ecoute le releve */
    s->radio_count = cc1101_radio_count() < ENTITIES_RADIOS_MAX ? cc1101_radio_count() : ENTITIES_RADIOS_MAX;
    for (int i = 0; i < s->radio_count; i++) {
        uint8_t part = 0xFF, version = 0;
        const uint32_t seq = cc1101_rx_level(i, &s->radios[i].dbm);
        cc1101_radio_info(i, &s->radios[i].band, NULL, &s->radios[i].khz, NULL, NULL, &part, &version);
        s->radios[i].ready = part == 0 && version != 0 && version != 0xFF;
        if (seq != seen[i]) { seen[i] = seq; heard_at[i] = now; }
        s->radios[i].heard = seq && now - heard_at[i] < HEARD_US;
    }
}
/* La valeur d'une de nos entites, pour une Click a ecran. Quelle vue, et quand : c'est l'affaire de son pilote. */
static bool value(const char *entity, oic_value_t *out) {
    static entities_state_t state;   /* a la tache de la Click seule */
    static int64_t read_at;
    const int64_t now = esp_timer_get_time();
    if (!read_at || now - read_at >= STATE_LIFE_US) {
        read_at = now;
        box_state(&state.box);
        state.rssi = wifi_bridge_is_connected() ? wifi_bridge_rssi() : 0;
        read_radios(&state, now);
    }
    return entities_value(&state, entity, out);
}

#define LIST_STACK    2048    /* elle attend : la poignee de main TLS se fait dans la tache du composant (click_cat, 8 Ko). 868 o
                               * mesures le 2026-12-29 ; tout ce qui depasse manque au telechargement lui-meme */
#define LIST_PRIO     2
#define LIST_DELAY_MS 60000   /* apres les connexions MQTT et cloud : elles ont besoin du tour de TLS, la liste peut attendre */
#define LIST_TRIES    3
#define LIST_RETRY_MS 60000   /* au demarrage, l'heure ou le reseau peuvent manquer encore */
static void first_list_task(void *arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(LIST_DELAY_MS));
    for (int i = 0; i < LIST_TRIES; i++) {
        char *list = oic_service_catalog();
        free(list);
        if (list) break;
        vTaskDelay(pdMS_TO_TICKS(LIST_RETRY_MS));
    }
    ESP_LOGI("click", "liste des cartes : pile %u/%u o utilises", (unsigned)(LIST_STACK - uxTaskGetStackHighWaterMark(NULL)), (unsigned)LIST_STACK);
    vTaskDelete(NULL);
}
void click_network_ready(void) {
    static bool started;   /* a la tache des evenements seule */
    oic_network_ready();
    if (!BOARD_HAS_MIKROBUS || started) return;
    started = xTaskCreate(first_list_task, "click_first", LIST_STACK, NULL, LIST_PRIO, NULL) == pdPASS;
}

void click_apply(const char *choice) {
    if (!BOARD_HAS_MIKROBUS) return;   /* rien de la carte Click ne reste alors dans l'image */
    static const oic_service_host_t HOST = { .get = get, .publish = publish, .announce_soon = shutters_click_changed, .box = box, .value = value, .nvs_namespace = "cfg" };
    oic_service_apply(&HOST, choice, false);
    cc1101_rx_level_enable(false);   /* le prochain ecran qui demande un niveau le rallumera (read_radios) */
}
