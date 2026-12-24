#pragma once
/* La carte Click du mikroBUS : tout est dans OpenIsnoClick (sous-module click/, oic_service.h). Ici, ce que ce
 * firmware lui prete : la connexion MQTT, le tour de TLS, les noms du boitier.
 *
 * Une Click a ecran montre ce que ce firmware sait (entities.yaml) : click.c lui en donne les valeurs. */
#include <stdbool.h>

#include "oic_service.h"

/* Reglage : cle NVS du namespace cfg et champ de /api/config. OIC_AUTO par defaut (cle absente). */
#define CLICK_NVS_KEY "click"

/* Met le reglage en service. Peut attendre la fin d'une lecture ou d'un telechargement (quelques secondes). */
void click_apply(const char *choice);
/* Le boitier a une adresse : la recherche d'une carte peut lire l'index, et la liste des cartes se lit une fois pour
 * toutes (GET /api/click/catalog la rend ensuite aussitot). Ne bloque pas. */
void click_network_ready(void);
