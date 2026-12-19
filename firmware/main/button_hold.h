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
 * Le retour se demande apres 3 s tenues sans relacher. Un relachement avant annule tout.
 *
 * PUIS ON ATTEND LE RELACHEMENT AVANT DE REDEMARRER (contrat du launcher, RETOUR-AU-LAUNCHER.md,
 * point 5). Mesure du 2026-12-19 sur la Super v1.1, carte 2, en 0.2.22 premiere version : le
 * redemarrage partait a 3 s, doigt encore sur SW2 ; il sort en rst:0x15 (USB_UART_CHIP_RESET),
 * la ROM relit la broche d'amorcage GPIO0 basse et la carte part en mode telechargement (LED
 * rouge, « waiting for download »). D'ou l'ordre : effacer la note, montrer « relache », voir la
 * broche haute sur 3 lectures de suite, laisser 100 ms, et seulement alors redemarrer.
 *
 * Un bouton qui reste tenu plus de 30 s apres l'effacement est signale UNE fois (bouton bloque,
 * ou client qui ne lache pas) : on ne redemarre toujours pas doigt pose, puisque ce serait le
 * mode telechargement ; on redemarre au relachement suivant.
 *
 * Decision PURE (l'heure et le niveau sont passes en argument), prouvee sur poste :
 * firmware/test/status-led (T8 et suivants).
 */
#ifndef BUTTON_HOLD_H
#define BUTTON_HOLD_H

#include <stdbool.h>
#include <stdint.h>

#define BUTTON_HOLD_SAMPLE_MS    10u      /* le pas de lecture */
#define BUTTON_HOLD_DEBOUNCE     3u       /* lectures de suite pour compter un appui OU un relachement */
#define BUTTON_HOLD_RETURN_MS    3000u    /* duree tenue qui demande le retour au launcher */
#define BUTTON_HOLD_SETTLE_MS    100u     /* attente apres le relachement, avant de redemarrer */
#define BUTTON_HOLD_STUCK_MS     30000u   /* tenu plus longtemps apres l'effacement : signale */

typedef enum {
    BUTTON_HOLD_IDLE = 0,      /* bouton relache, ou pas encore vu relache (bloque) */
    BUTTON_HOLD_HOLDING,       /* appui franc en cours, moins de 3 s : la LED le montre */
    BUTTON_HOLD_RETURN,        /* 3 s atteintes : effacer la note MAINTENANT. Rendu UNE fois. */
    BUTTON_HOLD_WAIT_RELEASE,  /* note effacee : attendre le relachement, la LED dit « relache » */
    BUTTON_HOLD_STUCK,         /* toujours tenu 30 s apres l'effacement : a journaliser. Rendu UNE fois. */
    BUTTON_HOLD_RESTART,       /* relache et stabilise : redemarrer. Rendu UNE fois. */
} button_hold_state_t;

typedef enum {
    BUTTON_PHASE_LISTEN = 0,   /* on ecoute l'appui long */
    BUTTON_PHASE_RELEASE,      /* note effacee, on attend le relachement */
    BUTTON_PHASE_DONE,         /* redemarrage demande, ou retour abandonne : plus rien */
} button_hold_phase_t;

typedef struct {
    button_hold_phase_t phase;
    bool     armed;        /* la broche a ete vue haute au moins une fois */
    uint32_t lows;         /* lectures basses de suite */
    uint32_t highs;        /* lectures hautes de suite (phase de relachement) */
    uint32_t down_ms;      /* debut de l'appui en cours */
    uint32_t erased_ms;    /* instant ou le retour a ete demande (note effacee) */
    uint32_t up_ms;        /* debut du relachement en cours */
    bool     stuck_told;   /* bouton bloque deja signale */
} button_hold_t;

void button_hold_init(button_hold_t *h);

/* Une lecture : `low` vrai si la broche est a la masse, a l'instant `now_ms`. */
button_hold_state_t button_hold_step(button_hold_t *h, bool low, uint32_t now_ms);

/* L'effacement de la note a echoue : le retour est abandonne, plus rien ne sera rendu. */
void button_hold_abort(button_hold_t *h);

#endif /* BUTTON_HOLD_H */
