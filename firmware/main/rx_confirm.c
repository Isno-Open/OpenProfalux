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

void rx_lone_reset(rx_lone_t *l) {
    l->bits[0] = 0; l->since_us = 0; l->rssi = 0; l->burst[0] = 0; l->burst_us = 0;
}

bool rx_confirm_single(const char *bits, int n, bool known_serial) {
    if (!bits || !known_serial || n < RXC_FULL_BITS || (int)strlen(bits) < RXC_FULL_BITS) return false;
    int ones = 0;
    for (int i = 60; i < 64; i++) {                 /* bouton : bits 60..63 */
        if (bits[i] == '1') ones++;
        else if (bits[i] != '0') return false;
    }
    return ones == 1;
}

/* Serial : bits 32..59 de la trame (ordre du fil). */
#define SERIAL_FROM 32
#define SERIAL_BITS 28

/* Bits du code tournant (0..31) qui different entre deux trames. */
static int hop_flips(const char *a, const char *b) {
    int d = 0;
    for (int i = 0; i < 32; i++) d += a[i] != b[i];
    return d;
}

/* Trame en attente restee seule : livree (66 bits et RSSI), sauf trop vieille (ecoute en pause). */
static rx_accept_t release_lone(rx_lone_t *l, int64_t age, char *lone_out, int8_t *lone_rssi) {
    rx_accept_t r = RXA_NONE;
    if (age <= RXC_WINDOW_MAX_US) {
        memcpy(lone_out, l->bits, RXC_FULL_BITS + 1);
        if (lone_rssi) *lone_rssi = l->rssi;
        r = RXA_LONE;
    }
    l->bits[0] = 0;
    return r;
}

rx_accept_t rx_accept(rx_confirm_t *c, rx_lone_t *l, const char *bits, int n, int8_t rssi,
                      bool known, int64_t now_us, char *lone_out, int8_t *lone_rssi) {
    rx_accept_t r = RXA_NONE;
    bool frame = bits && n >= RXC_CMP_BITS;
    if (l->bits[0]) {
        int64_t age = now_us - l->since_us;
        bool same_remote = frame && memcmp(bits + SERIAL_FROM, l->bits + SERIAL_FROM, SERIAL_BITS) == 0;
        bool repeat = same_remote && memcmp(bits, l->bits, RXC_CMP_BITS) == 0;
        if (same_remote && !repeat && age >= RXC_LONE_HOLD_US) {
            /* Echue pendant la fenetre d'ecoute : elle est restee seule, c'est un appui. La trame de
             * la meme telecommande est alors un appui suivant, traite plus bas. */
            r = release_lone(l, age, lone_out, lone_rssi);
        } else if (same_remote) {
            /* La meme telecommande reparle a temps : sa repetition (la paire confirme plus bas,
             * comme avant) ou une autre trame d'elle (l'une des deux est abimee). Pas de livraison,
             * et une trame differente ouvre une rafale : elle ne sera pas mise en attente a son tour. */
            if (!repeat) {
                memcpy(l->burst, bits, RXC_CMP_BITS); l->burst[RXC_CMP_BITS] = 0;
                l->burst_us = now_us;
            }
            l->bits[0] = 0;
        } else if (frame || age >= RXC_LONE_HOLD_US) {
            /* Restee seule : une autre telecommande parle, ou rien pendant RXC_LONE_HOLD_US. */
            r = release_lone(l, age, lone_out, lone_rssi);
        }
    }
    if (!frame) return r;
    /* La trame passe TOUJOURS par la confirmation par paire (#39) : rien ne change pour elle.
     * Elle ne peut pas confirmer ET liberer une trame en attente : celle-ci est la derniere
     * poussee, une trame identique l'a oubliee plus haut et une differente ne la confirme pas. */
    if (rx_confirm_push(c, bits, n, now_us)) {
        memcpy(l->burst, bits, RXC_CMP_BITS); l->burst[RXC_CMP_BITS] = 0;
        l->burst_us = now_us;
        return RXA_CONFIRMED;
    }
    /* Suite d'une rafale (paire confirmee, ou deux trames differentes de la meme telecommande),
     * sans pause : pas un nouvel appui. Plus tard (reception clairsemee, jusqu'a RXC_WINDOW_MAX_US),
     * une trame dont le code tournant ne differe que de quelques bits est une copie abimee : un
     * nouvel appui chiffre en change une quinzaine en moyenne. */
    bool same_burst_remote = l->burst[0] && memcmp(bits + SERIAL_FROM, l->burst + SERIAL_FROM, SERIAL_BITS) == 0;
    int64_t burst_age = now_us - l->burst_us;
    bool in_burst = same_burst_remote && burst_age <= RXC_LONE_HOLD_US;
    bool late_copy = same_burst_remote && burst_age <= RXC_WINDOW_MAX_US
                  && hop_flips(bits, l->burst) <= RXC_COPY_MAX_FLIPS;
    if (in_burst || late_copy) { l->burst_us = now_us; return r; }
    if (rx_confirm_single(bits, n, known)) {
        memcpy(l->bits, bits, RXC_FULL_BITS); l->bits[RXC_FULL_BITS] = 0;
        l->since_us = now_us; l->rssi = rssi;
    }
    return r;
}
