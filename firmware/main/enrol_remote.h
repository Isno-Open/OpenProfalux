#pragma once
/* enrol_remote : la telecommande d'origine entendue pendant un enrolement Profalux.
 *
 * Pendant un enrolement, l'utilisateur manie sa vraie telecommande : un appui a la capture, puis les gestes
 * de validation (monter, descendre de quelques lames, remonter). Le boitier ne la rattachait pas au volet
 * enregistre : appuyer dessus ne mettait pas a jour la position (constate sur 4 volets, tous sans
 * telecommande, alors que 16 telecommandes avaient ete captees). Cette unite retient, le temps d'une
 * session, les telecommandes entendues et les commandes (PFX_MOVES) vues de chacune, et dit a
 * l'enregistrement s'il y en a une seule (on l'associe), plusieurs (un voisin a appuye : on ne devine
 * pas, l'utilisateur choisit) ou aucune.
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC, cf firmware/test/enrol-remote. Le verrou et
 * l'horloge sont ceux de l'appelant (web_ui.c). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Telecommandes distinctes retenues par session. Au-dela, la session est ambigue : on ne choisit pas
 * a la place de l'utilisateur parmi celles qu'on aurait jetees. */
#define ER_MAX_REMOTES 6
/* Duree de vie d'une session laissee ouverte (ecran quitte sans enregistrer ni deselectionner) :
 * passe ce delai, plus rien n'est retenu et l'ecoute forcee se libere. Un enrolement prend quelques
 * minutes (capture 15 s, emission 5 s, gestes, delai du moteur, essais). */
#define ER_SESSION_MS (20LL * 60 * 1000)
/* Apres l'enregistrement, l'ecoute reste allumee ce temps-la : l'utilisateur appuie sur les commandes
 * manquantes, puis « Completer le suivi » les relit au journal RF. Sans ecoute, ses appuis ne
 * l'atteindraient pas (option « capture » coupee). */
#define ER_FOLLOW_UP_MS (5LL * 60 * 1000)

typedef struct {
    uint32_t serial;   /* serial 28 bits de la telecommande */
    uint8_t  moves;    /* bit i = commande PFX_MOVES[i] entendue */
} er_remote_t;

typedef struct {
    bool        open;
    int64_t     opened_ms;
    int         n;
    bool        overflow;   /* plus de ER_MAX_REMOTES telecommandes entendues */
    er_remote_t remotes[ER_MAX_REMOTES];
} enrol_remote_t;

/* Ce que l'enregistrement du volet fait de la telecommande d'origine. Les noms (er_follow_name) partent
 * sur le fil, dans la reponse de /api/pfx/save_volet : l'interface affiche la decision, elle ne la refait
 * pas. Ils sont declares une fois ici (FOLLOW dans ui/src/domain.ts porte les memes). */
#define ER_FOLLOW_NAME_NONE     "none"
#define ER_FOLLOW_NAME_ATTACHED "attached"
#define ER_FOLLOW_NAME_CHOOSE   "choose"
#define ER_FOLLOW_NAME_FAILED   "failed"
typedef enum {
    ER_FOLLOW_NONE = 0,   /* aucune telecommande entendue : a associer plus tard, a la main */
    ER_FOLLOW_ATTACHED,   /* une seule : associee au volet */
    ER_FOLLOW_CHOOSE,     /* plusieurs : l'utilisateur choisit */
    ER_FOLLOW_FAILED,     /* une seule, mais l'association a echoue (raison jointe) */
} er_follow_t;
const char *er_follow_name(er_follow_t f);

/* Telecommande a ne pas compter (identite virtuelle a nous, telecommande ignoree), lue par l'appelant. */
typedef bool (*er_excluded_t)(uint32_t serial, void *ctx);

void er_open(enrol_remote_t *t, int64_t now_ms);    /* nouvelle tentative : vide ce qui a ete entendu */
void er_close(enrol_remote_t *t);
/* Ouverte et pas expiree. */
bool er_is_open(const enrol_remote_t *t, int64_t now_ms);
/* Une trame confirmee : retenue si la session est ouverte et que le bouton porte une commande
 * (PFX_MOVES). Rend vrai si elle a ete retenue. */
bool er_heard(enrol_remote_t *t, uint32_t serial, uint8_t button, int64_t now_ms);
/* Decision d'enregistrement : ER_FOLLOW_ATTACHED pour une telecommande unique (*serial la recoit),
 * ER_FOLLOW_CHOOSE pour plusieurs, ER_FOLLOW_NONE pour aucune. Les exclues ne comptent pas. Ne rend
 * jamais ER_FOLLOW_FAILED : c'est l'appelant qui le constate, s'il ne peut pas associer. */
er_follow_t er_decide(const enrol_remote_t *t, er_excluded_t excluded, void *ctx, uint32_t *serial);
/* Commandes d'un masque, en CSV dans l'ordre du pave ("up,stop,down"). Rend la longueur ecrite. */
size_t er_moves_csv(uint8_t moves, char *out, size_t cap);
