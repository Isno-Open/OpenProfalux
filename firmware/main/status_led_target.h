/*
 * La LED d'etat sur la puce, et le SEUL code d'OpenProfalux qui touche ses broches.
 * La decision (etat, couleur, rapport cyclique) vit dans status_led.h ; ici on la pose sur les
 * broches que la carte DECLARE (board_pins.h, engendre depuis boards/<carte>.json).
 *
 * Avec une LED RGB declaree (`ui.led_rgb`), LEDC possede ses trois canaux des status_led_init.
 * Sans elle (ATOM Lite, cartes de developpement), ces fonctions ne font rien : la carte se
 * comporte comme avant, et ce n'est pas une erreur.
 *
 * Les changements du lien peuvent arriver avant le demarrage de la tache : ils sont retenus
 * et montres des qu'elle demarre.
 */
#ifndef STATUS_LED_TARGET_H
#define STATUS_LED_TARGET_H

#include "status_led.h"

/* Prend les broches de la LED, eteinte. A appeler le plus tot possible : avant lui, seul le
 * materiel decide (sur la Super, R92 allume le rouge). Idempotent. */
void status_led_init(void);

/* Commence a montrer l'etat, jusqu'a l'arret de la carte. */
void status_led_start(void);

/* Le lien reseau a change (wifi_bridge.c, et main.c avant le demarrage du Wi-Fi). */
void status_led_set_wifi(status_led_link_t link);

/* Un appui long vers le launcher commence (true) ou s'arrete (false) : launcher_return.c. */
void status_led_set_return_hold(bool holding);

#endif /* STATUS_LED_TARGET_H */
