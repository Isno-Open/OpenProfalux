/* La LED d'etat : la decision, sans la puce. Voir status_led.h. */
#include "status_led.h"

#include <stddef.h>

status_led_status_t status_led_derive(status_led_link_t link, status_led_return_t ret)
{
    /* Le geste du client passe avant le Wi-Fi. */
    if (ret == STATUS_RETURN_ACCEPTED) {
        return STATUS_BUTTON_RELEASE;
    }
    if (ret == STATUS_RETURN_HOLDING) {
        return STATUS_BUTTON_HOLD;
    }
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
    [STATUS_BUTTON_HOLD]       = { STATUS_LED_COLOR_MAGENTA, STATUS_LED_BLINK_FAST },
    [STATUS_BUTTON_RELEASE]    = { STATUS_LED_COLOR_MAGENTA, STATUS_LED_STEADY },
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
    if (look.rhythm == STATUS_LED_BLINK_FAST && (now_ms / STATUS_LED_BLINK_FAST_HALF_MS) % 2u == 1u) {
        return STATUS_LED_COLOR_OFF;
    }
    return look.color;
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
    case STATUS_BUTTON_HOLD:       return "appui long vers le launcher (magenta tres rapide)";
    case STATUS_BUTTON_RELEASE:    return "retour au launcher accepte, relacher le bouton (magenta fixe)";
    default:                       return "inconnu";
    }
}
