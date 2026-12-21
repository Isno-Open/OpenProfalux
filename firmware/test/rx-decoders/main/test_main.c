/* Banc des decodeurs de l'ecoute (rx_decoders.c), sur PC. Voir README.md.
 *
 * Aller-retour avec les VRAIS encodeurs du depot : somfy_rts_pack + somfy_rts_tx_pulses (Somfy
 * RTS), came_tx_build_frame (CAME TOP-432). Leurs impulsions deviennent des symboles RMT (un haut
 * puis un bas), avec une derive de duree et des parasites de demodulation, puis passent par le
 * decodeur d'ecoute. Exige : chaque trame redonnee a l'identique, une rafale redonnee trame par
 * trame (jamais deux fois la meme emission), une trame coupee gardee pour la suite, une somme de
 * controle fausse refusee, et aucun protocole lu comme un autre (433 contre 868 compris). */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "came_tx.h"
#include "keeloq_decode.h"
#include "rx_confirm.h"
#include "rx_decoders.h"
#include "somfy_rts.h"

#ifndef SIM_PREAMBLE_ELEMENTS
#error "SIM_PREAMBLE_ELEMENTS absent : lancer par run.sh"
#endif
#ifndef SIM_HEADER_US
#error "SIM_HEADER_US absent : lancer par run.sh"
#endif

#define MAXSYM 4096
static int g_fail = 0;
static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
}

static uint32_t g_rng = 4242;
static uint32_t rnd(void) { g_rng = g_rng * 1103515245u + 12345u; return (g_rng >> 8) & 0xFFFFFF; }
static uint32_t jitter(uint32_t us, int pct) {   /* +- pct % */
    int span = (int)(us * (uint32_t)pct / 100);
    return span ? (uint32_t)((int)us - span + (int)(rnd() % (uint32_t)(2 * span + 1))) : us;
}

/* Forme d'onde : impulsions (niveau, duree) a la suite, puis en symboles RMT. */
typedef struct { uint8_t l; uint32_t us; } pulse_t;
static pulse_t g_p[MAXSYM * 2];
static int g_np;
static void put(uint8_t l, uint32_t us) {
    if (g_np > 0 && g_p[g_np - 1].l == l) { g_p[g_np - 1].us += us; return; }
    g_p[g_np++] = (pulse_t){ l, us };
}
static int g_jit = 0;   /* derive appliquee aux durees, en % */
static int g_glitch = 0;   /* parasites : un bref haut de 40 us dans un bas sur g_glitch */

static kq_sym_t g_sym[MAXSYM];
static size_t to_symbols(void) {
    size_t n = 0;
    int i = 0;
    while (i < g_np && g_p[i].l == 0) i++;   /* le RMT commence au premier front montant */
    for (; i < g_np && n < MAXSYM; i += 2) {
        uint32_t hi = jitter(g_p[i].us, g_jit);
        /* Fin de reception : le RMT remplace le dernier bas par un marqueur de duree 0. */
        uint32_t lo = (i + 1 < g_np) ? jitter(g_p[i + 1].us, g_jit) : 0;
        if (g_glitch && lo > 400 && i + 1 < g_np && rnd() % g_glitch == 0) {   /* coupe le bas par un parasite */
            uint32_t a = lo / 2;
            g_sym[n++] = (kq_sym_t){ .duration0 = hi, .level0 = 1, .duration1 = a, .level1 = 0 };
            hi = 40; lo = lo - a - 40;
        }
        if (hi > 32767) hi = 32767;
        if (lo > 32767) lo = 32767;
        g_sym[n++] = (kq_sym_t){ .duration0 = (uint16_t)hi, .level0 = 1, .duration1 = (uint16_t)lo, .level1 = 0 };
    }
    return n;
}

