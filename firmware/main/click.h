#pragma once
/* La carte Click du mikroBUS (OpenIsnoClick, sous-module click/) : elle se reconnait toute seule, son pilote se
 * telecharge, ses mesures partent dans Home Assistant et s'affichent dans l'interface.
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

/* « auto », « none », ou un id de Click (minuscules, chiffres, tirets). */
bool click_choice_ok(const char *choice);
/* Met le reglage en service. Peut attendre la fin d'une lecture ou d'un telechargement (quelques secondes). */
void click_apply(const char *choice, bool display_on);
/* Le boitier a une adresse : la recherche peut aller lire l'index des pilotes. */
void click_network_ready(void);
/* GET /api/click, a liberer : reglage, etat, mesures. NULL sans memoire. */
char *click_status_json(void);
/* GET /api/click/catalog, a liberer : les Click publiees qui marchent sur cette carte, lues chez GitHub a l'instant.
 * NULL si l'index n'a pas pu etre lu. */
char *click_catalog_json(void);

/* Pour shutters.c, qui tient la connexion MQTT : annonces HA, etat et dernieres mesures. device : nom du boitier
 * dans les topics ; label : son nom dans HA. Appele par la tache d'annonces, jamais sous le verrou des volets. */
void click_publish_all(const char *device, const char *label);
