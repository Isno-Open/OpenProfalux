/* La LED d'etat : la decision, sans la puce. Voir status_led.h. */
#include "status_led.h"

#include <stddef.h>

status_led_status_t status_led_derive(status_led_link_t link)
{
    switch (link) {
    case STATUS_LINK_CONNECTED:  return STATUS_WIFI_CONNECTED;
    case STATUS_LINK_CONNECTING: return STATUS_WIFI_CONNECTING;
    case STATUS_LINK_SETUP_AP:   return STATUS_WIFI_SETUP_AP;
    case STATUS_LINK_UNCONFIGURED:
    default:                     return STATUS_WIFI_UNCONFIGURED;
    }
}

/* LA table etat vers couleur : le seul endroit ou le code couleur s'ecrit. */
static const status_led_look_t STATUS_LOOK[STATUS_COUNT] = {
    [STATUS_WIFI_UNCONFIGURED] = { STATUS_LED_COLOR_MAGENTA, STATUS_LED_STEADY },
    [STATUS_WIFI_SETUP_AP]     = { STATUS_LED_COLOR_MAGENTA, STATUS_LED_BLINK },
    [STATUS_WIFI_CONNECTING]   = { STATUS_LED_COLOR_BLUE,    STATUS_LED_BLINK },
    [STATUS_WIFI_CONNECTED]    = { STATUS_LED_COLOR_BLUE,    STATUS_LED_STEADY },
};

/* Et la composition de chaque couleur en canaux. */
static const bool COLOR_CHANNELS[STATUS_LED_COLOR_COUNT][STATUS_LED_CH_COUNT] = {
    [STATUS_LED_COLOR_OFF]     = { [STATUS_LED_CH_RED] = false, [STATUS_LED_CH_GREEN] = false, [STATUS_LED_CH_BLUE] = false },
    [STATUS_LED_COLOR_MAGENTA] = { [STATUS_LED_CH_RED] = true,  [STATUS_LED_CH_GREEN] = false, [STATUS_LED_CH_BLUE] = true },
    [STATUS_LED_COLOR_BLUE]    = { [STATUS_LED_CH_RED] = false, [STATUS_LED_CH_GREEN] = false, [STATUS_LED_CH_BLUE] = true },
};

status_led_look_t status_led_look(status_led_status_t status)
{
    if ((unsigned)status >= STATUS_COUNT) {
        return (status_led_look_t){ STATUS_LED_COLOR_OFF, STATUS_LED_STEADY };
    }
    return STATUS_LOOK[status];
}

bool status_led_color_has(status_led_color_t color, status_led_channel_t ch)
{
    if ((unsigned)color >= STATUS_LED_COLOR_COUNT || (unsigned)ch >= STATUS_LED_CH_COUNT) {
        return false;
    }
    return COLOR_CHANNELS[color][ch];
}

status_led_color_t status_led_color_at(status_led_look_t look, uint32_t now_ms)
{
    if (look.rhythm == STATUS_LED_BLINK && (now_ms / STATUS_LED_BLINK_HALF_MS) % 2u == 1u) {
        return STATUS_LED_COLOR_OFF;
    }
    return look.color;
}

bool status_led_rx_flash_step(status_led_rx_flash_t *f, status_led_status_t status, bool rx,
                              uint32_t now_ms)
{
    if (f->guarded && now_ms - f->start_ms >= STATUS_LED_RX_GUARD_MS) {
        f->guarded = false;
    }
    if (status != STATUS_WIFI_CONNECTED) {
        return false;   /* seulement en bleu fixe : un autre etat garde sa propre apparence */
    }
    if (rx && !f->guarded) {
        f->guarded = true;
        f->start_ms = now_ms;
    }
    return f->guarded && now_ms - f->start_ms < STATUS_LED_RX_DIP_MS;
}

uint32_t status_led_duty(bool lit, unsigned brightness_pct, bool active_high, uint32_t duty_full)
{
    if (brightness_pct > 100u) {
        brightness_pct = 100u;
    }
    /* Le temps ou la LED brille, arrondi au plus proche. */
    uint32_t on = lit ? (uint32_t)(((uint64_t)duty_full * brightness_pct + 50u) / 100u) : 0u;
    /* Allumee a l'etat bas : la broche est BASSE pendant `on`, haute le reste. */
    return active_high ? on : duty_full - on;
}

uint32_t status_led_channel_duty(status_led_color_t color, status_led_channel_t ch,
                                 unsigned brightness_pct, bool active_high, uint32_t duty_full)
{
    return status_led_duty(status_led_color_has(color, ch), brightness_pct, active_high, duty_full);
}

const char *status_led_status_str(status_led_status_t status)
{
    switch (status) {
    case STATUS_WIFI_UNCONFIGURED: return "Wi-Fi non configure (magenta fixe)";
    case STATUS_WIFI_SETUP_AP:     return "point d'acces de configuration (magenta clignotant)";
    case STATUS_WIFI_CONNECTING:   return "connexion Wi-Fi (bleu clignotant)";
    case STATUS_WIFI_CONNECTED:    return "connecte (bleu fixe)";
    default:                       return "inconnu";
    }
}
