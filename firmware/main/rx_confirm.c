/* rx_confirm : voir rx_confirm.h. */
#include "rx_confirm.h"
#include <string.h>

void rx_confirm_reset(rx_confirm_t *c) {
    c->last[0] = 0; c->last_us = 0; c->full[0] = 0; c->weak = false; c->series = 0; c->first_us = 0;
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
    if (!same) { c->full[0] = 0; c->series++; c->first_us = now_us; }   /* une nouvelle serie : un nouvel appui */
    else if (prev_full && !c->full[0]) memcpy(c->full, c->last, (size_t)full_bits + 1);
    memcpy(c->last, bits, (size_t)n); c->last[n] = 0;
    c->last_us = now_us;
    if (same && n == full_bits) memcpy(c->full, c->last, (size_t)full_bits + 1);
    c->weak = same && age > RXC_WINDOW_US;
    return same;
}

void rx_lone_reset(rx_lone_t *l) {
    memset(l, 0, sizeof *l);
}

void rx_lone_drop_held(rx_lone_t *l) {
    for (int i = 0; i < RXC_LONE_REMOTES; i++) l->remote[i].bits[0] = 0;
    l->ndue = 0;
}

bool rx_press_newer(int64_t *last_us, int64_t at_us) {
    if (at_us < *last_us) return false;
    *last_us = at_us;
    return true;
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

static void burst_note(rx_remote_t *m, const char *bits, int64_t now_us) {
    memcpy(m->burst, bits, RXC_CMP_BITS); m->burst[RXC_CMP_BITS] = 0;
    m->burst_us = now_us;
}

/* Range un appui a livrer a sa place, par heure de RECEPTION : deux telecommandes du meme volet dont les
 * attentes echoient ensemble se livrent dans l'ordre des appuis, pas dans celui des cases. */
static void due_push(rx_lone_t *l, const rx_remote_t *m) {
    if (l->ndue == RXC_LONE_REMOTES) {   /* l'appelant ne vide pas la file : le plus ancien est perdu */
        memmove(&l->due[0], &l->due[1], sizeof l->due[0] * (size_t)(l->ndue - 1));
        l->ndue--;
    }
    int at = l->ndue;
    while (at > 0 && l->due[at - 1].since_us > m->since_us) { l->due[at] = l->due[at - 1]; at--; }
    memcpy(l->due[at].bits, m->bits, sizeof l->due[at].bits);
    l->due[at].since_us = m->since_us;
    l->due[at].rssi = m->rssi;
    l->ndue++;
}

bool rx_lone_next(rx_lone_t *l, char *lone_out, int8_t *lone_rssi) {
    if (l->ndue == 0) return false;
    memcpy(lone_out, l->due[0].bits, RXC_FULL_BITS + 1);
    if (lone_rssi) *lone_rssi = l->due[0].rssi;
    l->lone_us = l->due[0].since_us;
    l->ndue--;
    memmove(&l->due[0], &l->due[1], sizeof l->due[0] * (size_t)l->ndue);
    return true;
}

/* Trame en attente restee seule : a livrer (66 bits et RSSI), sauf trop vieille (ecoute en pause). Livree,
 * elle devient la reference de sa rafale : sa repetition abimee, arrivee plus tard, est une copie. */
static void release_lone(rx_lone_t *l, rx_remote_t *m, int64_t age) {
    if (age <= RXC_WINDOW_MAX_US) {
        due_push(l, m);
        burst_note(m, m->bits, m->since_us);
    }
    m->bits[0] = 0;
}

/* La place suivie de cette telecommande, ou NULL. */
static rx_remote_t *remote_find(rx_lone_t *l, const char *bits) {
    for (int i = 0; i < RXC_LONE_REMOTES; i++)
        if (l->remote[i].serial[0] && memcmp(l->remote[i].serial, bits + SERIAL_FROM, SERIAL_BITS) == 0)
            return &l->remote[i];
    return NULL;
}

/* Une place pour cette telecommande : libre, sinon la plus ancienne sans trame en attente,
 * sinon la plus ancienne (sa trame en attente est perdue, jamais livree a tort). */
static rx_remote_t *remote_take(rx_lone_t *l, const char *bits) {
    rx_remote_t *best = NULL;
    for (int i = 0; i < RXC_LONE_REMOTES && !best; i++)
        if (!l->remote[i].serial[0]) best = &l->remote[i];
    for (int pass = 0; pass < 2 && !best; pass++) {
        for (int i = 0; i < RXC_LONE_REMOTES; i++) {
            rx_remote_t *m = &l->remote[i];
            if (pass == 0 && m->bits[0]) continue;
            int64_t seen = m->bits[0] && m->since_us > m->burst_us ? m->since_us : m->burst_us;
            int64_t best_seen = !best ? 0 : best->bits[0] && best->since_us > best->burst_us ? best->since_us : best->burst_us;
            if (!best || seen < best_seen) best = m;
        }
    }
    memset(best, 0, sizeof *best);
    memcpy(best->serial, bits + SERIAL_FROM, SERIAL_BITS);
    return best;
}

unsigned rx_accept(rx_confirm_t *c, rx_lone_t *l, const char *bits, int n, int8_t rssi,
                   bool known, int64_t now_us, char *lone_out, int8_t *lone_rssi) {
    unsigned r = RXA_NONE;
    bool frame = bits && n >= RXC_CMP_BITS;
    rx_remote_t *me = frame ? remote_find(l, bits) : NULL;
    /* La trame passe TOUJOURS par la confirmation par paire (#39) : rien ne change pour elle. */
    bool confirmed = frame && rx_confirm_push(c, bits, n, now_us);
    if (me && me->bits[0]) {
        int64_t age = now_us - me->since_us;
        bool repeat = memcmp(bits, me->bits, RXC_CMP_BITS) == 0;
        /* Quelques bits du code tournant seulement les separent : la meme trame, dont l'une est abimee.
         * Laquelle, on ne le sait pas : aucune n'est livree seule, meme passe l'echeance. */
        bool copy = hop_flips(bits, me->bits) <= RXC_COPY_MAX_FLIPS;
        if (!repeat && !copy && age >= RXC_LONE_HOLD_US) {
            /* Echue pendant la fenetre d'ecoute : elle est restee seule, c'est un appui. La trame
             * de la meme telecommande est un appui suivant, traite plus bas. */
            release_lone(l, me, age);
        } else {
            /* La meme telecommande reparle a temps : sa repetition (la paire confirme, comme
             * avant) ou une autre trame d'elle (l'une des deux est abimee). Pas de livraison,
             * et une trame differente ouvre une rafale : elle ne sera pas mise en attente. */
            if (!repeat) burst_note(me, bits, now_us);
            me->bits[0] = 0;
        }
    }
    if (confirmed) {
        if (!me) me = remote_take(l, bits);
        /* Le moment de l'APPUI : une autre telecommande entendue au milieu de la rafale ouvre une serie
         * de plus, mais c'est toujours le meme appui (meme code tournant). */
        bool ongoing = me->press[0] && now_us - me->press_seen_us <= RXC_WINDOW_MAX_US && memcmp(me->press, bits, RXC_CMP_BITS) == 0;
        if (!ongoing) {
            memcpy(me->press, bits, RXC_CMP_BITS); me->press[RXC_CMP_BITS] = 0;
            me->press_us = c->first_us;
        }
        me->press_seen_us = now_us;
        l->confirmed_us = me->press_us;
        burst_note(me, bits, now_us);
        r |= RXA_CONFIRMED;
    } else if (frame) {
        /* Suite d'une rafale (paire confirmee, ou deux trames differentes de la meme
         * telecommande), sans pause : pas un nouvel appui. Plus tard (reception clairsemee,
         * jusqu'a RXC_WINDOW_MAX_US), une trame dont le code tournant ne differe que de quelques
         * bits est une copie abimee : un nouvel appui chiffre en change une quinzaine en moyenne. */
        int64_t burst_age = me && me->burst[0] ? now_us - me->burst_us : -1;
        bool in_burst = burst_age >= 0 && burst_age < RXC_LONE_HOLD_US;
        bool late_copy = burst_age >= 0 && burst_age <= RXC_WINDOW_MAX_US
                      && hop_flips(bits, me->burst) <= RXC_COPY_MAX_FLIPS;
        if (in_burst || late_copy) {
            me->burst_us = now_us;
        } else if (rx_confirm_single(bits, n, known)) {
            if (!me) me = remote_take(l, bits);
            if (!me->bits[0]) {
                memcpy(me->bits, bits, RXC_FULL_BITS); me->bits[RXC_FULL_BITS] = 0;
                me->since_us = now_us; me->rssi = rssi;
            }
        } else if (known) {
            /* Trame d'une telecommande connue qui ne peut pas etre livree seule (64 bits, deux
             * boutons) : elle ouvre quand meme sa rafale, pour que la trame suivante, differente,
             * ne soit pas mise en attente a sa place (revue Codex de la PR #196). */
            if (!me) me = remote_take(l, bits);
            burst_note(me, bits, now_us);
        }
    }
    /* Les autres attentes echues (rien d'elles pendant RXC_LONE_HOLD_US), meme si la trame de cet
     * appel confirme une paire : une autre telecommande qui repete ne doit pas les retenir. Une autre
     * telecommande qui parle ne les libere pas plus tot. */
    for (int i = 0; i < RXC_LONE_REMOTES; i++) {
        rx_remote_t *m = &l->remote[i];
        if (m->bits[0] && now_us - m->since_us >= RXC_LONE_HOLD_US)
            release_lone(l, m, now_us - m->since_us);
    }
    if (rx_lone_next(l, lone_out, lone_rssi)) r |= RXA_LONE;
    return r;
}
