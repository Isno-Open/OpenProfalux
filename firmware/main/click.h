#pragma once
/* La carte Click du mikroBUS (OpenIsnoClick, sous-module click/) : un capteur se reconnait tout seul, ses mesures
 * partent dans Home Assistant et s'affichent dans l'interface.
 *
 * Une seule place sur le mikroBUS : l'ecran (display.h), qui ne se reconnait pas, passe avant. Tant qu'il est
 * active, aucune Click n'est cherchee. */
#include <stdbool.h>

#include "esp_err.h"

/* Reglage : cle NVS du namespace cfg et champ de /api/config. CLICK_CHOICE_AUTO par defaut (cle absente). */
#define CLICK_NVS_KEY      "click"
#define CLICK_CHOICE_AUTO  "auto"
#define CLICK_CHOICE_NONE  "none"
#define CLICK_CHOICE_MAX   32

/* « auto », « none », ou l'id d'une Click proposee sur cette carte. */
bool click_choice_ok(const char *choice);
/* Met le reglage en service, tout de suite. */
void click_apply(const char *choice, bool display_on);
/* GET /api/click, a liberer : reglage, etat, mesures, Click proposees. NULL sans memoire. */
char *click_status_json(void);

/* Pour shutters.c, qui tient la connexion MQTT : annonces HA, etat et dernieres mesures. device : nom du boitier
 * dans les topics ; label : son nom dans HA. Appele par la tache d'annonces, jamais sous le verrou des volets. */
void click_publish_all(const char *device, const char *label);
