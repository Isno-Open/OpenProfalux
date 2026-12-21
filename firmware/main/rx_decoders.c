/* rx_decoders : voir rx_decoders.h. */
#include "rx_decoders.h"
#include <string.h>
#include "came_tx.h"
#include "rx_confirm.h"
#include "somfy_rts.h"

/* Tolerances de lecture, en pour cent de la duree nominale. Ce sont des choix du DECODEUR, pas des
 * valeurs de protocole : la demodulation OOK du CC1101 etire ou raccourcit les impulsions de
 * quelques dizaines de microsecondes, et l'oscillateur d'une telecommande derive. */
#define TOL_PCT      35   /* une duree lue a plus ou moins 35 % de la nominale */
#define GLITCH_PCT   30   /* un front plus court que 30 % de l'unite la plus courte est du bruit */

static bool near(uint32_t d, uint32_t nominal) {
    uint32_t tol = nominal * TOL_PCT / 100;
    return d + tol >= nominal && d <= nominal + tol;
}

/* ── Fronts d'un flux de symboles, sans tableau : parasites jetes, niveaux egaux fusionnes ── */
typedef struct {
    const kq_sym_t *raw;
    size_t n, i;          /* symbole courant */
    int k;                /* moitie courante (0 = duration0, 1 = duration1) */
    uint32_t glitch;
    bool done;
    bool final;           /* fin de reception : la fin des donnees est un silence (voir edge) */
    bool synth;           /* le silence final a deja ete rendu */
    bool last_high;       /* le dernier front rendu des donnees etait haut */
    bool have;            /* un front est en attente (pend_*) */
    uint8_t pend_lvl; uint32_t pend_dur; size_t pend_src;
} edges_t;

static void edges_init(edges_t *e, const kq_sym_t *raw, size_t n, size_t from, uint32_t glitch, bool final) {
    memset(e, 0, sizeof *e);
    e->raw = raw; e->n = n; e->i = from; e->glitch = glitch; e->final = final;
}

/* Moitie brute suivante. false a la fin des donnees (ou au marqueur de fin du pilote, duree 0). */
static bool half(edges_t *e, uint8_t *lvl, uint32_t *dur, size_t *src) {
    if (e->done || e->i >= e->n) { e->done = true; return false; }
    const kq_sym_t *s = &e->raw[e->i];
    uint32_t d = e->k ? s->duration1 : s->duration0;
    uint8_t  l = e->k ? s->level1 : s->level0;
    *src = e->i;
    if (e->k) { e->k = 0; e->i++; } else e->k = 1;
    if (d == 0) { e->done = true; return false; }
    *lvl = l; *dur = d;
    return true;
}

/* Front suivant : *open = c'est le dernier des donnees, il peut encore s'allonger.
 * En fin de reception (final), la fin des donnees EST un silence : le RMT clot la reception par un
 * marqueur de duree 0 a la place du dernier bas. Le dernier front n'est donc pas ouvert, et s'il est
 * haut, un bas de duree illimitee le suit : la trame qui finit par un demi-symbole bas (Somfy) ou par
 * le creux de sa derniere cellule (CAME) se lit en entier. */
static bool edge(edges_t *e, uint8_t *lvl, uint32_t *dur, size_t *src, bool *open) {
    uint8_t l; uint32_t d; size_t s;
    while (half(e, &l, &d, &s)) {
        if (d < e->glitch) continue;   /* parasite de demodulation */
        if (!e->have) { e->have = true; e->pend_lvl = l; e->pend_dur = d; e->pend_src = s; continue; }
        if (l == e->pend_lvl) { e->pend_dur += d; continue; }
        *lvl = e->pend_lvl; *dur = e->pend_dur; *src = e->pend_src; *open = false;
        e->pend_lvl = l; e->pend_dur = d; e->pend_src = s;
        return true;
    }
    if (!e->have) {
        if (!e->final || e->synth || !e->last_high) return false;
        e->synth = true;   /* le silence qui clot la reception */
        *lvl = 0; *dur = UINT32_MAX / 2; *src = e->n ? e->n - 1 : 0; *open = false;
        return true;
    }
    *lvl = e->pend_lvl; *dur = e->pend_dur; *src = e->pend_src; *open = !e->final;
    e->last_high = e->pend_lvl == 1;
    e->have = false;
    return true;
}

/* ── KeeLoq ── */
int rx_decode_keeloq(const kq_sym_t *raw, size_t n, char *out, int max_bits, int *out_te, bool final, size_t *keep_from) {
    return keeloq_decode_tail(raw, n, out, max_bits, out_te, final, keep_from);
}

