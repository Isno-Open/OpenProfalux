#ifndef WIFI_BRIDGE_H
#define WIFI_BRIDGE_H
#include <stdbool.h>
int  wifi_bridge_init(void);
/* Fuseau horaire local (Europe/Paris), a poser au demarrage, avant tout ce qui lit l'heure locale. */
void wifi_bridge_set_local_time_zone(void);
/* Relance le Wi-Fi en WPA2 simple si la box vient de refuser l'echange de securite. A appeler d'une tache. */
void wifi_bridge_apply_security(void);
int  wifi_bridge_start_sta(const char *ssid, const char *pass);
int  wifi_bridge_start_softap(const char *ssid, const char *pass);
/* Mode secours : point d'acces de configuration ouvert ET client qui continue de chercher le
 * reseau configure par wifi_bridge_start_sta (30 s entre deux essais, 5 min si un appareil
 * est connecte au point d'acces). on_back est appele quand le client obtient une adresse IP. */
int  wifi_bridge_start_fallback(const char *ap_ssid, void (*on_back)(void));
/* Reseau filaire : defini uniquement sur une carte qui declare un bloc "ethernet"
 * (BOARD_HAS_ETHERNET). L'appelant ne l'invoque que sous cette garde. */
int  wifi_bridge_start_eth(void);
bool wifi_bridge_in_fallback(void);
/* Redemarrages du garde-fou reseau (passerelle muette, Wi-Fi associe : voir net_watch.h) depuis la
 * derniere mise sous tension. Garde en memoire RTC : le demarrage suivant sait pourquoi il a eu lieu. */
unsigned wifi_bridge_net_reboots(void);
/* Un echange vient d'aboutir avec un broker (local ou cloud) : le reseau repond. Le garde-fou s'en
 * contente pour la sonde suivante au lieu de pinguer la passerelle (voir gateway_answers). */
void wifi_bridge_note_traffic(void);
bool wifi_bridge_ap_active(void);   /* point d'acces (config ou secours) actif : portail captif */
/* Nom mDNS du boitier (sans .local), fixe au demarrage par main.c ; affiche par l'UI. */
void        wifi_bridge_set_hostname(const char *host);
const char *wifi_bridge_hostname(void);
bool wifi_bridge_is_connected(void);
int  wifi_bridge_rssi(void);
void wifi_bridge_get_ip(char *buf, int len);
#endif
