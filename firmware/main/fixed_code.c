/* Encodeur a code fixe : construire et decoder une trame (voir fixed_code.h). */
#include "fixed_code.h"
#include <stddef.h>

static bool cell_empty(fixed_code_cell_t c) { return !c.high && !c.low; }
static bool cell_ok(fixed_code_cell_t c) {
    return c.high && c.low && c.high <= FIXED_CODE_UNITS_MAX && c.low <= FIXED_CODE_UNITS_MAX;
}

bool fixed_code_frame_ok(const fixed_code_frame_t *f) {
    if (!f || f->te_us < FIXED_CODE_TE_MIN_US || f->te_us > FIXED_CODE_TE_MAX_US) return false;
    if (!f->bits || f->bits > FIXED_CODE_BITS_MAX) return false;
    if (!cell_ok(f->zero) || !cell_ok(f->one)) return false;
    if (f->zero.high == f->one.high && f->zero.low == f->one.low) return false;
    return cell_empty(f->start) || cell_ok(f->start);
}

static int push(uint8_t *lv, uint32_t *us, int n, int max, fixed_code_cell_t c, uint16_t te) {
    if (n < 0 || n + 2 > max) return -1;
    lv[n] = 1; us[n] = (uint32_t)c.high * te; n++;
    lv[n] = 0; us[n] = (uint32_t)c.low * te;  n++;
    return n;
}

int fixed_code_build(const fixed_code_frame_t *f, uint32_t code, uint8_t *levels, uint32_t *us, int max) {
    if (!fixed_code_frame_ok(f) || !levels || !us) return 0;
    int n = 0;
    if (!cell_empty(f->start)) n = push(levels, us, n, max, f->start, f->te_us);
    for (int k = 0; k < f->bits; k++) {
        const int bit = f->lsb_first ? k : f->bits - 1 - k;
        n = push(levels, us, n, max, ((code >> bit) & 1u) ? f->one : f->zero, f->te_us);
    }
    return n < 0 ? 0 : n;
}

/* Le bit d'une impulsion de largeur d : celle des deux largeurs declarees dont elle est la plus proche, -1 si elle
 * sort de la plage plausible (voir fixed_code.h). */
static int bit_of(const fixed_code_frame_t *f, uint32_t d) {
    const uint32_t z = (uint32_t)f->zero.high * f->te_us, o = (uint32_t)f->one.high * f->te_us;
    const uint32_t lo = (z < o ? z : o) / 2, hi = (z > o ? z : o) * 3 / 2;
    if (d < lo || d > hi) return -1;
    const uint32_t dz = d > z ? d - z : z - d, dd = d > o ? d - o : o - d;
    return dz == dd ? -1 : dd < dz;
}

int fixed_code_decode(const fixed_code_frame_t *f, const uint8_t *levels, const uint32_t *us, int n, uint32_t *code) {
    if (!fixed_code_frame_ok(f) || !levels || !us || !code) return -1;
    /* Deux impulsions de largeur egale ne disent pas quel bit est lequel : le decodage par largeur ne s'applique pas. */
    if (f->zero.high == f->one.high) return -1;
    const int skip = cell_empty(f->start) ? 0 : 1, want = skip + f->bits;
    const uint32_t gap = (uint32_t)FIXED_CODE_FRAME_GAP_UNITS * f->te_us;
    int i = 0;
    while (i < n) {
        /* une trame : les impulsions jusqu'au prochain silence (ou la fin de la capture) */
        uint32_t v = 0;
        int pulses = 0;
        bool bad = false;
        for (; i < n; i++) {
            if (!levels[i]) { if (us[i] > gap && pulses) { i++; break; } continue; }
            if (pulses >= skip && pulses < want) {
                const int b = bit_of(f, us[i]);
                if (b < 0) bad = true;
                else if (b) { const int k = pulses - skip; v |= 1u << (f->lsb_first ? k : f->bits - 1 - k); }
            }
            pulses++;
        }
        if (!bad && pulses == want) { *code = v; return 0; }
    }
    return -1;
}
