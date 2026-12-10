#pragma once
/* improv_serial : le Wi-Fi donne a la carte par son cable USB, depuis la page d'installation.
 *
 * Une fois le firmware ecrit, l'outil de la page (ESP Web Tools) interroge la carte sur son port
 * serie, en protocole Improv (improv_codec.h) : qui es-tu, quels reseaux vois-tu, voici le Wi-Fi.
 * La carte range le reseau recu dans son reglage, redemarre pour le rejoindre par le chemin
 * habituel, puis rend son adresse, que la page affiche. Le client n'a ni point d'acces a
 * rejoindre, ni adresse a chercher.
 *
 * Liaison : le port serie de la console (UART0), celui des cartes a convertisseur USB-serie.
 * Les cartes dont l'USB est celui de la puce (ESP32-S3, ESP32-C3 sans convertisseur) ne sont
 * pas encore servies : voir firmware/test/improv/README.md.
 */
#include <stdbool.h>

/* A appeler une fois, apres wifi_bridge_init() : la carte repond des lors aux demandes. */
void improv_serial_start(void);

/* A appeler une fois la tentative reseau du demarrage terminee. Si ce demarrage fait suite a un
 * Wi-Fi recu par le cable, c'est ici que la carte dit a la page s'il a marche, et son adresse. */
void improv_serial_boot_done(bool connected);
