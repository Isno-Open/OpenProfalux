#pragma once
/* La valeur des entites de ce firmware (entities.yaml), pour tout ce qui les demande par leur nom : une Click a ecran
 * aujourd'hui. Rien ici ne sait qui les montre, ni comment. Pur, eprouve sur le poste (firmware/test/entities). */
#include "display_view.h"   /* display_state_t : le dernier ordre, la derniere trame, le reseau */
#include "oic_plugin.h"

#define ENTITIES_RADIOS_MAX 3

typedef struct {
    display_state_t box;                  /* dernier ordre, derniere trame, reseau, position du volet de l'ordre */
    int rssi;                             /* Wi-Fi, dBm ; 0 = pas relie */
    struct {
        const char *band;                 /* "868", "433" */
        bool heard;                       /* un niveau vient d'etre publie : la radio ecoute */
        int8_t dbm;
        bool ready;                       /* la puce repond */
        uint32_t khz;
    } radios[ENTITIES_RADIOS_MAX];
    int radio_count;
} entities_state_t;

/* Nombre : tel quel. Enum : le rang dans ses `values`. Binaire : 0 ou 1. Texte : `text`. Faux : pas de valeur. */
bool entities_value(const entities_state_t *s, const char *entity, oic_value_t *out);
