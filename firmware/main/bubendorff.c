/* bubendorff : codec pur des volets Bubendorff 868,95 MHz (voir bubendorff.h). */
#include "bubendorff.h"
#include <string.h>

#define FRAME_HEADER        0xA6
#define FRAME_FIXED_HI      0x00
#define FRAME_FIXED_LO      0x01
#define CMD_EARLY_FLAG      0x80      /* pose sur les premiers appuis du cycle */
#define CMD_EARLY_PRESSES   9u
#define COUNTER_WORD_FIRST  0x1680    /* mot de compteur du compteur 0, hors de la suite calculee */
#define CRC_POLY_REFLECTED  0xA001

/* Polynomes des registres a decalage du code tournant, par largeur. */
#define LFSR8_POLY          0x1Du
#define LFSR16_POLY         0x2Du
#define LFSR24_POLY         0x1Bu
#define LFSR32_POLY         0xAFu

static uint32_t lfsr_step(uint32_t x, int width, uint32_t poly) {
    const uint32_t out = (x >> (width - 1)) & 1u;
    const uint32_t mask = width == 32 ? 0xFFFFFFFFu : (1u << width) - 1u;
    x = (x << 1) & mask;
    return out ? x ^ poly : x;
}

/* Octet tire de la source apres `steps` pas. */
static uint32_t source_byte(uint32_t source, int steps) {
    while (steps-- > 0) source = lfsr_step(source, 24, LFSR24_POLY);
    return source & 0xFFu;
}

static bool nibbles_all_differ(uint16_t a, uint16_t b) {
    const uint16_t d = a ^ b;
    return (d & 0xF000) && (d & 0x0F00) && (d & 0x00F0) && (d & 0x000F);
}

/* Mot de compteur : la suite avance jusqu'a ce que ses quatre quartets aient tous change. */
static uint16_t counter_word(uint32_t rounds) {
    uint16_t w = 1;
    while (rounds-- > 0) {
        const uint16_t prev = w;
        do w = (uint16_t)lfsr_step(w, 16, LFSR16_POLY); while (!nibbles_all_differ(w, prev));
    }
    return w;
}

static void rolling_code(const bub_remote_t *r, uint16_t counter, uint16_t *word, uint32_t *code) {
    const uint32_t n = counter % BUB_COUNTER_PERIOD;
    if (n == 0) { *word = COUNTER_WORD_FIRST; *code = r->rolling_seed; return; }

    /* Nombre de pas du registre de 32 bits : il depend du compteur seul. */
    uint32_t hi = 1, lo = 1, steps = 0;
    for (uint32_t i = 0; i < n + 2; i++) {
        const bool twice = hi & 0x80;
        lo = lfsr_step(lo, 24, LFSR24_POLY);
        if (twice) lo = lfsr_step(lo, 24, LFSR24_POLY);
        hi = lfsr_step(hi, 8, LFSR8_POLY);
        steps += (lo & 15u) + 1u;
    }
    uint32_t x = (source_byte(r->source, 1) << 24 | source_byte(r->source, 22) << 16
                | source_byte(r->source, 40) << 8 | source_byte(r->source, 48)) ^ r->rolling_seed;
    for (uint32_t i = 3; i < steps; i++) x = lfsr_step(x, 32, LFSR32_POLY);

    const uint16_t w = counter_word(n + 2);
    const uint32_t mask = source_byte(r->source, w >> 12) << 24
                        | source_byte(r->source, 16 + (w >> 8 & 15)) << 16
                        | source_byte(r->source, 32 + (w >> 4 & 15)) << 8
                        | source_byte(r->source, 48 + (w & 15));
    *word = w;
    *code = x ^ mask;
}

uint16_t bub_crc(const uint8_t *d, int n) {
    uint16_t c = 0;
    for (int i = 0; i < n; i++) {
        c ^= d[i];
        for (int b = 0; b < 8; b++) c = (c & 1) ? (uint16_t)((c >> 1) ^ CRC_POLY_REFLECTED) : (uint16_t)(c >> 1);
    }
    return c;
}

