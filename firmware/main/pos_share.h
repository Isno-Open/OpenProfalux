#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Position partagee entre deux boitiers qui portent le meme volet (unite pure, testee sur PC : firmware/test/pos-share).
 *
 * Chaque boitier calcule la position d'apres ce qu'il emet ou entend. Celui qui met un volet en mouvement, ou l'arrete,
 * l'annonce sur openprofalux/motion/<slug> ; les autres reprennent sa position au lieu de garder la leur. Seul l'arret
 * est retenu par le broker : un boitier qui se connecte reprend la derniere position connue, jamais un mouvement passe. */

#define POS_SHARE_ID_LEN  7    /* six chiffres hexa (fin de l'adresse MAC) et le zero final */
#define POS_SHARE_TEXT_LEN 64
#define POS_SHARE_CLOSED  1000
/* Une annonce partie avant notre ordre peut arriver juste apres lui : pendant ce delai, elle ne l'arrete pas. */
#define POS_SHARE_GUARD_US 500000

typedef struct {
    char  from[POS_SHARE_ID_LEN];
    int   dir;       /* -1 descend, 0 arrete, +1 monte */
    int   closed;    /* fermeture en pour mille : 0 = ouvert, POS_SHARE_CLOSED = ferme */
} pos_share_msg_t;

typedef struct {
    int  dir;
    bool own_move;   /* mouvement lance par ce boitier */
    bool follows;    /* suit un autre boitier */
    bool unsent;     /* un mouvement d'ici n'est pas encore annonce : il est plus recent que ce qu'on recoit */
    bool just_sent;  /* notre ordre date de moins de POS_SHARE_GUARD_US */
} pos_share_local_t;

typedef enum {
    POS_SHARE_IGNORE,
    POS_SHARE_FIX,    /* meme mouvement : reprendre la position seulement */
    POS_SHARE_MOVE,   /* le volet part : le suivre */
    POS_SHARE_STOP,   /* le volet est arrete a cette position */
} pos_share_act_t;

/* Ecrit l'annonce. Rend faux si elle ne tient pas. */
bool pos_share_format(const pos_share_msg_t *m, char *out, size_t cap);
/* Lit une annonce. Rend faux si elle n'a pas exactement la forme attendue ou sort des bornes. */
bool pos_share_parse(const char *data, size_t len, pos_share_msg_t *m);
/* Que faire d'une annonce recue. self : elle vient de ce boitier (le broker renvoie la notre). retained : conservee par
 * le broker et relue a la connexion, donc d'age inconnu. */
pos_share_act_t pos_share_decide(const pos_share_local_t *l, bool self, bool retained, int dir);
