/*
 * pfx_buttons.h : les boutons d'une telecommande Profalux 0x067, et les commandes qu'ils portent.
 *
 * Directions corrigees d'apres test reel FranciaFlex M4G (2026-08-28). Une seule definition, lue par
 * l'emission (pfx_enrol, shutters), par l'affectation d'une telecommande captee a un volet (shutters) et par
 * le suivi de la telecommande d'origine pendant un enrolement (enrol_remote). Unite PURE : testable sur PC.
 */
#pragma once
#include <stdint.h>

#define PFX_BTN_UP     0x2
#define PFX_BTN_STOP   0x4
#define PFX_BTN_DOWN   0x8

/* Une commande d'un volet et le bouton qui la porte. `action` est la valeur qui part sur le fil
 * ("up", "stop", "down") : celle de /api/remote/attach, de la reponse d'enregistrement d'un volet enrole, et
 * des commandes du volet. */
typedef struct { const char *action; uint8_t button; } pfx_move_t;
#define PFX_MOVE_COUNT 3
/* Dans l'ordre du pave : montee, arret, descente. */
extern const pfx_move_t PFX_MOVES[PFX_MOVE_COUNT];
/* Bouton de la commande `action` ("up", "stop", "down"), 0 si ce n'est pas une commande du pave. */
uint8_t pfx_move_button(const char *action);