void bub_frame(const bub_remote_t *r, uint16_t counter, bub_cmd_t cmd, uint8_t out[BUB_FRAME_BYTES]) {
    uint16_t word;
    uint32_t code;
    rolling_code(r, counter, &word, &code);
    out[0]  = FRAME_HEADER;
    out[1]  = (uint8_t)(r->source >> 16);
    out[2]  = (uint8_t)(r->source >> 8);
    out[3]  = (uint8_t)r->source;
    out[4]  = FRAME_FIXED_HI;
    out[5]  = FRAME_FIXED_LO;
    out[6]  = (uint8_t)(word >> 8);
    out[7]  = (uint8_t)word;
    out[8]  = (uint8_t)(code >> 24);
    out[9]  = (uint8_t)(code >> 16);
    out[10] = (uint8_t)(code >> 8);
    out[11] = (uint8_t)code;
    out[12] = (uint8_t)cmd;
    if (counter % BUB_COUNTER_PERIOD < CMD_EARLY_PRESSES) out[12] |= CMD_EARLY_FLAG;
    const uint16_t crc = bub_crc(out, BUB_FRAME_BYTES - 2);
    out[13] = (uint8_t)(crc >> 8);
    out[14] = (uint8_t)crc;
}

uint16_t bub_next_counter(uint16_t counter) {
    const uint32_t n = counter % BUB_COUNTER_PERIOD;
    return n == 0 ? 2 : (uint16_t)((n + 1) % BUB_COUNTER_PERIOD);
}

typedef struct { uint8_t *levels; uint32_t *us; int n, max; } train_t;

/* Ajoute `chips` unites au niveau `level`, fondues avec l'impulsion precedente si elle est au meme niveau. */
static void add(train_t *t, uint8_t level, uint32_t chips) {
    if (t->n < 0) return;
    if (t->n > 0 && t->levels[t->n - 1] == level) { t->us[t->n - 1] += chips * BUB_CHIP_US; return; }
    if (t->n >= t->max) { t->n = -1; return; }
    t->levels[t->n] = level;
    t->us[t->n++] = chips * BUB_CHIP_US;
}

static void add_block(train_t *t, const uint8_t bytes[BUB_FRAME_BYTES]) {
    add(t, 1, BUB_CARRIER_CHIPS);
    add(t, 0, 1); add(t, 1, 1);   /* bit de depart */
    for (int i = 0; i < BUB_FRAME_BYTES * 8; i++) {   /* bit faible d'abord ; 1 = haut puis bas, 0 = bas puis haut */
        const uint8_t bit = (bytes[i / 8] >> (i % 8)) & 1;
        add(t, bit, 1); add(t, !bit, 1);
    }
    add(t, 0, BUB_TAIL_CHIPS);
}

int bub_burst(const bub_remote_t *r, uint16_t counter, bub_cmd_t cmd, uint8_t *levels, uint32_t *us, int max) {
    uint8_t frame[BUB_FRAME_BYTES], fill[BUB_FRAME_BYTES];
    memset(fill, 0xFF, sizeof fill);
    train_t t = { .levels = levels, .us = us, .n = 0, .max = max };
    add(&t, 0, BUB_LEAD_CHIPS);
    bub_frame(r, counter, cmd, frame);
    for (int b = 0; b < BUB_FRAME_BLOCKS; b++) {
        /* Compteur 0 : la graine en clair trois fois, puis un premier code calcule avec elle. */
        if (b == BUB_FRAME_BLOCKS - 1 && counter % BUB_COUNTER_PERIOD == 0) bub_frame(r, 1, cmd, frame);
        add_block(&t, frame);
    }
    for (int b = 0; b < BUB_FILL_BLOCKS; b++) add_block(&t, fill);
    return t.n;
}
