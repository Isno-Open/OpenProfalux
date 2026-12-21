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

/* Exclusion : la telecommande donnee (notre identite, ou une ignoree). */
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
    check(er_decide(&t, 0, NULL, NULL, &serial) == ER_FOLLOW_NONE, "T0 hors session : aucune telecommande");

    /* T1 : le cas du rapport. Capture (un appui), puis gestes R6 entendus par l'ecoute : montee, descente,
     * arret, montee. */
    er_open(&t, 1000);
    er_captured(&t, REMOTE, 1100);
    er_heard(&t, REMOTE, PFX_BTN_DOWN, 30000);
    er_heard(&t, REMOTE, PFX_BTN_STOP, 32000);
    er_heard(&t, REMOTE, PFX_BTN_UP, 34000);
    serial = 0;
    check(er_decide(&t, 35000, exclude_own, &own, &serial) == ER_FOLLOW_ATTACHED && serial == REMOTE,
          "T1 la captee, seule entendue : associee");
    check(!strcmp(csv(t.remotes[0].moves), expected(MOVE_UP, MOVE_STOP, MOVE_DOWN)), "T1 les trois commandes vues, dans l'ordre du pave");

    /* T2 : gestes sans arret (NeoSol : le volet s'arrete seul) : il manque ■, l'ecran le dira. */
    er_open(&t, 0); er_captured(&t, REMOTE, 0);
    er_heard(&t, REMOTE, PFX_BTN_UP, 1); er_heard(&t, REMOTE, PFX_BTN_DOWN, 2);
    check(er_decide(&t, 3, NULL, NULL, &serial) == ER_FOLLOW_ATTACHED && !strcmp(csv(t.remotes[0].moves), expected(MOVE_UP, -1, MOVE_DOWN)),
          "T2 arret jamais vu : associee, montee et descente");

    /* T3 : un voisin appuie aussi pendant la session : on ne devine pas. */
    er_heard(&t, NEIGHBOUR, PFX_BTN_DOWN, 3);
    check(er_decide(&t, 4, exclude_own, &own, &serial) == ER_FOLLOW_CHOOSE, "T3 deux telecommandes : choix propose");

    /* T4 : une seule entendue, mais ce n'est pas la captee (la captee n'est jamais entendue par l'ecoute du
     * suivi, un voisin appuie une fois) : pas d'association d'office. */
    er_open(&t, 0); er_captured(&t, REMOTE, 0);
    er_heard(&t, NEIGHBOUR, PFX_BTN_UP, 1);
    check(er_decide(&t, 2, NULL, NULL, &serial) == ER_FOLLOW_CHOOSE, "T4 une seule restante qui n'est pas la captee : choix");

    /* T5 : la capture seule ne fait pas une telecommande entendue (porteuse de session, autre radio) :
     * le suivi ne l'a jamais entendue. */
    er_open(&t, 0); er_captured(&t, REMOTE, 0);
    check(er_decide(&t, 1, NULL, NULL, &serial) == ER_FOLLOW_NONE, "T5 captee jamais entendue par l'ecoute : aucune");

    /* T6 : la captee est ignoree par l'utilisateur : exclue, rien d'office. */
    er_open(&t, 0); er_captured(&t, REMOTE, 0);
    er_heard(&t, REMOTE, PFX_BTN_UP, 1);
    uint32_t ignored = REMOTE;
    check(er_decide(&t, 2, exclude_own, &ignored, &serial) == ER_FOLLOW_NONE, "T6 captee ignoree : pas associee");
    er_heard(&t, NEIGHBOUR, PFX_BTN_UP, 2);
    check(er_decide(&t, 3, exclude_own, &ignored, &serial) == ER_FOLLOW_CHOOSE, "T6 captee ignoree, un voisin entendu : choix");

    /* T7 : notre propre identite virtuelle (entendue sur une seconde carte, par exemple) ne compte pas. */
    er_open(&t, 0); er_captured(&t, REMOTE, 0);
    er_heard(&t, OWN, PFX_BTN_UP, 1); er_heard(&t, REMOTE, PFX_BTN_UP, 2);
    serial = 0;
    check(er_decide(&t, 3, exclude_own, &own, &serial) == ER_FOLLOW_ATTACHED && serial == REMOTE,
          "T7 identite a nous exclue : la captee reste seule");
    check(er_decide(&t, 3, NULL, NULL, &serial) == ER_FOLLOW_CHOOSE, "T7 sans exclusion, deux telecommandes (le filtre sert)");

    /* T8 : un bouton qui ne porte pas de commande (apprentissage, canal) ne fait pas une entendue. */
    er_open(&t, 0);
    check(!er_heard(&t, NEIGHBOUR, BTN_LEARN, 1), "T8 bouton sans commande : ignore");
    check(er_decide(&t, 2, NULL, NULL, &serial) == ER_FOLLOW_NONE, "T8 aucune entendue");

    /* T9 : une nouvelle capture repart de zero (la premiere avait capte le voisin). */
    er_open(&t, 0); er_captured(&t, NEIGHBOUR, 0);
    er_heard(&t, NEIGHBOUR, PFX_BTN_UP, 1);
    er_open(&t, 10); er_captured(&t, REMOTE, 10);
    er_heard(&t, REMOTE, PFX_BTN_UP, 11);
    check(er_decide(&t, 12, NULL, NULL, &serial) == ER_FOLLOW_ATTACHED && serial == REMOTE, "T9 recapture : l'ancienne session oubliee");

    /* T10 : session laissee ouverte : passe ER_SESSION_MS, plus rien n'est retenu ni decide. */
    er_open(&t, 0); er_captured(&t, REMOTE, 0);
    check(er_heard(&t, REMOTE, PFX_BTN_UP, ER_SESSION_MS), "T10 retenue jusqu'au bout du delai");
    check(!er_heard(&t, NEIGHBOUR, PFX_BTN_UP, ER_SESSION_MS + 1) && !er_is_open(&t, ER_SESSION_MS + 1),
          "T10 au-dela : session expiree, rien de retenu");
    check(er_decide(&t, ER_SESSION_MS + 1, NULL, NULL, &serial) == ER_FOLLOW_NONE, "T10 session expiree : rien d'associe");

    /* T11 : plus de telecommandes que de places : la captee est retenue quand meme, et c'est un choix. */
    er_open(&t, 0); er_captured(&t, REMOTE, 0);
    for (uint32_t i = 0; i < ER_MAX_REMOTES; i++) er_heard(&t, OWN + i, PFX_BTN_UP, 1);
    check(er_heard(&t, REMOTE, PFX_BTN_UP, 2) && t.overflow, "T11 liste pleine : la captee retenue en priorite");
    bool kept = false;
    for (int i = 0; i < t.n; i++) if (t.remotes[i].serial == REMOTE) kept = true;
    check(kept && t.n == ER_MAX_REMOTES, "T11 la captee est dans la liste, sans la depasser");
    check(!er_heard(&t, NEIGHBOUR, PFX_BTN_UP, 3), "T11 une autre ne prend pas de place");
    check(er_decide(&t, 4, NULL, NULL, &serial) == ER_FOLLOW_CHOOSE, "T11 debordement : choix propose");

    /* T12 : fermeture (volet enregistre, identite deselectionnee). */
    er_close(&t);
    check(!er_heard(&t, REMOTE, PFX_BTN_UP, 1) && er_decide(&t, 1, NULL, NULL, &serial) == ER_FOLLOW_NONE, "T12 session fermee : rien");

    /* T13 : les noms qui partent sur le fil, et un CSV qui ne deborde pas. */
    check(!strcmp(er_follow_name(ER_FOLLOW_ATTACHED), ER_FOLLOW_NAME_ATTACHED)
          && !strcmp(er_follow_name(ER_FOLLOW_CHOOSE), ER_FOLLOW_NAME_CHOOSE)
          && !strcmp(er_follow_name(ER_FOLLOW_NONE), ER_FOLLOW_NAME_NONE)
          && !strcmp(er_follow_name(ER_FOLLOW_FAILED), ER_FOLLOW_NAME_FAILED)
          && strcmp(ER_FOLLOW_NAME_ATTACHED, ER_FOLLOW_NAME_CHOOSE) && strcmp(ER_FOLLOW_NAME_NONE, ER_FOLLOW_NAME_FAILED),
          "T13 noms de la decision, distincts");
    char small[6];   /* place pour la premiere commande, pas pour les deux premieres */
    er_moves_csv(0x7, small, sizeof(small));
    check(!strcmp(small, expected(MOVE_UP, -1, -1)), "T13 CSV tronque a une commande entiere");

    /* T14 : une commande se lit par son nom (pfx_enrol_cmd), et un nom inconnu ne porte aucun bouton. */
    check(pfx_move_button(PFX_MOVES[MOVE_STOP].action) == PFX_BTN_STOP && pfx_move_button("pos") == 0 && pfx_move_button(NULL) == 0,
          "T14 bouton d'une commande, par son nom");

    printf(g_fail ? "ECHEC : %d test(s)\n" : "Tout passe\n", g_fail);
    return g_fail ? 1 : 0;
}
