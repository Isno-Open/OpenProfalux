/* Banc de test de enrol_remote (la telecommande d'origine entendue pendant un enrolement), sur PC.
 * Voir README.md. Rend 0 si tout passe, 1 sinon. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "enrol_remote.h"
#include "pfx_buttons.h"

static int g_fail = 0;
static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
}

#define REMOTE    0x054CA93u   /* la telecommande d'origine */
#define NEIGHBOUR 0x0BEC235u   /* celle d'un voisin */
#define OWN       0x0670013u   /* notre identite virtuelle */
#define BTN_LEARN 0x5          /* apprentissage : ne porte aucune commande */

static bool exclude_own(uint32_t serial, void *ctx) { return serial == *(const uint32_t *)ctx; }
static const char *csv(uint8_t moves) { static char b[24]; er_moves_csv(moves, b, sizeof(b)); return b; }
/* Le CSV attendu, construit depuis PFX_MOVES (indices dans l'ordre du pave) : aucune commande ecrite a la main. */
enum { MOVE_UP = 0, MOVE_STOP = 1, MOVE_DOWN = 2 };
static const char *expected(int a, int b, int c) {   /* -1 = absente */
    static char e[24]; e[0] = 0;
    int idx[3] = { a, b, c };
    for (int i = 0; i < 3; i++) {
        if (idx[i] < 0) continue;
        if (e[0]) strcat(e, ",");
        strcat(e, PFX_MOVES[idx[i]].action);
    }
    return e;
}

