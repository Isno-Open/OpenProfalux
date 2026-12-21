/* Copie d'ecran en PNG, en flux : voir display_png.h. */
#include "display_png.h"

#include <string.h>

/* Bornes du format : un bloc deflate « stored » porte au plus STORED_MAX octets, et une rangee
 * agrandie (son octet de filtre compris) doit tenir dans un bloc. */
#define STORED_MAX      65535u
#define STORED_HDR      5u        /* BFINAL/BTYPE, puis LEN et NLEN sur deux octets chacun */
#define ZLIB_HDR        2u        /* CMF, FLG */
#define ZLIB_ADLER      4u
#define PNG_SIG_LEN     8u
#define CHUNK_OVERHEAD  12u       /* longueur, type, CRC */
#define IHDR_LEN        13u
#define PNG_RGB         2u        /* type de couleur : RGB sans alpha */
#define PNG_DEPTH       8u
#define FILTER_NONE     0u
#define ADLER_MOD       65521u
/* En-tete zlib : deflate, fenetre de 32 Ko (CMF 0x78), sans dictionnaire, controle FCHECK. */
#define ZLIB_CMF        0x78u
#define ZLIB_FLG        0x01u

static const uint8_t PNG_SIG[PNG_SIG_LEN] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };

/* CRC-32 du PNG (polynome 0xEDB88320), par quartet : une table de 16 mots, en flash. */
static const uint32_t CRC_NIBBLE[16] = {
    0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
    0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
};

typedef struct {
    uint8_t *work; size_t cap, used;
    display_png_write_t write; void *ctx;
    uint32_t crc;          /* CRC du bloc PNG en cours (type + donnees), avant inversion finale */
    uint32_t a, b;         /* Adler-32 des donnees zlib */
    int err;
} png_out_t;

static uint32_t crc_update(uint32_t c, const uint8_t *p, size_t n) {
    while (n--) {
        c ^= *p++;
        c = (c >> 4) ^ CRC_NIBBLE[c & 15];
        c = (c >> 4) ^ CRC_NIBBLE[c & 15];
    }
    return c;
}

static void flush(png_out_t *o) {
    if (o->err || !o->used) return;
    o->err = o->write(o->work, o->used, o->ctx);
    o->used = 0;
}

/* Octets du fichier ; crc : compris dans le CRC du bloc en cours ; adler : donnees zlib. */
static void put(png_out_t *o, const uint8_t *p, size_t n, int crc, int adler) {
    if (crc) o->crc = crc_update(o->crc, p, n);
    if (adler)
        for (size_t i = 0; i < n; i++) { o->a = (o->a + p[i]) % ADLER_MOD; o->b = (o->b + o->a) % ADLER_MOD; }
    while (n && !o->err) {
        size_t k = o->cap - o->used < n ? o->cap - o->used : n;
        memcpy(o->work + o->used, p, k);
        o->used += k; p += k; n -= k;
        if (o->used == o->cap) flush(o);
    }
}

static void be32(uint8_t *b, uint32_t v) { b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16); b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v; }

static void chunk_begin(png_out_t *o, const char type[DISPLAY_PNG_CHUNK_TYPE_LEN], uint32_t len) {
    uint8_t b[4]; be32(b, len);
    put(o, b, 4, 0, 0);
    o->crc = 0xFFFFFFFFu;
    put(o, (const uint8_t *)type, DISPLAY_PNG_CHUNK_TYPE_LEN, 1, 0);
}

static void chunk_end(png_out_t *o) {
    uint8_t b[4]; be32(b, o->crc ^ 0xFFFFFFFFu);
    put(o, b, 4, 0, 0);
}

/* Une rangee agrandie : octet de filtre, puis 3 octets par point, chaque point source repete. */
static size_t row_len(int w, int scale) { return 1u + (size_t)w * (size_t)scale * 3u; }

static size_t idat_len(int w, int h, int scale) {
    return ZLIB_HDR + (size_t)h * (size_t)scale * (STORED_HDR + row_len(w, scale)) + ZLIB_ADLER;
}

