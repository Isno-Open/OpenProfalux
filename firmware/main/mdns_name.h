#pragma once
/* mdns_name : nom d'hote mDNS du boitier (<nom>.local).
 *
 * Deux boitiers sur un meme reseau ne doivent pas se disputer le meme nom. Regle :
 *   - nom de boitier choisi par l'utilisateur (cfg/device) -> ce nom, nettoye ;
 *   - sinon, le nom FIGE au premier demarrage avec ce firmware (cle NVS) : openprofalux pour un
 *     boitier deja installe (adresse inchangee), openprofalux-xxxx pour un boitier neuf (xxxx =
 *     2 derniers octets de la MAC du point d'acces, comme son SSID OpenProfalux_XXXX).
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC, cf firmware/test/mdns-name. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MDNS_NAME_MAX 32   /* longueur max du nom, sans le NUL */
/* Nom d'appareil par defaut (prefixe des topics HA, identite de l'appareil HA, nom mDNS d'un boitier deja
 * installe) et nom affiche a sa place dans Home Assistant. Declares une fois : main.c, shutters.c et
 * mdns_name.c s'y referent au lieu de comparer a une chaine ecrite a la main. */
#define DEVICE_NAME_DEFAULT  "openprofalux"
#define DEVICE_LABEL_DEFAULT "OpenProfalux"

/* Nettoie un nom en nom d'hote : minuscules, a-z et 0-9 gardes, tout autre caractere devient un
 * tiret, pas de tiret en tete, en queue ni double, tronque a MDNS_NAME_MAX. cap >= 2.
 * Rend la longueur (0 si aucun caractere valide). */
size_t mdns_name_sanitize(const char *in, char *out, size_t cap);

/* Nom par defaut d'un boitier neuf : "openprofalux-xxxx" (mac[4], mac[5] en hexa minuscule). */
void mdns_name_default(const uint8_t mac[6], char *out, size_t cap);

/* true si le nom de boitier est un nom par defaut (vide, "openprofalux", "volet_test", sans tenir
 * compte des majuscules) : il ne vaut pas choix de l'utilisateur. */
bool mdns_name_is_default_device(const char *device);

/* Identifiant annonce par le service _openprofalux._tcp (TXT id) : la MAC STATION en 12 caracteres
 * hexadecimaux minuscules, fixe meme apres un effacement complet. Station, et non point d'acces :
 * c'est celle qu'affiche la liste DHCP de la box (reservation d'adresse). Le SSID OpenProfalux_XXXX
 * et le nom par defaut openprofalux-xxxx prennent, eux, la MAC du point d'acces (station + 1) :
 * id et nom different donc d'une unite sur le dernier octet. cap >= 13. */
void mdns_name_id(const uint8_t sta_mac[6], char *out, size_t cap);

/* Nom a figer au premier demarrage : "openprofalux" si le boitier etait deja installe (un Wi-Fi
 * enregistre), sinon le nom par defaut a suffixe. */
void mdns_name_first_boot(bool already_installed, const uint8_t mac[6], char *out, size_t cap);
