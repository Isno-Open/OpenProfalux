/*
 * L'appui long sur le bouton de la carte, PENDANT qu'OpenProfalux tourne : le geste du client
 * pour revenir au launcher ISNO sans debrancher ni viser deux boutons (launcher_return.h).
 *
 * Le bouton est celui que la carte declare (`ui.button`, -1 si elle n'en a pas). Le format de
 * declaration, partage avec le launcher, dit qu'appuye il TIRE LA BROCHE A LA MASSE : c'est le
 * seul cablage que le chargeur, le launcher et ce firmware savent lire (isno-launcher,
 * board_button.h).
 *
 * Memes regles que l'ecoute du chargeur (isno-launcher, isno_boot_button.h), pour qu'un appui
 * compte de la meme facon partout :
 *   - une lecture toutes les 10 ms, un appui compte apres 3 lectures basses de suite (30 ms) :
 *     un rebond ou un parasite ne demarre rien ;
 *   - UN BOUTON BLOQUE A LA MASSE ne declenche rien : il faut avoir vu la broche HAUTE avant de
 *     compter un appui. Sinon un bouton colle, ou une piste en court-circuit, ramenerait la carte
 *     au launcher trois secondes apres chaque demarrage, et OpenProfalux ne tournerait plus.
 * Le retour se fait apres 3 s tenues sans relacher. Un relachement avant annule tout.
 *
 * Decision PURE (l'heure et le niveau sont passes en argument), prouvee sur poste :
 * firmware/test/status-led (T8 et suivants).
 */
#ifndef BUTTON_HOLD_H
#define BUTTON_HOLD_H

#include <stdbool.h>
#include <stdint.h>

#define BUTTON_HOLD_SAMPLE_MS  10u     /* le pas de lecture */
#define BUTTON_HOLD_DEBOUNCE   3u      /* lectures basses de suite pour compter un appui */
#define BUTTON_HOLD_RETURN_MS  3000u   /* duree tenue qui ramene au launcher */

typedef enum {
    BUTTON_HOLD_IDLE = 0,   /* bouton relache, ou pas encore vu relache (bloque) */
    BUTTON_HOLD_HOLDING,    /* appui franc en cours, moins de 3 s : la LED le montre */
    BUTTON_HOLD_RETURN,     /* 3 s atteintes : revenir au launcher. Rendu UNE fois. */
} button_hold_state_t;

typedef struct {
    bool     armed;        /* la broche a ete vue haute au moins une fois */
    uint32_t lows;         /* lectures basses de suite */
    uint32_t down_ms;      /* instant de la premiere lecture basse de l'appui en cours */
    bool     fired;        /* le retour a deja ete demande : plus rien ensuite */
} button_hold_t;

void button_hold_init(button_hold_t *h);

/* Une lecture : `low` vrai si la broche est a la masse, a l'instant `now_ms`. */
button_hold_state_t button_hold_step(button_hold_t *h, bool low, uint32_t now_ms);

#endif /* BUTTON_HOLD_H */
