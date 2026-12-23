/* Voir box_state.h. */
#include "box_state.h"

#include <stdio.h>

#include <freertos/FreeRTOS.h>
#include <esp_netif.h>
#include <esp_timer.h>

#include "radio.h"         /* radio_last_tx_radio, radio_last_rx_radio */
#include "shutters.h"      /* SH_ID_LEN, shutters_motion */
#include "wifi_bridge.h"

_Static_assert(BOX_NAME_LEN == SH_ID_LEN, "le nom d'un volet doit tenir tel quel");

/* Ecrit par la tache qui envoie ou qui recoit, lu par celle qui demande une valeur. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static box_state_t s_box;

/* Adresse a joindre : celle du reseau de la maison, sinon celle du point d'acces. "" si aucune. */
static void read_ip(char *out, size_t cap) {
    static const char *const IFKEYS[] = { "WIFI_STA_DEF", "WIFI_AP_DEF" };   /* cles d'esp_netif par defaut */
    out[0] = 0;
    for (size_t i = 0; i < sizeof IFKEYS / sizeof IFKEYS[0]; i++) {
        esp_netif_t *n = esp_netif_get_handle_from_ifkey(IFKEYS[i]);
        esp_netif_ip_info_t info;
        if (n && esp_netif_get_ip_info(n, &info) == ESP_OK && info.ip.addr) {
            snprintf(out, cap, IPSTR, IP2STR(&info.ip));
            return;
        }
    }
}

/* Position et sens du volet du dernier ordre. Prend le LOCK des volets un instant. */
static void read_motion(box_state_t *s) {
    int pct = -1, dir = 0;
    if (shutters_motion(s->cmd_name, &pct, &dir) != 0) return;
    s->shutter.closed_pct = pct;
    s->shutter.move = box_move_from_dir(dir);
}

void box_state(box_state_t *s) {
    portENTER_CRITICAL(&s_lock);
    *s = s_box;
    portEXIT_CRITICAL(&s_lock);
    if (wifi_bridge_is_connected())     s->net = BOX_NET_CONNECTED;
    else if (wifi_bridge_in_fallback()) s->net = BOX_NET_FALLBACK;
    else if (wifi_bridge_ap_active())   s->net = BOX_NET_SETUP;
    else                                s->net = BOX_NET_SEARCHING;
    read_ip(s->ip, sizeof s->ip);
    strlcpy(s->host, wifi_bridge_hostname(), sizeof s->host);
    if (s->has_cmd) read_motion(s);
}

/* Commun a l'ordre du boitier et a l'appui d'une telecommande associee. radio : celle par ou il est passe. */
static void note_shutter(const char *id, box_action_t a, int value, int radio, box_origin_t origin) {
    time_t t = time(NULL);   /* hors de la section critique : time() prend un verrou */
    uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000);
    portENTER_CRITICAL(&s_lock);
    strlcpy(s_box.cmd_name, id, sizeof s_box.cmd_name);
    s_box.action = a;
    s_box.value = value;
    s_box.cmd_time = t;
    s_box.cmd_uptime_s = up;
    s_box.has_cmd = true;
    s_box.shutter.radio = radio;
    s_box.shutter.origin = origin;
    s_box.shutter.closed_pct = -1;          /* relue a la demande (shutters_motion) */
    s_box.shutter.move = BOX_MOVE_STILL;
    portEXIT_CRITICAL(&s_lock);
}

void box_note_command(const char *id, const char *cmd_name, int value) {
    box_action_t a = box_action_from_cmd(cmd_name);
    if (a == BOX_ACTION_NONE || !id) return;
    note_shutter(id, a, value, radio_last_tx_radio(), BOX_ORIGIN_TX);   /* l'ordre vient de partir (shutters_cmd_synced) : sa radio */
}

void box_note_remote(const char *id, box_action_t action) {
    if (!id || !id[0]) return;
    note_shutter(id, action, 0, radio_last_rx_radio(), BOX_ORIGIN_RX);   /* la radio qui vient de recevoir l'appui */
}

void box_note_frame(const box_frame_t *f) {
    if (!f) return;
    time_t t = time(NULL);   /* hors de la section critique : time() prend un verrou */
    uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000);
    portENTER_CRITICAL(&s_lock);
    s_box.frame = *f;
    s_box.frame_time = t;
    s_box.frame_uptime_s = up;
    portEXIT_CRITICAL(&s_lock);
}
