/* rx_confirm : voir rx_confirm.h. */
#include "rx_confirm.h"
#include <string.h>

void rx_confirm_reset(rx_confirm_t *c) {
    c->last[0] = 0; c->last_us = 0; c->full[0] = 0; c->weak = false; c->series = 0;
}

bool rx_confirm_push(rx_confirm_t *c, const char *bits, int n, int64_t now_us) {
    return rx_confirm_push_bits(c, bits, n, RXC_CMP_BITS, RXC_FULL_BITS, now_us);
}

bool rx_confirm_push_bits(rx_confirm_t *c, const char *bits, int n, int cmp_bits, int full_bits, int64_t now_us) {
    return rx_confirm_push_window(c, bits, n, cmp_bits, full_bits, RXC_WINDOW_MAX_US, now_us);
}

bool rx_confirm_push_window(rx_confirm_t *c, const char *bits, int n, int cmp_bits, int full_bits,
                            int64_t window_max_us, int64_t now_us) {
    if (!bits || cmp_bits < 1 || full_bits < cmp_bits || full_bits > RXC_FULL_BITS || n < cmp_bits) return false;
    if (n > full_bits) n = full_bits;
    /* Fenetre adaptative : on confirme jusqu'a RXC_WINDOW_MAX_US (reception faible). L'ecart a
     * la trame precedente dit si la confirmation est rapide (normale) ou lente (signal faible). */
    int64_t age = c->last[0] ? now_us - c->last_us : 0;
    bool same = c->last[0] && age <= window_max_us
             && (int)strlen(c->last) >= cmp_bits && memcmp(c->last, bits, (size_t)cmp_bits) == 0;
    /* Trame de 66 bits de la serie : on la garde d'une trame a l'autre tant que la serie dure
     * (la premiere trame peut etre la complete, et la seconde coupee au 64e bit). */
    bool prev_full = same && (int)strlen(c->last) == full_bits;
    if (!same) { c->full[0] = 0; c->series++; }   /* une nouvelle serie : un nouvel appui */
    else if (prev_full && !c->full[0]) memcpy(c->full, c->last, (size_t)full_bits + 1);
    memcpy(c->last, bits, (size_t)n); c->last[n] = 0;
    c->last_us = now_us;
    if (same && n == full_bits) memcpy(c->full, c->last, (size_t)full_bits + 1);
    c->weak = same && age > RXC_WINDOW_US;
    return same;
}
