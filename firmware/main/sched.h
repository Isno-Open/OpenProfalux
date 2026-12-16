#pragma once
/* sched : les decisions de la programmation horaire (heure, jours, simulation de presence).
 *
 * Un programme vise une cible (volet, centrale ou zone, jamais un portail) a une heure locale, certains jours de
 * la semaine. En simulation de presence, son heure est decalee chaque jour d'un ecart tire au
 * hasard, mais STABLE pour un jour, un programme et un boitier donnes : l'interface peut afficher l'heure
 * reelle du jour, et un redemarrage ne la change pas. Le hasard vient d'une graine secrete propre au boitier
 * (sched_seed_t) : connaitre le firmware ne suffit pas a prevoir l'heure. L'execution (shutters_cmd_synced), le
 * stockage et l'API vivent dans sched_task.c.
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC, cf firmware/test/sched. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SCHED_MAX         16
#define SCHED_TARGET_LEN  24     /* = SH_ID_LEN (verifie a la compilation dans sched_task.c) */
#define SCHED_CATCHUP      2     /* minutes de rattrapage : redemarrage, boucle en retard */
#define SCHED_JITTER_MIN   5     /* ecart de la simulation de presence, en minutes */
#define SCHED_JITTER_MAX  60
#define SCHED_JITTER_DEF  20
#define SCHED_NEVER       0xFFFFFFFFu   /* jour de derniere execution : jamais */
#define SCHED_DAY_MINUTES 1440          /* minutes d'une journee : 0..1439 */
#define SCHED_ALL_DAYS    0x7F          /* les 7 bits de jours */
/* Longueur au plus (zero final non compris) de la liste des horaires en JSON, celle de GET /api/sched et de
 * sched/list (sched_status_json, sched_task.c), pour SCHED_MAX programmes dont chaque champ a sa plus longue
 * ecriture (cibles de 23 caracteres de controle, 6 octets chacun une fois echappes). Le portail la renvoie telle
 * quelle par sched/set : la reception MQTT reassemble donc jusqu'a cette taille (MQTT_RX_MAX, mqtt_bridge.c).
 * firmware/test/sched-list mesure le pire cas et refuse un depassement, a l'emission comme au retour ; shutters.c
 * verifie a la compilation que sched/list entre dans les files d'emission. Un texte plus long n'est jamais rendu. */
#define SCHED_STATUS_JSON_MAX 5120
/* Champ de la GENERATION de la liste des horaires : un nombre (32 bits) que le boitier change a chaque changement
 * accepte (API, MQTT, commande ciblee, restauration) et a chaque demarrage. Publie dans sched/state (HA, portail),
 * dans sched/list et GET /api/sched ; exige dans sched/set et POST /api/sched, qui sont refuses s'il n'est pas celui
 * du boitier. Le portail compose la liste sur ce qu'il a lu, puis la renvoie ENTIERE : si sa lecture est perimee
 * (une publication perdue faute de memoire, mesure du 2026-12-03 sur l'ATOM ; un changement fait par HA entre la
 * lecture et l'envoi), la renvoyer effacerait ce qu'il n'a pas vu. Le portail refuse d'ecrire quand la generation
 * de sched/list n'est pas celle du dernier sched/state ; le boitier refuse ce qui reste (changement entre-temps).
 * Au demarrage, la generation part d'un tirage du generateur materiel (esp_random) et non de zero : un compteur
 * remis a zero reprendrait des valeurs deja publiees avant le redemarrage, et une liste lue avant lui pourrait
 * passer pour a jour. Un tirage sur 32 bits ne retombe sur une valeur recente qu'avec une chance sur quelques
 * milliards ; la garder en NVS userait la memoire a chaque changement, sur une NVS deja pleine chez certains. */
#define SCHED_JSON_GENERATION "generation"
#define SCHED_POS_MAX     100           /* position : % de fermeture, 0 = ouvert, 100 = ferme */

typedef enum { SCHED_UP = 0, SCHED_DOWN, SCHED_STOP, SCHED_POS, SCHED_ACTION_COUNT } sched_action_t;

/* Nature d'une cible (shutters_target_kind), aussi envoyee a l'interface (champ cible_type) :
 * les valeurs ne changent pas. Un appareil qui n'est pas un volet (portail) est refuse, et une
 * centrale qui en contient un aussi, puisqu'elle diffuse l'ordre a ses membres. */
