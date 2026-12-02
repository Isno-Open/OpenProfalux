#pragma once
/* sched_task : la programmation horaire dans le boitier (stockage, tache, API, sauvegarde).
 * Les decisions (jours, rattrapage, une fois par jour, simulation de presence) sont dans l'unite
 * pure sched.c. Voir firmware/README.md, « Programmation horaire ». */
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "esp_err.h"
#include "sched.h"

/* Charge les horaires (NVS cfg/sched) et lance la tache. Apres shutters_init(). */
void   sched_start(void);

/* GET /api/sched : heure du boitier, reglages, programmes (heure du jour, deja faits, cible
 * trouvee) et prochain declenchement. A liberer (free). Le meme texte part, retenu, sur sched/list (portail).
 * SCHED_STATUS_JSON_MAX : sa longueur au plus (zero final non compris), pour 16 programmes dont chaque champ a sa
 * plus longue ecriture (cibles de 23 caracteres de controle, 6 octets chacun une fois echappes). Le banc
 * firmware/test/sched-list mesure ce pire cas et refuse un depassement ; shutters.c verifie a la compilation que
 * sched/list entre alors dans les files d'emission. Un texte plus long n'est jamais rendu (NULL, journalise). */
#define SCHED_STATUS_JSON_MAX 5120
char  *sched_status_json(void);

/* POST /api/sched : remplace tout (presence, ecart, programmes), controle par sched_check, en tout
 * ou rien : rien n'est applique si l'ecriture en NVS echoue. err recoit la raison, en clair. */
typedef enum {
    SCHED_SET_OK = 0,           /* enregistre et applique */
    SCHED_SET_REFUSED = -1,     /* refuse a la saisie (HTTP 400) : rien n'a change */
    SCHED_SET_NOT_SAVED = -2,   /* memoire ou NVS en erreur (HTTP 500) : rien n'a change */
} sched_set_rc_t;
sched_set_rc_t sched_set_json(const char *body, char *err, size_t errlen);

/* Commandes ciblees (HA, portail) : la simulation de presence, ou un programme (index 0..n-1) active ou non,
 * sans renvoyer toute la liste. Le meme chemin que sched_set_json : ecrit en NVS, puis applique, puis previent.
 * Activer un programme recontrole sa cible. */
sched_set_rc_t sched_set_presence(bool on, char *err, size_t errlen);
sched_set_rc_t sched_set_program_on(int idx, bool on, char *err, size_t errlen);

/* Copie des horaires en vigueur (progs : SCHED_MAX places) ; rend le nombre de programmes. Prend le verrou des
 * horaires : jamais en tenant celui des volets (voir sched_task.c). */
int sched_snapshot(sched_prog_t *progs, sched_opts_t *o);

/* Prevenu apres chaque changement applique : enregistrement (API, MQTT), commande ciblee, restauration. La
 * restauration le declenche SOUS le verrou des volets : le rappel ne doit en prendre aucun (poser une demande). */
typedef void (*sched_change_cb_t)(void);
void sched_set_change_cb(sched_change_cb_t cb);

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
