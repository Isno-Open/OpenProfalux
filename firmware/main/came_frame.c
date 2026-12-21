/* came_frame : construction PURE d'une trame CAME TOP-432 (voir came_tx.h). Sans radio ni
 * ESP-IDF : le banc firmware/test/rx-decoders la rejoue a travers le decodeur d'ecoute. */
#include "came_tx.h"

/* Une cellule = (niveau, duree). Ajoute une paire haut/bas a la liste si la place le permet. */
static int push(uint8_t *lv, uint32_t *us, int n, int max, uint32_t hi, uint32_t lo) {
    if (n + 2 > max) return -1;
    lv[n] = 1; us[n] = hi; n++;
    lv[n] = 0; us[n] = lo; n++;
    return n;
}

int came_tx_build_frame(uint16_t code12, uint8_t *levels, uint32_t *us, int max) {
    if (!levels || !us) return 0;
    int n = 0;
    /* Cellule de start : impulsion courte (le decodeur la compte comme 13e cellule, extrait @1:{12}). */
    n = push(levels, us, n, max, CAME_TX_SHORT_US, CAME_TX_SHORT_US);
    if (n < 0) return 0;
    /* 12 bits, MSB d'abord. Mapping cale par round-trip rtl_433 (voir came_tx.h) :
     * bit 0 -> longue haute + creux court ; bit 1 -> courte haute + creux long. */
    for (int i = CAME_TX_CODE_BITS - 1; i >= 0; i--) {
        const int b = (code12 >> i) & 1;
        n = b ? push(levels, us, n, max, CAME_TX_SHORT_US, CAME_TX_LONG_US)
              : push(levels, us, n, max, CAME_TX_LONG_US,  CAME_TX_SHORT_US);
        if (n < 0) return 0;
    }
    /* Silence inter-trame : on rallonge le dernier creux (porteuse coupee). */
    if (n >= 1) us[n - 1] = CAME_TX_GAP_US;
    return n;
}