typedef enum {
    SCHED_TARGET_NONE = -1,          /* introuvable */
    SCHED_TARGET_SHUTTER = 0,
    SCHED_TARGET_CENTRAL = 1,
    SCHED_TARGET_ZONE = 2,
    SCHED_TARGET_NOT_SHUTTER = 3,    /* portail */
    SCHED_TARGET_CENTRAL_MIXED = 4,  /* centrale qui atteint un portail (membre, ou suiveur d'une zone membre) */
    SCHED_TARGET_ZONE_MIXED = 5,     /* zone qui fait suivre un portail */
} sched_target_kind_t;

typedef struct {
    bool     on;                        /* programme actif */
    uint8_t  days;                      /* bit 0 = lundi ... bit 6 = dimanche */
    uint16_t minute;                    /* heure locale, en minutes depuis minuit (0..1439) */
    char     target[SCHED_TARGET_LEN];  /* identifiant du volet, de la centrale ou de la zone */
    uint8_t  action;                    /* sched_action_t */
    uint8_t  value;                     /* SCHED_POS : % de fermeture (0 = ouvert, 100 = ferme) */
    bool     vary;                      /* decale en simulation de presence */
} sched_prog_t;

typedef struct {
    bool    presence;                   /* simulation de presence active */
    uint8_t jitter;                     /* ecart maximal, en minutes */
} sched_opts_t;

/* Graine de la simulation de presence : une cle de 128 bits, tiree une fois par boitier et gardee en NVS
 * (sched_task.c). Elle reste SECRETE : ni API, ni MQTT, ni sauvegarde, ni journal. Sans elle, l'heure decalee de
 * chaque jour ne se calcule pas, meme en connaissant le firmware et l'heure reglee ; et voir l'heure d'un jour
 * (page du boitier, portail) n'apprend rien sur celle des jours suivants. Un type a part, et non un nombre : le
 * compilateur refuse un appel qui l'oublie ou qui la confond avec un autre parametre. */
#define SCHED_SEED_LEN 16
typedef struct {
    uint8_t bytes[SCHED_SEED_LEN];
} sched_seed_t;

/* Numero du jour civil (jours depuis le 1er janvier 1970), pour une date locale. */
uint32_t sched_day(int year, int month, int mday);

/* SipHash-2-4 : hachage a cle de 128 bits, concu pour les messages courts dont la cle doit rester secrete. Rend
 * les 64 bits du resultat ; teste sur les vecteurs de reference (firmware/test/sched, T20). */
uint64_t sched_siphash24(const sched_seed_t *key, const uint8_t *msg, size_t len);

/* Decalage du jour, en minutes, dans [-jitter, +jitter] : stable pour (seed, day, idx), imprevisible sans seed. */
int sched_offset(const sched_seed_t *seed, uint32_t day, int idx, int jitter);

/* Heure reelle du programme ce jour-la (minutes), decalage de presence compris, bornee a la
 * journee : un decalage ne fait jamais passer un programme sur la veille ou le lendemain. */
int sched_minute_for(const sched_prog_t *p, int idx, uint32_t day, const sched_opts_t *o, const sched_seed_t *seed);

/* Le programme doit-il partir maintenant ? wday : 0 = lundi ... 6 = dimanche ; last_day : jour
 * de sa derniere execution (SCHED_NEVER = jamais). Vrai si le programme est actif, le jour coche,
 * l'heure atteinte depuis au plus SCHED_CATCHUP minutes, et s'il n'a pas deja tourne ce jour-la. */
bool sched_due(const sched_prog_t *p, int idx, uint32_t day, int wday, int minute,
               const sched_opts_t *o, const sched_seed_t *seed, uint32_t last_day);

/* Prochain declenchement a partir de (day, wday, minute), sur les 8 jours qui viennent. Rend
 * l'index du programme (-1 : aucun) ; *in_days (0 = aujourd'hui) et *at (minutes) le situent.
 * last_day (un par programme, peut etre NULL) ecarte ce qui a deja tourne aujourd'hui. */
int sched_next(const sched_prog_t *progs, int n, uint32_t day, int wday, int minute,
               const sched_opts_t *o, const sched_seed_t *seed, const uint32_t *last_day, int *in_days, int *at);

/* Controle d'un programme saisi : NULL s'il est correct, sinon la raison, en clair. Une position
 * ne vise qu'un volet ; un portail, ou une centrale qui en contient un, est refuse. */
const char *sched_check(const sched_prog_t *p, sched_target_kind_t target_kind);