/* ── Somfy RTS ──
 * Miroir de somfy_rts_tx_pulses : sync logiciel (haut de SW_SYNC_US), un demi-symbole bas de
 * bourrage, puis 2 x FRAME_BITS demi-symboles Manchester, niveaux egaux fusionnes. Le sync materiel
 * (haut de HW_SYNC_US) et le wakeup ne se confondent pas avec le sync logiciel (durees distinctes
 * au-dela de la tolerance). Le dernier demi-symbole, s'il est bas, se fond dans le silence
 * inter-trame : il est alors complete. */
int rx_decode_somfy_rts(const kq_sym_t *raw, size_t n, char *out, int max_bits, int *out_te, bool final, size_t *keep_from) {
    (void)out_te;
    const uint32_t H = SOMFY_RTS_HALF_SYMBOL_US;
    const int halves_needed = 2 * SOMFY_RTS_FRAME_BITS;
    if (keep_from) *keep_from = n;
    if (max_bits < SOMFY_RTS_FRAME_BITS + 1) return -1;
    edges_t e;
    edges_init(&e, raw, n, 0, H * GLITCH_PCT / 100, final);
    uint8_t l; uint32_t d; size_t src; bool open;
    int best = -4;
    while (edge(&e, &l, &d, &src, &open)) {
        if (l != 1 || !near(d, SOMFY_RTS_SW_SYNC_US) || open) continue;
        /* Candidat : on lit la trame sur une copie de l'iterateur, pour reprendre le scan sinon. */
        const size_t sync_src = src;
        edges_t f = e;
        char sym[2 * SOMFY_RTS_FRAME_BITS + 1];
        int h = 0;
        bool first = true, ran_out = false, broken = false;
        size_t last_src = src;
        while (h < halves_needed) {
            if (!edge(&f, &l, &d, &src, &open)) { ran_out = true; break; }
            last_src = src;
            int k = near(d, H) ? 1 : near(d, 2 * H) ? 2 : 0;
            if (first) {   /* le bas qui suit le sync : un demi-symbole de bourrage, peut-etre fondu */
                first = false;
                if (l != 0 || k == 0) { broken = true; break; }
                k -= 1;
            } else if (k == 0) {
                /* Le dernier demi-symbole bas se fond dans le silence qui suit la trame. */
                if (l == 0 && h == halves_needed - 1 && d > 2 * H) k = 1;
                else if (open && d < 2 * H) { ran_out = true; break; }   /* front en cours */
                else { broken = true; break; }
            }
            if (open && !(l == 0 && h + k >= halves_needed)) { ran_out = true; break; }
            for (int j = 0; j < k && h < halves_needed; j++) sym[h++] = l ? '1' : '0';
        }
        if (ran_out) {
            if (!final) { if (keep_from) *keep_from = sync_src; return best; }
            continue;
        }
        if (broken || h != halves_needed) continue;
        sym[h] = 0;
        uint8_t bytes[SOMFY_RTS_FRAME_BYTES];
        somfy_rts_frame_t fr;
        if (somfy_rts_demanchester(sym, bytes) != 0) { if (best < 1) best = 1; continue; }
        if (!somfy_rts_unpack(bytes, &fr)) { if (best < 1) best = 1; continue; }   /* somme fausse */
        for (int b = 0; b < SOMFY_RTS_FRAME_BITS; b++)
            out[b] = ((bytes[b >> 3] >> (7 - (b & 7))) & 1) ? '1' : '0';
        out[SOMFY_RTS_FRAME_BITS] = 0;
        if (keep_from) *keep_from = last_src + 1 < n ? last_src + 1 : n;
        return SOMFY_RTS_FRAME_BITS;
    }
    return best;
}

/* ── CAME TOP-432 ──
 * Miroir de came_tx_build_frame : apres un silence, une cellule de start (haut court, bas court) puis
 * CODE_BITS cellules : 0 = haut long + bas court, 1 = haut court + bas long ; le bas de la derniere se
 * fond dans le silence inter-trame. Pas de somme de controle : la confirmation (#39) compte double. */