/* ── Somfy ── */
static void somfy_frame(const uint8_t bytes[SOMFY_RTS_FRAME_BYTES], bool first) {
    somfy_rts_pulse_t p[SOMFY_RTS_MAX_PULSES];
    int np = somfy_rts_tx_pulses(bytes, first, p, SOMFY_RTS_MAX_PULSES);
    if (first) { put(1, SOMFY_RTS_WAKEUP_HIGH_US); put(0, SOMFY_RTS_WAKEUP_LOW_US); }
    for (int i = 0; i < np; i++) put(p[i].level, p[i].us);
    put(0, SOMFY_RTS_INTER_FRAME_US);
}
static void somfy_bits(const uint8_t bytes[SOMFY_RTS_FRAME_BYTES], char *out) {
    for (int b = 0; b < SOMFY_RTS_FRAME_BITS; b++) out[b] = ((bytes[b >> 3] >> (7 - (b & 7))) & 1) ? '1' : '0';
    out[SOMFY_RTS_FRAME_BITS] = 0;
}
static void somfy_random(uint8_t bytes[SOMFY_RTS_FRAME_BYTES], somfy_rts_frame_t *f) {
    static const somfy_rts_cmd_t cmds[] = { SOMFY_RTS_CMD_UP, SOMFY_RTS_CMD_DOWN, SOMFY_RTS_CMD_MY, SOMFY_RTS_CMD_PROG };
    f->rolling_code = (uint16_t)rnd(); f->key = (uint8_t)(SOMFY_RTS_KEY_PREFIX | (f->rolling_code & 0x0F));
    f->cmd = cmds[rnd() % 4]; f->address = rnd() & 0xFFFFFF;
    somfy_rts_pack(f, bytes);
}

/* ── CAME ── */
static void came_frame(uint16_t code) {
    uint8_t lv[2 * (1 + CAME_TX_CODE_BITS)]; uint32_t us[2 * (1 + CAME_TX_CODE_BITS)];
    int n = came_tx_build_frame(code, lv, us, (int)(sizeof lv / sizeof lv[0]));
    for (int i = 0; i < n; i++) put(lv[i], us[i]);
}
static void came_bits(uint16_t code, char *out) {
    for (int i = 0; i < CAME_TX_CODE_BITS; i++) out[i] = ((code >> (CAME_TX_CODE_BITS - 1 - i)) & 1) ? '1' : '0';
    out[CAME_TX_CODE_BITS] = 0;
}

/* ── KeeLoq (pour la confusion) : forme de trame lue dans hardware_config.h par run.sh ── */
static void keeloq_frame(const char *bits) {
    const uint32_t te = 400;
    for (int i = 0; i < SIM_PREAMBLE_ELEMENTS; i++) put((i & 1) ? 0 : 1, te);
    put(0, SIM_HEADER_US);
    for (int i = 0; i < RXC_FULL_BITS; i++) { if (bits[i] == '1') { put(1, te); put(0, 2 * te); } else { put(1, 2 * te); put(0, te); } }
    put(0, 18000);
}

/* Rejoue un flux comme rx_stream : decode depuis `from`, consomme jusqu'a keep_from. Compte les
 * trames rendues et les compare a `expect` (meme trame repetee). */
static int stream_frames(int dec, const kq_sym_t *s, size_t n, const char *expect, int *bad) {
    const rx_decoder_desc_t *d = rx_decoder(dec);
    size_t from = 0; int frames = 0; *bad = 0;
    char out[80];
    for (int guard = 0; guard < 64 && from < n; guard++) {
        size_t keep = n - from;
        int r = d->decode(s + from, n - from, out, 79, NULL, true, &keep);
        if (r < d->cmp_bits) break;
        frames++;
        if (expect && strcmp(out, expect)) (*bad)++;
        from += keep;
    }
    return frames;
}