int main(void) {
    enrol_remote_t t; uint32_t serial = 0, own = OWN;
    printf("Banc enrol_remote\n");

    /* T0 : rien n'est retenu hors session (demarrage, volet enregistre, identite deselectionnee). */
    memset(&t, 0, sizeof(t));
    check(!er_heard(&t, REMOTE, PFX_BTN_UP, 0), "T0 hors session : rien n'est retenu");
    check(er_decide(&t, NULL, NULL, &serial) == ER_FOLLOW_NONE, "T0 hors session : aucune telecommande");

    /* T1 : le cas du rapport. Capture (un appui), puis gestes R6 : montee, descente, arret, montee. */
    er_open(&t, 1000);
    check(er_heard(&t, REMOTE, PFX_BTN_UP, 1100), "T1 trame de la capture retenue");
    er_heard(&t, REMOTE, PFX_BTN_DOWN, 30000);
    er_heard(&t, REMOTE, PFX_BTN_STOP, 32000);
    er_heard(&t, REMOTE, PFX_BTN_UP, 34000);
    serial = 0;
    check(er_decide(&t, exclude_own, &own, &serial) == ER_FOLLOW_ATTACHED && serial == REMOTE,
          "T1 une seule telecommande : associee");
    check(!strcmp(csv(t.remotes[0].moves), expected(MOVE_UP, MOVE_STOP, MOVE_DOWN)), "T1 les trois commandes vues, dans l'ordre du pave");

    /* T2 : gestes sans arret (NeoSol : le volet s'arrete seul) : il manque ■, l'ecran le dira. */
    er_open(&t, 0);
    er_heard(&t, REMOTE, PFX_BTN_UP, 1); er_heard(&t, REMOTE, PFX_BTN_DOWN, 2);
    check(er_decide(&t, NULL, NULL, &serial) == ER_FOLLOW_ATTACHED && !strcmp(csv(t.remotes[0].moves), expected(MOVE_UP, -1, MOVE_DOWN)),
          "T2 arret jamais vu : associee, commandes up,down");

    /* T3 : un voisin appuie pendant la session : on ne devine pas. */
    er_heard(&t, NEIGHBOUR, PFX_BTN_DOWN, 3);
    check(er_decide(&t, exclude_own, &own, &serial) == ER_FOLLOW_CHOOSE, "T3 deux telecommandes : choix propose");

    /* T4 : notre propre identite virtuelle (entendue sur une seconde carte, par exemple) ne compte pas. */
    er_open(&t, 0);
    er_heard(&t, OWN, PFX_BTN_UP, 1); er_heard(&t, REMOTE, PFX_BTN_UP, 2);
    serial = 0;
    check(er_decide(&t, exclude_own, &own, &serial) == ER_FOLLOW_ATTACHED && serial == REMOTE,
          "T4 identite a nous exclue : la vraie telecommande reste seule");
    check(er_decide(&t, NULL, NULL, &serial) == ER_FOLLOW_CHOOSE, "T4 sans exclusion, deux telecommandes (le filtre sert)");

    /* T5 : un bouton qui ne porte pas de commande (apprentissage, canal) ne fait pas une candidate. */
    er_open(&t, 0);
    check(!er_heard(&t, NEIGHBOUR, BTN_LEARN, 1), "T5 bouton sans commande : ignore");
    check(er_decide(&t, NULL, NULL, &serial) == ER_FOLLOW_NONE, "T5 aucune candidate");

    /* T6 : une nouvelle capture repart de zero (la premiere avait capte le voisin). */
    er_open(&t, 0);
    er_heard(&t, NEIGHBOUR, PFX_BTN_UP, 1);
    er_open(&t, 10);
    er_heard(&t, REMOTE, PFX_BTN_UP, 11);
    check(er_decide(&t, NULL, NULL, &serial) == ER_FOLLOW_ATTACHED && serial == REMOTE, "T6 recapture : l'ancienne session oubliee");

    /* T7 : session laissee ouverte : passe ER_SESSION_MS, plus rien n'est retenu. */
    er_open(&t, 0);
    check(er_heard(&t, REMOTE, PFX_BTN_UP, ER_SESSION_MS), "T7 retenue jusqu'au bout du delai");
    check(!er_heard(&t, NEIGHBOUR, PFX_BTN_UP, ER_SESSION_MS + 1) && !er_is_open(&t, ER_SESSION_MS + 1),
          "T7 au-dela : session expiree, rien de retenu");

    /* T8 : plus de telecommandes que de places : ambigu, meme si une seule reste apres exclusion. */
    er_open(&t, 0);
    for (uint32_t i = 0; i < ER_MAX_REMOTES; i++) er_heard(&t, OWN + i, PFX_BTN_UP, 1);
    check(!er_heard(&t, REMOTE, PFX_BTN_UP, 2) && t.overflow, "T8 debordement signale");
    check(er_decide(&t, NULL, NULL, &serial) == ER_FOLLOW_CHOOSE, "T8 debordement : choix propose");

    /* T9 : fermeture (volet enregistre, identite deselectionnee). */
    er_close(&t);
    check(!er_heard(&t, REMOTE, PFX_BTN_UP, 1) && er_decide(&t, NULL, NULL, &serial) == ER_FOLLOW_NONE, "T9 session fermee : rien");

    /* T10 : les noms qui partent sur le fil, et un CSV qui ne deborde pas. */
    check(!strcmp(er_follow_name(ER_FOLLOW_ATTACHED), ER_FOLLOW_NAME_ATTACHED)
          && !strcmp(er_follow_name(ER_FOLLOW_CHOOSE), ER_FOLLOW_NAME_CHOOSE)
          && !strcmp(er_follow_name(ER_FOLLOW_NONE), ER_FOLLOW_NAME_NONE)
          && !strcmp(er_follow_name(ER_FOLLOW_FAILED), ER_FOLLOW_NAME_FAILED)
          && strcmp(ER_FOLLOW_NAME_ATTACHED, ER_FOLLOW_NAME_CHOOSE) && strcmp(ER_FOLLOW_NAME_NONE, ER_FOLLOW_NAME_FAILED),
          "T10 noms de la decision, distincts");
    char small[6];   /* place pour la premiere commande, pas pour les deux premieres */
    er_moves_csv(0x7, small, sizeof(small));
    check(!strcmp(small, expected(MOVE_UP, -1, -1)), "T10 CSV tronque a une commande entiere");

    printf(g_fail ? "ECHEC : %d test(s)\n" : "Tout passe\n", g_fail);
    return g_fail ? 1 : 0;
}
