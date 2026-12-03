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
