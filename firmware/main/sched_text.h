#pragma once
/* sched_text : les horaires racontes a Home Assistant et au portail cloud (libelle lisible d'un programme,
 * commandes ciblees recues par MQTT). Une seule definition des mots (jours, actions) : l'interface du
 * boitier, les journaux et HA lisent les memes.
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC, cf firmware/test/sched. */
#include <stdbool.h>
#include <stddef.h>
#include "sched.h"

/* Abreviations des jours (0 = lundi) et verbes des actions (sched_action_t). */
extern const char *const SCHED_DAY_TXT[7];
extern const char *const SCHED_ACTION_TXT[SCHED_ACTION_COUNT];

/* Taille d'un libelle de programme : jours (au pire 7 abreviations), heure, action, position, cible. */
#define SCHED_LABEL_LEN 96

/* « HH:MM » d'une minute du jour, bornee a la journee. out : 6 octets. */
void sched_hhmm(int minute, char out[6]);

/* Jours coches, en clair : « tous les jours », « lun.-ven. », « sam., dim. », « lun., mer., ven. ». Une
 * suite d'au moins trois jours devient un intervalle. Rend la longueur, -1 si buf est trop petit. */
int sched_days_text(uint8_t days, char *buf, size_t len);

/* Libelle d'un programme : « lun.-ven. 07:30 ouvrir Chambre Parents », « tous les jours 21:00 position 30 %
 * Salon ». Rend la longueur, -1 si buf est trop petit (rien de tronque n'est publie). */
int sched_label(const sched_prog_t *p, char *buf, size_t len);

/* Topics des horaires, sous la racine des topics du boitier (« openprofalux/ ») :
 *   sched/state                etat retenu, publie a chaque changement (voir shutters.c) : ce que lit HA
 *   sched/list                 liste complete retenue, le JSON de GET /api/sched (sched_status_json), publiee avec
 *                              sched/state : ce que lit le portail pour afficher et modifier les programmes
 *   sched/set                  la liste entiere, le meme JSON que POST /api/sched
 *   sched/refused              NON retenu : la raison d'un refus de sched/set, en clair (le texte d'un refus de
 *                              POST /api/sched), publiee AVANT la republication de sched/list : le portail sait
 *                              ainsi que la liste republiee n'est pas celle qu'il a envoyee
 *   sched/presence/set         ON | OFF : simulation de presence
 *   sched/program/<n>/set      ON | OFF : programme n (1 = le premier) actif ou non */
#define SCHED_TOPIC_ROOT         "sched/"
#define SCHED_TOPIC_STATE        SCHED_TOPIC_ROOT "state"
#define SCHED_TOPIC_LIST         SCHED_TOPIC_ROOT "list"
#define SCHED_TOPIC_SET          SCHED_TOPIC_ROOT "set"
#define SCHED_TOPIC_REFUSED      SCHED_TOPIC_ROOT "refused"
#define SCHED_TOPIC_PRESENCE_SET SCHED_TOPIC_ROOT "presence/set"
#define SCHED_TOPIC_PROGRAM      SCHED_TOPIC_ROOT "program/"

/* Charge utile d'un interrupteur (HA, portail) : 1 pour « ON », 0 pour « OFF », -1 pour tout le reste. */
#define SCHED_SWITCH_ON  "ON"
#define SCHED_SWITCH_OFF "OFF"
int sched_switch_payload(const char *data, int len);

/* Suite d'un topic « .../sched/program/<n>/set » apres « program/ » : rend l'index du programme (0 pour
 * n = 1), -1 si ce n'est pas « <n>/set » avec n de 1 a SCHED_MAX ecrit sans zero en tete. */
#define SCHED_PROGRAM_SET_SUFFIX "/set"
int sched_program_from_topic(const char *rest);

/* Les textes publies vers HA, ecrits au fil de l'eau (json_out.h), sans arbre cJSON : meme texte a l'octet que
 * l'arbre d'avant (firmware/test/sched-list le verifie). Chacun ecrit dans buf (cap octets, zero final compris ;
 * buf NULL : compte seulement) et rend la longueur du texte, ecrit ou non, JSON_OUT_BAD s'il ne peut se dire
 * (libelle trop long : rien de tronque n'est publie).
 *
 * Etat retenu sched/state, ce que lit HA :
 *   {"presence":true,"ecart":20,"max":16,"programmes":[{"index":1,"actif":true,"libelle":"lun.-ven. 07:30 ouvrir Salon"}],
 *    "generation":N}
 * generation : celle de la liste (SCHED_JSON_GENERATION, sched.h), la meme que sched/list publiee avec lui. */
size_t sched_state_write(const sched_prog_t *progs, int n, const sched_opts_t *o, uint32_t generation, char *buf, size_t cap);

/* Annonce HA d'un interrupteur des horaires (simulation de presence, ou un programme). Les textes du boitier
 * (appareil, disponibilite) viennent de shutters.c, qui les partage avec ses autres annonces. */
typedef struct {
    const char *name, *unique_id, *command_topic, *state_topic, *value_template, *icon;
    const char *availability_topic, *payload_available, *payload_not_available;
    const char *device_identifier, *device_name, *manufacturer, *model;
} sched_ha_switch_t;
size_t sched_ha_switch_write(const sched_ha_switch_t *s, char *buf, size_t cap);

/* Nouvel essai d'une publication des horaires perdue (etat, liste, annonces HA) : faute de memoire ou de place
 * dans une file, rien ne repartait, et le portail gardait une liste retenue fausse. Mesure le 2026-12-03 sur
 * l'ATOM : 16 programmes charges, sched/list publiee manquee, le broker gardait une liste de 0 programme, que le
 * portail aurait renvoyee en entier (les 16 effaces). Le premier essai suit l'echec de SCHED_RETRY_FIRST_MS, puis
 * le delai double a chaque nouvel echec, jusqu'a SCHED_RETRY_MAX_MS : on ne s'acharne pas sur un tas vide.
 * shutters.c arme l'essai a l'echec et le consulte a chaque tour de sa boucle ; une publication complete reussie
 * le desarme. Le temps est en millisecondes d'une horloge qui peut boucler (ticks FreeRTOS). */
#define SCHED_RETRY_FIRST_MS  5000
#define SCHED_RETRY_MAX_MS   60000
typedef struct {
    bool     armed;
    uint32_t at_ms;      /* echeance, si arme */
    uint32_t delay_ms;   /* delai du prochain echec ; 0 = premier */
} sched_retry_t;
/* Une publication a echoue a now_ms : arme l'essai, au delai suivant. Un essai deja arme garde son echeance et son delai. */
void sched_retry_failed(sched_retry_t *r, uint32_t now_ms);
/* Une publication complete est partie : plus rien a retenter, et le prochain echec repart du premier delai. */
void sched_retry_done(sched_retry_t *r);
/* Vrai, une seule fois, quand l'echeance d'un essai arme est atteinte (il est alors desarme). */
bool sched_retry_due(sched_retry_t *r, uint32_t now_ms);
