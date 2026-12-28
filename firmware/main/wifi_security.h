/* Echange de securite Wi-Fi refuse : quand passer en WPA2 simple. Pur, eprouve par test/net-watch.
 *
 * Mesure du 27/12/2026, chez un utilisateur dont la Freebox Pop venait d'etre changee : la carte trouve
 * la box, s'associe, puis l'echange de clefs echoue, raison 17 a chaque essai. La box annonce alors une
 * securite que la pile Wi-Fi ne relit pas a l'identique. En WPA2 simple (sans trames de gestion
 * protegees, donc sans WPA3), il n'y a plus rien a comparer.
 *
 * Une seule fois par demarrage : si le WPA2 simple echoue aussi, le mode secours prend le relais. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* WIFI_REASON_IE_IN_4WAY_DIFFERS d'ESP-IDF (egalite verifiee a la compilation dans wifi_bridge.c). */
#define WIFI_SEC_REASON_MISMATCH 17

static inline bool wifi_sec_wants_wpa2(uint8_t reason, bool already_wpa2) {
    return reason == WIFI_SEC_REASON_MISMATCH && !already_wpa2;
}
