#pragma once
/* sched_task : la programmation horaire dans le boitier (stockage, tache, API, sauvegarde).
 * Les decisions (jours, rattrapage, une fois par jour, simulation de presence) sont dans l'unite
 * pure sched.c. Voir firmware/README.md, « Programmation horaire ». */
#include <stddef.h>
#include "cJSON.h"
#include "esp_err.h"

/* Charge les horaires (NVS cfg/sched) et lance la tache. Apres shutters_init(). */
void   sched_start(void);

/* GET /api/sched : heure du boitier, reglages, programmes (heure du jour, deja faits, cible
 * trouvee) et prochain declenchement. A liberer (free). */
char  *sched_status_json(void);

/* POST /api/sched : remplace tout (presence, ecart, programmes), controle par sched_check, en tout
 * ou rien : rien n'est applique si l'ecriture en NVS echoue. err recoit la raison, en clair. */
typedef enum {
    SCHED_SET_OK = 0,           /* enregistre et applique */
    SCHED_SET_REFUSED = -1,     /* refuse a la saisie (HTTP 400) : rien n'a change */
    SCHED_SET_NOT_SAVED = -2,   /* memoire ou NVS en erreur (HTTP 500) : rien n'a change */
} sched_set_rc_t;
sched_set_rc_t sched_set_json(const char *body, char *err, size_t errlen);

/* Sauvegarde : *out recoit l'objet « horaires » de l'export, NULL s'il n'y a aucun programme (l'export reste alors
 * identique a l'octet) ; rend -1 si des programmes existent mais que la memoire manque pour les ecrire : la
 * sauvegarde doit alors echouer, et non partir sans eux. Restauration : remplace si present, NULL = inchange.
 * sched_backup_check d'abord, AVANT de toucher a la config : des horaires illisibles font refuser
 * toute la restauration (0 = lisibles ou absents). sched_import ecrit en NVS puis applique : rend
 * l'erreur d'ecriture (ESP_OK si absents). Les deux sont appeles sous le verrou des volets : ils
 * n'en reprennent aucun. */
int       sched_export(cJSON **out);
int       sched_backup_check(const cJSON *h, char *err, size_t errlen);
esp_err_t sched_import(const cJSON *h);
