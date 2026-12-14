#pragma once
/* tx_te : la plage de TE (demi-periode d'un bit, en microsecondes) que la radio accepte a l'emission.
 *
 * Une seule definition : le pilote (cc1101_set_tx_te) ignore un TE hors plage et garde le precedent, la fiche
 * d'un volet le refuse (shutters_set_tx_params), et la session d'enrolement l'ecarte (enrol_tx) pour ne pas
 * afficher ni journaliser un TE qui ne serait pas emis. 0 n'est pas un TE : c'est « heriter du profil ».
 * En-tete pur, sans dependance ESP-IDF. */
#include <stdbool.h>
#include <stdint.h>

#define TX_TE_MIN_US 200u   /* plage du HCS300 */
#define TX_TE_MAX_US 900u

static inline bool tx_te_accepted(uint32_t te_us) { return te_us >= TX_TE_MIN_US && te_us <= TX_TE_MAX_US; }
