#pragma once
/* Le WiFi depose par le launcher ISNO.
 *
 * Sur une carte ISNO, c'est le launcher qui recoit le WiFi du client. Quand il
 * lance OpenProfalux, il le depose dans un espace NVS convenu, pour que le client
 * ne le saisisse pas deux fois. Le contrat appartient au launcher (son
 * isno_core/wifi_share.h, decrit dans docs/WIFI-PARTAGE.md) ; les trois noms
 * ci-dessous en sont la copie, ce sont des valeurs sur le fil.
 *
 * Regle : le reglage du boitier PRIME. Ce module n'est consulte que si le boitier
 * n'a aucun reseau a lui ; il recopie alors le reseau depose dans le reglage du
 * boitier, qui le garde ensuite comme s'il avait ete saisi dans sa page.
 *
 * Sans launcher (carte flashee par USB), l'espace n'existe pas : rien ne change.
 *
 * Ne depend que de la NVS : se compile aussi pour le PC (cible linux d'ESP-IDF),
 * banc dans firmware/test/launcher-wifi.
 */
#include <stdbool.h>
#include <stddef.h>

#define LAUNCHER_WIFI_NS       "isno_wifi"
#define LAUNCHER_WIFI_KEY_SSID "ssid"
#define LAUNCHER_WIFI_KEY_PASS "pass"

/* Bornes du 802.11 : SSID de 1 a 32 octets, clef de 8 a 64 (vide = reseau ouvert).
 * Les tampons qui les portent font donc 33 et 65 octets. */
#define WIFI_SSID_BUF 33
#define WIFI_PASS_BUF 65

/* Ou le boitier range SON reseau : espace et clefs lus par main.c, ecrits par la page. */
#define CFG_NS            "cfg"
#define CFG_KEY_WIFI_SSID "wifi_ssid"
#define CFG_KEY_WIFI_PASS "wifi_pass"

/*
 * Si `ssid` est vide (le boitier n'a pas de reseau) et que le launcher en a depose
 * un valide, le recopie dans `ssid`/`pass` ET dans le reglage du boitier.
 * Rend vrai si un reseau a ete repris. Ne touche a rien dans tous les autres cas.
 * `ssid` doit faire WIFI_SSID_BUF octets, `pass` WIFI_PASS_BUF.
 */
bool launcher_wifi_adopt(char *ssid, char *pass);