static int dims_ok(int w, int h, int scale) {
    return w > 0 && h > 0 && scale > 0 && row_len(w, scale) <= STORED_MAX
        && (uint64_t)w * (uint64_t)scale <= 0x7FFFFFFFu && (uint64_t)h * (uint64_t)scale <= 0x7FFFFFFFu;
}

size_t display_png_size(int w, int h, int scale) {
    if (!dims_ok(w, h, scale)) return 0;
    return PNG_SIG_LEN + (CHUNK_OVERHEAD + IHDR_LEN) + (CHUNK_OVERHEAD + idat_len(w, h, scale)) + CHUNK_OVERHEAD;
}

int display_png_encode(const uint8_t *src, int w, int h, int scale, uint8_t *work, size_t work_len,
                       display_png_write_t write, void *ctx) {
    if (!src || !work || work_len < DISPLAY_PNG_WORK_MIN || !write || !dims_ok(w, h, scale)) return -1;
    png_out_t o = { .work = work, .cap = work_len, .write = write, .ctx = ctx, .a = 1, .b = 0 };
    const uint32_t W = (uint32_t)w * (uint32_t)scale, H = (uint32_t)h * (uint32_t)scale;

    put(&o, PNG_SIG, PNG_SIG_LEN, 0, 0);
    uint8_t ihdr[IHDR_LEN];
    be32(ihdr, W); be32(ihdr + 4, H);
    ihdr[8] = PNG_DEPTH; ihdr[9] = PNG_RGB; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;   /* deflate, filtre 0, sans entrelacement */
    chunk_begin(&o, DISPLAY_PNG_CHUNK_IHDR, IHDR_LEN);
    put(&o, ihdr, IHDR_LEN, 1, 0);
    chunk_end(&o);

    chunk_begin(&o, DISPLAY_PNG_CHUNK_IDAT, (uint32_t)idat_len(w, h, scale));
    const uint8_t zh[ZLIB_HDR] = { ZLIB_CMF, ZLIB_FLG };
    put(&o, zh, ZLIB_HDR, 1, 0);
    const uint16_t len = (uint16_t)row_len(w, scale);
    for (uint32_t y = 0; y < H && !o.err; y++) {
        const uint8_t bh[STORED_HDR] = { (uint8_t)(y + 1 == H), (uint8_t)len, (uint8_t)(len >> 8),
                                         (uint8_t)~len, (uint8_t)(~len >> 8) };
        put(&o, bh, STORED_HDR, 1, 0);
        const uint8_t f = FILTER_NONE;
        put(&o, &f, 1, 1, 1);
        const uint8_t *row = src + (size_t)(y / (uint32_t)scale) * (size_t)w * 2u;
        for (int x = 0; x < w && !o.err; x++) {
            uint16_t v = (uint16_t)(row[2 * x] << 8 | row[2 * x + 1]);   /* poids fort en tete, comme sur le fil */
            uint8_t r5 = (uint8_t)(v >> 11), g6 = (uint8_t)((v >> 5) & 0x3F), b5 = (uint8_t)(v & 0x1F);
            /* 5 et 6 bits etendus a 8 en recopiant les bits hauts : 0 reste 0, le maximum donne 255 */
            const uint8_t px[3] = { (uint8_t)(r5 << 3 | r5 >> 2), (uint8_t)(g6 << 2 | g6 >> 4), (uint8_t)(b5 << 3 | b5 >> 2) };
            for (int s = 0; s < scale; s++) put(&o, px, 3, 1, 1);
        }
    }
    uint8_t ad[ZLIB_ADLER]; be32(ad, o.b << 16 | o.a);
    put(&o, ad, ZLIB_ADLER, 1, 0);
    chunk_end(&o);

    chunk_begin(&o, DISPLAY_PNG_CHUNK_IEND, 0);
    chunk_end(&o);
    flush(&o);
    return o.err;
}