/* Un appareil, vu par la programmation : de quoi savoir jusqu'ou un ordre va (shutters_target_kind remplit la
 * table, sous le verrou des volets ; les chaines restent celles des volets). */
typedef struct {
    const char *id;
    bool        central;   /* centrale : l'ordre part a chaque membre */
    bool        shutter;   /* un volet (sinon un portail, ou un autre type) */
    const char *members;   /* liste "a,b" : membres d'une centrale, suiveurs d'une zone ; NULL ou vide : aucun */
} sched_device_t;

/* Nature d'une cible, d'apres TOUS les appareils qu'un ordre atteint : la cible, les membres d'une centrale, et
 * les suiveurs d'une zone (ils obeissent a sa trame), y compris ceux d'une zone membre d'une centrale. Le type
 * passe d'abord : un portail qui a des suiveurs reste un portail. Un seul appareil qui n'est pas un volet suffit
 * a refuser. Memes parcours que shutters_cmd (centrale) et zone_follow (zone). */
sched_target_kind_t sched_target_kind(const sched_device_t *devs, int n, const char *id);

/* Deux programmes identiques en tout : actif, jours, heure, cible, action, valeur et heure variable. */
bool sched_same_program(const sched_prog_t *a, const sched_prog_t *b);

/* Jours de derniere execution d'une liste qu'on enregistre (last[0..n-1]), d'apres la liste remplacee (old et
 * old_last). Chaque programme identique en tout a un ancien (sched_same_program) reprend le jour de CET ancien :
 * a la meme place d'abord, puis a la premiere place libre (en supprimer un decale les suivants). Un ancien ne sert
 * qu'une fois : deux programmes au meme ordre, l'un fixe et l'autre a heure variable, gardent chacun le leur.
 * Reenregistrer ne relance donc pas un programme deja execute. Les autres : « fait » si leur heure du jour est
 * passee (enregistrer a 07:31 un programme de 07:30 ne le lance pas), jamais sinon, ou sans heure synchronisee. */
void sched_carry_last(const sched_prog_t *progs, int n, const sched_prog_t *old, const uint32_t *old_last, int n_old,
                      bool synced, uint32_t day, int minute, const sched_opts_t *o, const sched_seed_t *seed,
                      uint32_t *last);

/* Enregistrement en NVS, en binaire : bien plus petit que le JSON (500 o au plus, au lieu d'environ 2 Ko), et un
 * blob peut s'etendre sur plusieurs pages de la NVS, une chaine non. Format numerote, independant de l'agencement
 * des structures en memoire :
 *   en-tete (SCHED_PACK_HEADER o) : format (SCHED_PACK_FORMAT), nombre de programmes, presence (0/1), ecart ;
 *   puis chaque programme (SCHED_PACK_PROG o) : actif (0/1), jours, minute (2 o, poids faible d'abord), action,
 *   valeur, varier (0/1), cible (SCHED_TARGET_LEN o, completee de zeros).
 * Le JSON reste le format de l'API et de la sauvegarde. */
#define SCHED_PACK_FORMAT 1
#define SCHED_PACK_HEADER 4
#define SCHED_PACK_PROG   (7 + SCHED_TARGET_LEN)
#define SCHED_PACK_MAX    (SCHED_PACK_HEADER + SCHED_MAX * SCHED_PACK_PROG)
/* Ecrit la liste dans buf ; rend la taille ecrite, 0 si n est hors bornes ou buf trop petit. */
size_t sched_pack(const sched_prog_t *progs, int n, const sched_opts_t *o, uint8_t *buf, size_t cap);
/* Relit un enregistrement : 0 si le format est connu, la taille exacte, l'ecart borne et chaque programme valide
 * (sched_check, comme a la saisie, cible non verifiee : les volets peuvent ne pas etre encore la) ; -1 sinon, et
 * *n, *o restent tels quels (progs peut avoir ete ecrit en partie). */
int sched_unpack(const uint8_t *buf, size_t len, sched_prog_t *progs, int *n, sched_opts_t *o);

/* Un nombre lu dans le JSON (un double) en entier : vrai s'il est entier et dans [lo, hi], et *out
 * le recoit. Convertir en int un double hors de ses bornes (ou NaN) est un comportement indefini :
 * on controle AVANT de convertir, et rien n'est ramene en silence dans les bornes. */
bool sched_int_in(double v, int lo, int hi, int *out);