int rx_decode_came_top432(const kq_sym_t *raw, size_t n, char *out, int max_bits, int *out_te, bool final, size_t *keep_from) {
    (void)out_te;
    const uint32_t S = CAME_TX_SHORT_US, L = CAME_TX_LONG_US;
    const uint32_t gap_min = 3 * L;   /* au-dela de toute cellule : un silence entre trames */
    if (keep_from) *keep_from = n;
    if (max_bits < CAME_TX_CODE_BITS + 1) return -1;
    edges_t e;
    edges_init(&e, raw, n, 0, S * GLITCH_PCT / 100, final);
    uint8_t l; uint32_t d; size_t src; bool open;
    int best = -4;
    while (edge(&e, &l, &d, &src, &open)) {
        if (l != 0 || d < gap_min || open) continue;   /* ancre : un silence */
        edges_t f = e;
        size_t first_src = src + 1, last_src = src;
        int cells = 0;
        bool ran_out = false, broken = false;
        char bits[CAME_TX_CODE_BITS + 1];
        while (cells < 1 + CAME_TX_CODE_BITS) {
            uint8_t lh, ll; uint32_t dh, dl; size_t sh, sl; bool oh, ol;
            if (!edge(&f, &lh, &dh, &sh, &oh) || oh) { ran_out = true; break; }
            if (cells == 0) first_src = sh;
            bool hs = near(dh, S), hl = near(dh, L);
            if (lh != 1 || (!hs && !hl)) { broken = true; break; }
            if (!edge(&f, &ll, &dl, &sl, &ol)) { ran_out = true; break; }
            last_src = sl;
            const bool last_cell = cells == CAME_TX_CODE_BITS;
            if (ll != 0) { broken = true; break; }
            if (cells == 0) {   /* start : court, court */
                if (!hs || !near(dl, S)) { broken = true; break; }
            } else if (last_cell) {
                if (ol && dl < gap_min) { ran_out = true; break; }   /* le silence n'est pas encore la */
                if (dl < (hs ? L : S) * (100 - TOL_PCT) / 100) { broken = true; break; }
                bits[cells - 1] = hs ? '1' : '0';
            } else {
                if (hs ? !near(dl, L) : !near(dl, S)) { broken = true; break; }   /* bas complementaire */
                bits[cells - 1] = hs ? '1' : '0';
            }
            cells++;
        }
        if (ran_out) {
            if (!final) { if (keep_from) *keep_from = first_src; return best; }
            continue;
        }
        if (broken) { if (cells > 1 && best < cells - 1) best = cells - 1; continue; }
        memcpy(out, bits, CAME_TX_CODE_BITS);
        out[CAME_TX_CODE_BITS] = 0;
        /* On garde le symbole du silence final : il est l'ancre de la trame suivante. Il ne porte
         * plus que le dernier haut de cette trame, qui ne refait pas une trame (#39). */
        if (keep_from) *keep_from = last_src < n ? last_src : n;
        return CAME_TX_CODE_BITS;
    }
    return best;
}

static const rx_decoder_desc_t s_decoders[RX_DEC_COUNT] = {
    [RX_DEC_KEELOQ]      = { RX_DEC_NAME_KEELOQ,      RXC_FULL_BITS,        RXC_CMP_BITS,         false, rx_decode_keeloq },
    [RX_DEC_SOMFY_RTS]   = { RX_DEC_NAME_SOMFY_RTS,   SOMFY_RTS_FRAME_BITS, SOMFY_RTS_FRAME_BITS, false, rx_decode_somfy_rts },
    [RX_DEC_CAME_TOP432] = { RX_DEC_NAME_CAME_TOP432, CAME_TX_CODE_BITS,    CAME_TX_CODE_BITS,    true,  rx_decode_came_top432 },
};

const rx_decoder_desc_t *rx_decoder(int d) {
    return (d >= 0 && d < RX_DEC_COUNT) ? &s_decoders[d] : NULL;
}

static uint32_t lsb_field(const char *b, int from, int len) {
    uint32_t v = 0;
    for (int i = 0; i < len; i++) if (b[from + i] == '1') v |= (1u << i);
    return v;
}

bool rx_decoder_fields(int d, const char *bits, uint32_t *id, uint8_t *button, uint32_t *rolling, bool *has_rolling) {
    const rx_decoder_desc_t *dec = rx_decoder(d);
    if (!dec || !bits || (int)strlen(bits) < dec->cmp_bits) return false;
    *has_rolling = true;
    switch (d) {
    case RX_DEC_KEELOQ:
        *id = lsb_field(bits, 32, 28); *button = (uint8_t)lsb_field(bits, 60, 4); *rolling = lsb_field(bits, 0, 32);
        return true;
    case RX_DEC_SOMFY_RTS: {
        uint8_t bytes[SOMFY_RTS_FRAME_BYTES] = {0};
        for (int b = 0; b < SOMFY_RTS_FRAME_BITS; b++) if (bits[b] == '1') bytes[b >> 3] |= (uint8_t)(1u << (7 - (b & 7)));
        somfy_rts_frame_t f;
        if (!somfy_rts_unpack(bytes, &f)) return false;
        *id = f.address; *button = (uint8_t)f.cmd; *rolling = f.rolling_code;
        return true;
    }
    case RX_DEC_CAME_TOP432: {
        uint32_t code = 0;
        for (int i = 0; i < CAME_TX_CODE_BITS; i++) code = (code << 1) | (bits[i] == '1');
        *id = code; *button = 0; *rolling = 0; *has_rolling = false;
        return true;
    }
    default:
        return false;
    }
}