int main(void) {
    printf("Banc rx_decoders : aller-retour avec les encodeurs du depot\n");
    char name[200], out[80], want[80];

    /* S1 : trames Somfy isolees, derive de 0 a 12 %, avec et sans parasites. */
    int ok = 0, tot = 0;
    for (int jit = 0; jit <= 12; jit += 4) for (int gl = 0; gl <= 6; gl += 6) for (int k = 0; k < 50; k++) {
        uint8_t b[SOMFY_RTS_FRAME_BYTES]; somfy_rts_frame_t f; somfy_random(b, &f);
        g_np = 0; g_jit = jit; g_glitch = gl; somfy_frame(b, k & 1);
        size_t n = to_symbols();
        size_t keep = 0;
        int r = rx_decode_somfy_rts(g_sym, n, out, 79, NULL, true, &keep);
        somfy_bits(b, want);
        somfy_rts_frame_t back;
        uint8_t rb[SOMFY_RTS_FRAME_BYTES];
        for (int i = 0; i < SOMFY_RTS_FRAME_BYTES; i++) { rb[i] = 0; for (int j = 0; j < 8; j++) rb[i] |= (uint8_t)((out[i * 8 + j] == '1') << (7 - j)); }
        tot++;
        if (r == SOMFY_RTS_FRAME_BITS && !strcmp(out, want) && somfy_rts_unpack(rb, &back)
            && back.address == f.address && back.cmd == f.cmd && back.rolling_code == f.rolling_code) ok++;
    }
    snprintf(name, sizeof name, "Somfy : %d/%d trames redonnees a l'identique (derive 0..12 %%, parasites)", ok, tot);
    check(ok == tot, name);

    /* S2 : rafale de 4 trames Somfy (1re puis repetitions) : 4 trames, chacune une seule fois. */
    { uint8_t b[SOMFY_RTS_FRAME_BYTES]; somfy_rts_frame_t f; somfy_random(b, &f);
      g_np = 0; g_jit = 6; g_glitch = 0;
      for (int k = 0; k < 4; k++) somfy_frame(b, k == 0);
      size_t n = to_symbols(); int bad = 0; somfy_bits(b, want);
      int fr = stream_frames(RX_DEC_SOMFY_RTS, g_sym, n, want, &bad);
      snprintf(name, sizeof name, "Somfy : rafale de 4 trames redonnee en %d trames (%d fausses)", fr, bad);
      check(fr == 4 && bad == 0, name); }

    /* S3 : trame coupee, flux non termine : rien de rendu, gardee depuis son sync ; terminee : rien. */
    { uint8_t b[SOMFY_RTS_FRAME_BYTES]; somfy_rts_frame_t f; somfy_random(b, &f);
      g_np = 0; g_jit = 0; somfy_frame(b, false);
      size_t n = to_symbols(), cut = n * 2 / 3, keep = 0;
      int r = rx_decode_somfy_rts(g_sym, cut, out, 79, NULL, false, &keep);
      check(r < SOMFY_RTS_FRAME_BITS && keep < cut, "Somfy : trame coupee en cours gardee pour la suite, rien de rendu");
      r = rx_decode_somfy_rts(g_sym, cut, out, 79, NULL, true, &keep);
      check(r < SOMFY_RTS_FRAME_BITS, "Somfy : trame coupee en fin de reception : rien de rendu");
      r = rx_decode_somfy_rts(g_sym, n, out, 79, NULL, false, &keep);
      check(r == SOMFY_RTS_FRAME_BITS, "Somfy : la meme trame complete est rendue"); }

    /* S4 : somme de controle fausse : un bit de la trame LOGIQUE retourne sans recalculer la somme,
     * puis obscurci comme a l'emission. (Un bit retourne SUR LE FIL passe souvent la somme : le
     * desobscurcissement le reporte sur deux octets, au meme rang de quartet. C'est le protocole ;
     * la double confirmation #39 couvre ce cas.) */
    { int refused = 0;
      for (int k = 0; k < 50; k++) {
          uint8_t b[SOMFY_RTS_FRAME_BYTES]; somfy_rts_frame_t f; somfy_random(b, &f);
          uint8_t d[SOMFY_RTS_FRAME_BYTES];
          d[0] = b[0]; for (int i = 1; i < SOMFY_RTS_FRAME_BYTES; i++) d[i] = b[i] ^ b[i - 1];   /* desobscurci */
          d[2 + rnd() % 5] ^= (uint8_t)(1u << (rnd() % 8));                                        /* code ou adresse */
          b[0] = d[0]; for (int i = 1; i < SOMFY_RTS_FRAME_BYTES; i++) b[i] = d[i] ^ b[i - 1];     /* reobscurci */
          g_np = 0; g_jit = 0; somfy_frame(b, false);
          size_t n = to_symbols(), keep;
          if (rx_decode_somfy_rts(g_sym, n, out, 79, NULL, true, &keep) < SOMFY_RTS_FRAME_BITS) refused++;
      }
      snprintf(name, sizeof name, "Somfy : %d/50 trames a somme fausse refusees", refused);
      check(refused == 50, name); }

    /* C1 : codes CAME, derive 0..12 %, parasites ; precedes d'un silence (une trame d'avant). */
    ok = 0; tot = 0;
    for (int jit = 0; jit <= 12; jit += 4) for (int gl = 0; gl <= 6; gl += 6) for (int k = 0; k < 50; k++) {
        uint16_t code = (uint16_t)(rnd() & 0xFFF);
        g_np = 0; g_jit = jit; g_glitch = gl; came_frame(code); came_frame(code);
        size_t n = to_symbols(); int bad = 0; came_bits(code, want);
        int fr = stream_frames(RX_DEC_CAME_TOP432, g_sym, n, want, &bad);
        tot++;
        if (fr >= 1 && bad == 0) ok++;
    }
    snprintf(name, sizeof name, "CAME : %d/%d codes redonnes a l'identique (derive 0..12 %%, parasites)", ok, tot);
    check(ok == tot, name);

    /* C2 : rafale de 8 trames : la 1re n'a pas de silence avant elle (debut de reception), 7 rendues. */
    { uint16_t code = 0x39E; g_np = 0; g_jit = 6; g_glitch = 0;
      for (int k = 0; k < CAME_TX_REPEATS; k++) came_frame(code);
      size_t n = to_symbols(); int bad = 0; came_bits(code, want);
      int fr = stream_frames(RX_DEC_CAME_TOP432, g_sym, n, want, &bad);
      snprintf(name, sizeof name, "CAME : rafale de %d trames redonnee en %d trames (%d fausses)", CAME_TX_REPEATS, fr, bad);
      check(fr == CAME_TX_REPEATS - 1 && bad == 0, name); }

    /* C3 : trame coupee, flux non termine : gardee, rien de rendu. */
    { g_np = 0; g_jit = 0; came_frame(0x5A5); came_frame(0x5A5);
      size_t n = to_symbols(), cut = n - 5, keep = 0;
      int r = rx_decode_came_top432(g_sym, cut, out, 79, NULL, false, &keep);
      check(r < CAME_TX_CODE_BITS && keep < cut, "CAME : trame coupee en cours gardee pour la suite, rien de rendu"); }

    /* E : la trame clot la reception (plus de silence apres elle : le RMT met un marqueur de duree 0
     * a la place du dernier bas). En fin de reception, elle se lit en entier, qu'elle finisse par un
     * demi-symbole bas (Somfy) ou par le creux de sa derniere cellule (CAME). */
    { int ok_s = 0, ok_c = 0;
      for (int k = 0; k < 100; k++) {
          uint8_t b[SOMFY_RTS_FRAME_BYTES]; somfy_rts_frame_t f; somfy_random(b, &f);
          g_np = 0; g_jit = 4; g_glitch = 0; somfy_frame(b, k & 1);
          if (g_p[g_np - 1].l == 0) g_np--;   /* le silence (et le dernier bas qu'il absorbe) disparait */
          size_t n = to_symbols(), keep; somfy_bits(b, want);
          if (rx_decode_somfy_rts(g_sym, n, out, 79, NULL, true, &keep) == SOMFY_RTS_FRAME_BITS && !strcmp(out, want)) ok_s++;
          uint16_t code = (uint16_t)(rnd() & 0xFFF);
          g_np = 0; came_frame(code); came_frame(code);
          if (g_p[g_np - 1].l == 0) g_np--;
          n = to_symbols(); int bad = 0; came_bits(code, want);
          if (stream_frames(RX_DEC_CAME_TOP432, g_sym, n, want, &bad) == 1 && bad == 0) ok_c++;
      }
      snprintf(name, sizeof name, "trame qui clot la reception (marqueur de fin) : Somfy %d/100, CAME %d/100", ok_s, ok_c);
      check(ok_s == 100 && ok_c == 100, name); }

    /* X : aucun protocole lu comme un autre. */
    { int conf = 0;
      for (int k = 0; k < 100; k++) {
          uint8_t b[SOMFY_RTS_FRAME_BYTES]; somfy_rts_frame_t f; somfy_random(b, &f);
          g_np = 0; g_jit = 6; somfy_frame(b, true); somfy_frame(b, false);
          size_t n = to_symbols(), keep;
          if (rx_decode_came_top432(g_sym, n, out, 79, NULL, true, &keep) >= CAME_TX_CODE_BITS) conf++;
          if (rx_decode_keeloq(g_sym, n, out, 79, NULL, true, &keep) >= RXC_CMP_BITS) conf++;
          g_np = 0; came_frame((uint16_t)(rnd() & 0xFFF)); came_frame((uint16_t)(rnd() & 0xFFF));
          n = to_symbols();
          if (rx_decode_somfy_rts(g_sym, n, out, 79, NULL, true, &keep) >= SOMFY_RTS_FRAME_BITS) conf++;
          if (rx_decode_keeloq(g_sym, n, out, 79, NULL, true, &keep) >= RXC_CMP_BITS) conf++;
          char kb[RXC_FULL_BITS + 1]; for (int i = 0; i < RXC_FULL_BITS; i++) kb[i] = (rnd() & 1) ? '1' : '0'; kb[RXC_FULL_BITS] = 0;
          g_np = 0; keeloq_frame(kb); keeloq_frame(kb);
          n = to_symbols();
          if (rx_decode_somfy_rts(g_sym, n, out, 79, NULL, true, &keep) >= SOMFY_RTS_FRAME_BITS) conf++;
          if (rx_decode_came_top432(g_sym, n, out, 79, NULL, true, &keep) >= CAME_TX_CODE_BITS) conf++;
          if (rx_decode_keeloq(g_sym, n, out, 79, NULL, true, &keep) < RXC_CMP_BITS) conf++;   /* temoin : KeeLoq se lit */
      }
      snprintf(name, sizeof name, "aucune confusion : Somfy, CAME et KeeLoq (868) ne se lisent que par leur decodeur (%d ecart(s) sur 700)", conf);
      check(conf == 0, name); }

    /* F : champs pour le journal RF, relus depuis la trame rendue. */
    { uint8_t b[SOMFY_RTS_FRAME_BYTES]; somfy_rts_frame_t f; somfy_random(b, &f);
      g_np = 0; g_jit = 0; g_glitch = 0; somfy_frame(b, false);
      size_t n = to_symbols(), keep; uint32_t id = 0, roll = 0; uint8_t btn = 0; bool has = false;
      bool ok1 = rx_decode_somfy_rts(g_sym, n, out, 79, NULL, true, &keep) == SOMFY_RTS_FRAME_BITS
                 && rx_decoder_fields(RX_DEC_SOMFY_RTS, out, &id, &btn, &roll, &has)
                 && id == f.address && btn == (uint8_t)f.cmd && roll == f.rolling_code && has;
      g_np = 0; came_frame(0x39E); came_frame(0x39E); n = to_symbols();
      int bad = 0; came_bits(0x39E, want);
      bool ok2 = stream_frames(RX_DEC_CAME_TOP432, g_sym, n, want, &bad) >= 1 && bad == 0
                 && rx_decoder_fields(RX_DEC_CAME_TOP432, want, &id, &btn, &roll, &has) && id == 0x39E && !has;
      check(ok1 && ok2, "champs du journal : adresse, commande et code tournant Somfy ; code fixe CAME, sans code tournant"); }

    /* T : la table des decodeurs, nommee comme le catalogue. */
    check(rx_decoder(RX_DEC_COUNT) == NULL && !strcmp(rx_decoder(RX_DEC_SOMFY_RTS)->name, RX_DEC_NAME_SOMFY_RTS)
          && !strcmp(rx_decoder(RX_DEC_CAME_TOP432)->name, RX_DEC_NAME_CAME_TOP432) && !strcmp(rx_decoder(RX_DEC_KEELOQ)->name, RX_DEC_NAME_KEELOQ),
          "table des decodeurs nommee comme le catalogue");

    printf(g_fail ? "ECHEC : %d controle(s)\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
