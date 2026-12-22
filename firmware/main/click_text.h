#pragma once
/* Ce que la carte Click du mikroBUS dit a Home Assistant : topics et annonces, en texte.
 * Unite PURE (json_out et les tables engendrees d'OpenIsnoClick) : testee sur PC, firmware/test/click. */
#include <stdbool.h>
#include <stddef.h>

#include "oic.h"

#define CLICK_TOPIC_MAX   128
#define CLICK_CONFIG_MAX  900
#define CLICK_VALUE_MAX   16

/* Nom de l'entite sans le prefixe « click. », et '.' remplace par '_' : bon pour un topic et un unique_id. */
void click_entity_slug(const oic_entity_t *e, char *out, size_t cap);
/* openprofalux/<boitier>/click/<mesure>, ou .../click/status si e est NULL. Le nom du boitier y est : deux
 * boitiers sur le meme broker ont chacun leur lumiere. false si ca ne tient pas. */
bool click_topic(const char *device, const oic_entity_t *e, char *out, size_t cap);
/* Topic de decouverte HA de cette mesure. */
bool click_config_topic(const char *device, const oic_entity_t *e, char *out, size_t cap);
/* Annonce HA. La Click est un sous-appareil du boitier ; la mesure est indisponible si le boitier OU la Click ne
 * repond plus. label : nom du boitier affiche dans HA. Rend la longueur, 0 si ca ne tient pas. */
size_t click_config(const char *device, const char *label, const oic_click_t *click, const oic_entity_t *e, char *out, size_t cap);
/* La valeur a la precision declaree. */
void click_value(const oic_entity_t *e, float value, char *out, size_t cap);
