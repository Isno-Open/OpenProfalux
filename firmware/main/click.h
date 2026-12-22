#pragma once
/* La carte Click du mikroBUS : tout est dans OpenIsnoClick (sous-module click/, oic_service.h). Ici, ce que ce
 * firmware lui prete : la connexion MQTT, le tour de TLS, les noms du boitier.
 *
 * Une seule place sur le mikroBUS : l'ecran (display.h), qui ne se reconnait pas, passe avant. Tant qu'il est
 * active, aucune Click n'est cherchee. */
#include <stdbool.h>

#include "oic_service.h"

/* Reglage : cle NVS du namespace cfg et champ de /api/config. OIC_AUTO par defaut (cle absente). */
#define CLICK_NVS_KEY "click"

/* Met le reglage en service. Peut attendre la fin d'une lecture ou d'un telechargement (quelques secondes). */
void click_apply(const char *choice, bool display_on);
