#pragma once
/* Ce que la carte Click du mikroBUS dit a Home Assistant : topics et annonces, en texte.
 * Unite PURE (json_out, cover_slug) : testee sur PC, firmware/test/click. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CLICK_TOPIC_MAX   128
#define CLICK_CONFIG_MAX  900
#define CLICK_VALUE_MAX   24
#define CLICK_SLUG_MAX    24

/* Une mesure, recopiee de la declaration que porte le pilote : celle-ci disparait quand on en charge un autre. */
typedef struct {
    char slug[CLICK_SLUG_MAX];   /* nom sans le prefixe « click. », bon pour un topic et un unique_id */
    char label[48], unit[12], device_class[32], state_class[20];
    uint8_t precision;
    bool diagnostic;
    float value;                 /* NAN : pas de mesure */
} click_measure_t;

/* « click.illuminance » -> « illuminance ». */
void click_slug(const char *entity_name, char *out, size_t cap);
/* openprofalux/<boitier>/click/<slug>, ou .../click/status si slug est NULL. Le nom du boitier y est : deux
 * boitiers sur le meme broker ont chacun leur lumiere. false si ca ne tient pas. */
bool click_topic(const char *device, const char *slug, char *out, size_t cap);
/* Topic de decouverte HA de cette mesure. */
bool click_config_topic(const char *device, const char *slug, char *out, size_t cap);
/* Annonce HA. La Click est un sous-appareil du boitier ; la mesure est indisponible si le boitier OU la Click ne
 * repond plus. label : nom du boitier affiche dans HA. Rend la longueur, 0 si ca ne tient pas. */
size_t click_config(const char *device, const char *label, const char *click_name, const char *click_mpn, const click_measure_t *m, char *out, size_t cap);
/* La valeur a la precision declaree. */
void click_value(const click_measure_t *m, char *out, size_t cap);
/* La liste des mesures annoncees (« humidity,temperature »), gardee en NVS : HA retient les annonces, il faut
 * savoir effacer celles d'une Click partie, meme apres un redemarrage. */
bool click_listed(const char *list, const char *slug);
bool click_list_add(char *list, size_t cap, const char *slug);
