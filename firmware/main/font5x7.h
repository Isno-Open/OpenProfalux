#pragma once
/* Police bitmap 5 x 7 (voir font5x7.c pour sa provenance et sa licence). Pure : se compile aussi sur
 * le poste, pour le banc de l'ecran (firmware/test/display). */
#include <stdint.h>

#define FONT5X7_W      5      /* colonnes dessinees par caractere */
#define FONT5X7_H      7      /* lignes dessinees par caractere (bit 0 = la plus haute) */
#define FONT5X7_FIRST  0x20   /* espace */
#define FONT5X7_LAST   0x7E   /* tilde */

extern const uint8_t FONT5X7[FONT5X7_LAST - FONT5X7_FIRST + 1][FONT5X7_W];
