/* Banc de l'ecoute continue (rx_stream.c), sur PC, avec le VRAI decodeur (keeloq_decode.c) et la
 * VRAIE confirmation (rx_confirm.c). Voir README.md.
 *
 * Il simule ce que voit la capture de la Super : des appuis de telecommande (N trames KeeLoq de 66
 * bits, Te 400 us, une trame toutes les ~110 ms, 18 ms de garde), du bruit de demodulation (des
 * impulsions breves a un debit donne), le RMT (symbole = un haut puis un bas, fin de reception
 * apres 32 ms de silence) et l'anneau DMA (1024 symboles, un evenement par descripteur plein).
 *
 * Deux ecoutes sont rejouees sur les memes signaux :
 *  - « fenetres » : celle de la 0.2.22 corrigee (descripteurs de 128) : chaque fenetre de 250 ms
 *    re-arme, decode depuis son debut, rend au plus une trame, et jette le reste ;
 *  - « continue » : rx_stream, tel que cc1101.c l'appelle.
 * Une trame rendue passe par rx_confirm, comme dans radio.c. Un appui est CAPTE s'il est confirme.
 *
 * Exige : l'ecoute continue capte tous les appuis de 2 trames ou plus, avec ou sans bruit ; aucun
 * appui d'UNE trame n'est jamais confirme (#39, les deux ecoutes) ; et le temoin : l'ecoute par
 * fenetres en perd, sinon le banc ne voit pas le defaut qu'il garde. Rend 1 au premier echec. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "keeloq_decode.h"
#include "rx_confirm.h"
#include "rx_stream.h"
#include "rx_dma.h"       /* le decoupage que le firmware compile (rx_frames.h engendre par run.sh) */
#include "rx_decoders.h"
#include "somfy_rts.h"
#include "came_tx.h"

/* Radio secondaire (433) : canal sans DMA, ping-pong d'un demi-bloc, anneau de CAP / 2 (cc1101.c). La
 * memoire d'un canal RMT du S3 est lue dans soc_caps.h de l'IDF par run.sh. */
#ifndef SIM_RMT_MEM_WORDS
#error "SIM_RMT_MEM_WORDS absent : lancer par run.sh"
#endif
#define SEC_CHUNK (RX_SEC_MEM_BLOCKS * SIM_RMT_MEM_WORDS / 2)   /* comme RX_SEC_CHUNK de cc1101.c */
#define SEC_RING  RX_SEC_RING_SYMBOLS

/* Forme de la trame KeeLoq, lue dans hardware_config.h par run.sh (comme check_gen.py) : ce fichier
 * inclut sdkconfig.h et ne se compile pas sur PC. */
#ifndef SIM_PREAMBLE_ELEMENTS
#error "SIM_PREAMBLE_ELEMENTS absent : lancer par run.sh"
#endif
#ifndef SIM_HEADER_US
#error "SIM_HEADER_US absent : lancer par run.sh"
#endif

#define CAP        KEELOQ_CAP_SYMBOLS
#define NODE       RX_DMA_NODE_SYMBOLS
#define TE         400        /* Te de la telecommande simulee (nominal HCS300) */
#define GUARD_US   18000      /* silence entre deux trames d'une rafale */
#define IDLE_US    32000      /* signal_range_max_ns de l'ecoute : fin de reception */
#define WINDOW_US  250000     /* RX_WINDOW_MS de radio.c */
#define ARM_US     5000       /* reglage de la puce et SCAL a chaque fenetre (ecoute par fenetres) */
#define IDLE_TASK_US 5000     /* vTaskDelay(5) de rx_task apres une fenetre sans trame */
#define MAX_PULSES 40000

static int g_fail = 0;
static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
}

/* Generateur pseudo-aleatoire fixe : le banc rend toujours les memes nombres. */
static uint32_t g_rng = 12345;
static uint32_t rnd(void) { g_rng = g_rng * 1103515245u + 12345u; return (g_rng >> 8) & 0xFFFFFF; }
static uint32_t rnd_in(uint32_t lo, uint32_t hi) { return lo + rnd() % (hi - lo + 1); }

/* Impulsions hautes (debut, duree), triees : la forme d'onde de GDO0. */
typedef struct { int64_t t; uint32_t d; } pulse_t;
static pulse_t g_p[MAX_PULSES];
static int g_np;

static void add_pulse(int64_t t, uint32_t d) { if (g_np < MAX_PULSES) g_p[g_np++] = (pulse_t){ t, d }; }

/* Une trame KeeLoq : preambule (SIM_PREAMBLE_ELEMENTS alternances de Te, la derniere haute), entete
 * basse de SIM_HEADER_US, puis RXC_FULL_BITS bits : '1' = Te haut + 2 Te bas, '0' = 2 Te haut + Te
 * bas. Rend la fin de la trame. */
static int64_t add_frame(int64_t t, const char *bits) {
    for (int i = 0; i < SIM_PREAMBLE_ELEMENTS; i++, t += TE) if (!(i & 1)) add_pulse(t, TE);
    t += SIM_HEADER_US;
    for (int i = 0; i < RXC_FULL_BITS; i++) {
        if (bits[i] == '1') { add_pulse(t, TE); t += 3 * TE; }
        else                { add_pulse(t, 2 * TE); t += 3 * TE; }
    }
    return t;
}

static int cmp_pulse(const void *a, const void *b) {
    int64_t x = ((const pulse_t *)a)->t, y = ((const pulse_t *)b)->t;
    return (x > y) - (x < y);
}

/* Un appui : rafale de n trames a partir de t0, bruit de noise_hz impulsions par seconde sur toute
 * la duree [0, end). Le bruit ne tombe pas dans une trame (le signal y domine la demodulation). */
static void build_press(int64_t t0, int n, const char *bits, uint32_t noise_hz, int64_t end) {
    g_np = 0;
    int64_t burst_end = t0;
    int64_t fs[64], fe[64];   /* jusqu'a 64 trames par appui */
    for (int k = 0; k < n; k++) { fs[k] = burst_end; fe[k] = add_frame(burst_end, bits); burst_end = fe[k] + GUARD_US; }
    if (noise_hz) {
        for (int64_t t = rnd_in(0, 2000000 / noise_hz); t < end; t += rnd_in(1, 2000000 / noise_hz)) {
            bool inside = false;
            for (int k = 0; k < n; k++) if (t >= fs[k] - 200 && t < fe[k] + 200) inside = true;
            if (!inside) add_pulse(t, rnd_in(20, 150));
        }
    }
    qsort(g_p, (size_t)g_np, sizeof g_p[0], cmp_pulse);
}

/* Le RMT : de la forme d'onde aux symboles. sym[i] = (haut, bas), fin du symbole a t_end[i]. Un bas
 * plus long que IDLE_US clot la reception (eof[i]). */
static kq_sym_t g_sym[MAX_PULSES];
static int64_t  g_tend[MAX_PULSES];
static bool     g_eof[MAX_PULSES];
static int      g_ns;

static void to_symbols(void) {
    g_ns = 0;
    for (int i = 0; i < g_np; i++) {
        int64_t low = (i + 1 < g_np) ? g_p[i + 1].t - (g_p[i].t + g_p[i].d) : IDLE_US + 1;
        if (low < 1) low = 1;
        bool eof = low > IDLE_US;
        if (eof) low = IDLE_US;
        /* Fin de reception : le RMT remplace le dernier bas par un marqueur de duree 0. */
        const uint16_t d1 = eof ? 0 : (uint16_t)(low > 32767 ? 32767 : low);
        g_sym[g_ns] = (kq_sym_t){ .duration0 = g_p[i].d, .level0 = 1, .duration1 = d1, .level1 = 0 };
        g_tend[g_ns] = g_p[i].t + g_p[i].d + low;
        g_eof[g_ns] = eof;
        g_ns++;
    }
}

/* ── Ecoute continue : rx_stream sur l'anneau, un evenement par descripteur plein ou fin. ──
 * g_drop_wrap : perd l'evenement du DERNIER descripteur de l'anneau (file pleine au moment du
 * rebouclage). DROP_SIGNALED, comme cc1101.c : au tour suivant, la perte est vue, le RMT est re-arme
 * et le DMA repart du premier descripteur ; ce qui a ete ecrit entre-temps est perdu.
 * DROP_SILENT : la perte n'est pas signalee (defense de rx_stream) ; l'evenement suivant commence
 * au debut de l'anneau, AVANT la position courante.
 * g_short : trames rendues avec moins de RXC_FULL_BITS bits (l'enrolement « full » en exige 66). */
enum { DROP_NONE, DROP_SIGNALED, DROP_SILENT };
static int g_drop_wrap = DROP_NONE;
static int g_short = 0;
static int listen_continuous(const char *bits, size_t node, int *frames_out) {
    static kq_sym_t ring[CAP], work[CAP];
    rx_stream_t s; memset(&s, 0, sizeof s); rx_stream_reset(&s, CAP, node, RX_EVENT_QUEUE_DEPTH);
    rx_confirm_t c; rx_confirm_reset(&c);
    int confirmed = 0, frames = 0;
    size_t w = 0;          /* position d'ecriture dans l'anneau */
    size_t ev_off = 0;     /* debut du descripteur courant */
    size_t in_node = 0;
    bool dropped = false;
    char out[80];
    for (int i = 0; i < g_ns; i++) {
        ring[w] = g_sym[i]; w = (w + 1) % CAP; in_node++;
        bool last = g_eof[i];
        if (in_node == node || last) {
            if (g_drop_wrap && !last && w == 0 && !dropped) {   /* evenement du dernier descripteur perdu */
                dropped = true; ev_off = w; in_node = 0; continue;
            }
            if (dropped && g_drop_wrap == DROP_SILENT) dropped = false;   /* personne ne le sait */
            if (dropped) {   /* perte vue : re-armement, le DMA repart de 0, ce descripteur est perdu */
                rx_stream_overrun(&s); rx_stream_reset(&s, CAP, node, RX_EVENT_QUEUE_DEPTH);
                dropped = false; w = 0; ev_off = 0; in_node = 0;
                continue;
            }
            int te = 0;
            int n = rx_stream_event(&s, ring, work, ev_off, in_node, last, out, 79, &te);
            if (n >= 64) {
                frames++;
                if (n < RXC_FULL_BITS) g_short++;
                out[n] = 0;
                if (rx_confirm_push(&c, out, n, g_tend[i]) && !strncmp(out, bits, RXC_CMP_BITS)) confirmed++;
            }
            if (last) { w = 0; ev_off = 0; }   /* re-armement : le DMA repart du premier descripteur */
            else ev_off = w;
            in_node = 0;
        }
    }
    *frames_out = frames;
    return confirmed;
}

/* ── Ecoute par fenetres (0.2.22 corrigee) : chaque fenetre re-arme et repart de zero. ── */
static int listen_windows(const char *bits, size_t node, int *frames_out) {
    static kq_sym_t buf[CAP];
    rx_confirm_t c; rx_confirm_reset(&c);
    int confirmed = 0, frames = 0;
    char out[80];
    int i = 0;
    int64_t t = 0;
    while (i < g_ns) {
        int64_t armed = t + ARM_US, w_end = t + WINDOW_US;
        while (i < g_ns && g_tend[i] - (int64_t)(g_sym[i].duration0 + g_sym[i].duration1) < armed) i++;
        size_t end = 0; int got = -1; int64_t when = w_end;
        while (i < g_ns && g_tend[i] <= w_end) {
            buf[end++] = g_sym[i];
            bool last = g_eof[i];
            int64_t now = g_tend[i];
            i++;
            if (end % node == 0 || last) {
                int n = keeloq_decode(buf, end, out, 79, NULL);
                if (n >= 64) { got = n; when = now; break; }
                if (last || end >= CAP - 160) end = 0;   /* re-armement : on repart de zero */
            }
        }
        if (got >= 64) {
            frames++;
            out[got] = 0;
            if (rx_confirm_push(&c, out, got, when) && !strncmp(out, bits, RXC_CMP_BITS)) confirmed++;
            t = when;
        } else {
            /* La fenetre se termine : SIDLE, et ce qu'elle tenait est jete. */
            while (i < g_ns && g_tend[i] <= w_end + IDLE_TASK_US) i++;
            t = w_end + IDLE_TASK_US;
        }
    }
    *frames_out = frames;
    return confirmed;
}

/* ── Consommateur en retard (banc du relecteur de la PR #197) : avant de traiter l'evenement e, le
 * DMA a deja ecrit jusqu'a l'evenement e + lag, et la moitie du suivant. lag ne depasse pas la
 * profondeur de la file : au-dela, un evenement est perdu et tout est re-arme (cc1101.c). ── */
static int listen_lag(const char *bits, size_t node, int lag, int *frames_out) {
    static kq_sym_t ring[CAP], work[CAP];
    static int ei[MAX_PULSES];
    static size_t eo[MAX_PULSES];
    rx_stream_t s; memset(&s, 0, sizeof s); rx_stream_reset(&s, CAP, node, RX_EVENT_QUEUE_DEPTH);
    rx_confirm_t c; rx_confirm_reset(&c);
    int confirmed = 0, frames = 0, ne = 0;
    char out[80];
    size_t w = 0, ev_off = 0, in_node = 0;
    for (int i = 0; i < g_ns; i++) {
        w = (w + 1) % CAP; in_node++;
        if (in_node == node) { eo[ne] = ev_off; ei[ne] = i; ne++; ev_off = w; in_node = 0; }
    }
    int written = 0; w = 0;
    for (int e = 0; e < ne; e++) {
        int upto = (e + lag < ne) ? ei[e + lag] + (int)node / 2 : g_ns - 1;
        if (upto >= g_ns) upto = g_ns - 1;
        while (written <= upto) { ring[w] = g_sym[written]; w = (w + 1) % CAP; written++; }
        int te = 0;
        int n = rx_stream_event(&s, ring, work, eo[e], node, false, out, 79, &te);
        if (n >= 64) {
            frames++; out[n] = 0;
            if (rx_confirm_push(&c, out, n, g_tend[ei[e]]) && !strncmp(out, bits, RXC_CMP_BITS)) confirmed++;
        }
    }
    *frames_out = frames;
    return confirmed;
}

/* ── Radios multiples : un flux par radio, avec ses decodeurs (le plan de rx_frames.h). ──
 * Rejoue un flux (anneau `cap`, evenements de `node` symboles, consommateur en retard de `lag`
 * evenements, sans fin de reception : le bruit la rend continue) avec la confirmation par protocole de
 * radio.c. Rend le nombre d'appuis confirmes portant `expect` (cmp bits), et les trames rendues. */
static int listen_decs_every(const rx_stream_decoders_t *decs, size_t cap, size_t node, int lag, int every,
                             const char *expect, int *frames_out) {
    static kq_sym_t ring[CAP], work[CAP];
    static int ei[MAX_PULSES];
    static size_t eo[MAX_PULSES];
    rx_stream_t s; memset(&s, 0, sizeof s); rx_stream_reset(&s, cap, node, RX_EVENT_QUEUE_DEPTH);
    rx_stream_set_continuous(&s, cap == SEC_RING);   /* radio secondaire : anneau continu, comme cc1101.c */
    rx_confirm_t c[RX_DEC_COUNT];
    for (int d = 0; d < RX_DEC_COUNT; d++) rx_confirm_reset(&c[d]);
    int confirmed = 0, frames = 0, ne = 0;
    char out[80];
    size_t w = 0, ev_off = 0, in_node = 0;
    for (int i = 0; i < g_ns; i++) {
        w = (w + 1) % cap; in_node++;
        if (in_node == node) { eo[ne] = ev_off; ei[ne] = i; ne++; ev_off = w; in_node = 0; }
    }
    int written = 0; w = 0;
    for (int e = 0; e < ne; e++) {
        int upto = (e + lag < ne) ? ei[e + lag] + (int)node / 2 : g_ns - 1;
        if (upto >= g_ns) upto = g_ns - 1;
        while (written <= upto) { ring[w] = g_sym[written]; w = (w + 1) % cap; written++; }
        int which = 0;
        /* Comme cc1101.c : la radio 0 decode a chaque evenement, une radio secondaire tous les
         * RX_SEC_DECODE_EVENTS evenements (rx_stream_note entre deux). */
        rx_stream_note(&s, eo[e], node);
        if ((e + 1) % every) continue;
        int n = rx_stream_decode(&s, ring, work, false, decs, &which, out, 79, NULL);
        /* Comme cc1101.c : apres une trame, le reliquat deja recu se decode tout de suite. */
        while (which >= 0 && which < decs->n && n >= decs->dec[which]->cmp_bits) {
            const rx_decoder_desc_t *d = decs->dec[which];
            frames++; out[n] = 0;
            int k = 0; for (int j = 0; j < RX_DEC_COUNT; j++) if (rx_decoder(j) == d) k = j;
            if (rx_confirm_push_bits(&c[k], out, n, d->cmp_bits, d->frame_bits, g_tend[ei[e]])
                && expect && !strncmp(out, expect, (size_t)d->cmp_bits)) confirmed++;
            which = -1;
            n = rx_stream_decode_pending(&s, ring, work, decs, &which, out, 79, NULL);
        }
    }
    *frames_out = frames;
    return confirmed;
}

static int listen_decs(const rx_stream_decoders_t *decs, size_t cap, size_t node, int lag,
                       const char *expect, int *frames_out) {
    /* La radio 433 (anneau SEC_RING) decode par paquets, comme dans cc1101.c ; la 868 a chaque evenement. */
    return listen_decs_every(decs, cap, node, lag, cap == SEC_RING ? RX_SEC_DECODE_EVENTS : 1, expect, frames_out);
}

/* Impulsions (niveau, duree) a la suite, a partir de t : les hauts deviennent des impulsions. */
typedef struct { uint8_t l; uint32_t us; } lv_t;
static int64_t add_levels(int64_t t, const lv_t *p, int n) {
    for (int i = 0; i < n; i++) { if (p[i].l) add_pulse(t, p[i].us); t += p[i].us; }
    return t;
}
/* Un appui 433 de n trames du protocole dec, avec du bruit autour (comme build_press). Rend dans
 * `expect` les bits que le decodeur doit rendre. */
static void build_press_433(int dec, int64_t t0, int n, uint32_t noise_hz, int64_t end, char *expect) {
    g_np = 0;
    int64_t t = t0, fs[64], fe[64];
    lv_t lv[256];
    if (dec == RX_DEC_SOMFY_RTS) {
        somfy_rts_frame_t f = { .rolling_code = (uint16_t)rnd(), .cmd = SOMFY_RTS_CMD_UP, .address = rnd() & 0xFFFFFF };
        f.key = (uint8_t)(SOMFY_RTS_KEY_PREFIX | (f.rolling_code & 0x0F));
        uint8_t b[SOMFY_RTS_FRAME_BYTES]; somfy_rts_pack(&f, b);
        for (int i = 0; i < SOMFY_RTS_FRAME_BITS; i++) expect[i] = ((b[i >> 3] >> (7 - (i & 7))) & 1) ? '1' : '0';
        expect[SOMFY_RTS_FRAME_BITS] = 0;
        for (int k = 0; k < n; k++) {
            somfy_rts_pulse_t p[SOMFY_RTS_MAX_PULSES];
            int np = somfy_rts_tx_pulses(b, k == 0, p, SOMFY_RTS_MAX_PULSES), m = 0;
            if (k == 0) { lv[m++] = (lv_t){ 1, SOMFY_RTS_WAKEUP_HIGH_US }; lv[m++] = (lv_t){ 0, SOMFY_RTS_WAKEUP_LOW_US }; }
            for (int i = 0; i < np; i++) lv[m++] = (lv_t){ p[i].level, p[i].us };
            fs[k] = t; t = add_levels(t, lv, m); fe[k] = t; t += SOMFY_RTS_INTER_FRAME_US;
        }
    } else {
        uint16_t code = (uint16_t)(rnd() & 0xFFF);
        for (int i = 0; i < CAME_TX_CODE_BITS; i++) expect[i] = ((code >> (CAME_TX_CODE_BITS - 1 - i)) & 1) ? '1' : '0';
        expect[CAME_TX_CODE_BITS] = 0;
        uint8_t l8[2 * (1 + CAME_TX_CODE_BITS)]; uint32_t us[2 * (1 + CAME_TX_CODE_BITS)];
        int np = came_tx_build_frame(code, l8, us, (int)(sizeof l8 / sizeof l8[0]));
        for (int k = 0; k < n; k++) {
            for (int i = 0; i < np; i++) lv[i] = (lv_t){ l8[i], us[i] };
            fs[k] = t; t = add_levels(t, lv, np); fe[k] = t;   /* le dernier bas porte le silence */
        }
    }
    if (noise_hz) {
        for (int64_t u = rnd_in(0, 2000000 / noise_hz); u < end; u += rnd_in(1, 2000000 / noise_hz)) {
            bool inside = false;
            for (int k = 0; k < n; k++) if (u >= fs[k] - 200 && u < fe[k] + 200) inside = true;
            if (!inside) add_pulse(u, rnd_in(20, 150));
        }
    }
    qsort(g_p, (size_t)g_np, sizeof g_p[0], cmp_pulse);
}

/* Une reception 433 entiere sur l'anneau continu d'une radio secondaire, comme cc1101.c : evenements
 * de SEC_CHUNK, decodage tous les RX_SEC_DECODE_EVENTS evenements et a la fin (is_last), puis la suite
 * de la reception (rx_stream_decode_pending) jusqu'a epuisement. Rend les trames rendues. */
static int reception_frames(const rx_stream_decoders_t *decs, const char *expect, int *good) {
    static kq_sym_t ring[SEC_RING], work[SEC_RING];
    rx_stream_t s; memset(&s, 0, sizeof s); rx_stream_reset(&s, SEC_RING, SEC_CHUNK, RX_EVENT_QUEUE_DEPTH);
    rx_stream_set_continuous(&s, true);
    int frames = 0, ev = 0; *good = 0;
    size_t w = 0, off = 0, in = 0;
    char out[80];
    for (int i = 0; i < g_ns; i++) {
        ring[w] = g_sym[i]; w = (w + 1) % SEC_RING; in++;
        const bool last = i == g_ns - 1;
        if (in < SEC_CHUNK && !last) continue;
        rx_stream_note(&s, off, in); off = w; in = 0;
        if (++ev % RX_SEC_DECODE_EVENTS && !last) continue;
        int which = 0;
        int n = rx_stream_decode(&s, ring, work, last, decs, &which, out, 79, NULL);
        while (1) {
            if (which >= 0 && which < decs->n && n >= decs->dec[which]->cmp_bits) {
                frames++; out[n] = 0;
                if (expect && !strncmp(out, expect, (size_t)decs->dec[which]->cmp_bits)) (*good)++;
            } else if (!s.final_pending) break;
            if (!s.final_pending) break;
            which = -1;
            n = rx_stream_decode_pending(&s, ring, work, decs, &which, out, 79, NULL);
        }
    }
    return frames;
}

static void random_bits(char *b) {
    for (int i = 0; i < 66; i++) b[i] = (rnd() & 1) ? '1' : '0';
    b[66] = 0;
}

typedef int (*listen_fn)(const char *bits, size_t node, int *frames);

/* Taux d'appuis captes (en %) pour des appuis de n trames, sur `trials` essais a phase aleatoire. */
static int capture_rate(listen_fn fn, size_t node, int n, uint32_t noise_hz, int trials, int *max_frames) {
    int got = 0; *max_frames = 0;
    for (int k = 0; k < trials; k++) {
        char bits[67]; random_bits(bits);
        int64_t t0 = rnd_in(20000, WINDOW_US + 20000);   /* phase de l'appui dans les fenetres */
        build_press(t0, n, bits, noise_hz, t0 + n * 120000 + 600000);
        to_symbols();
        int frames = 0;
        if (fn(bits, node, &frames) > 0) got++;
        if (frames > *max_frames) *max_frames = frames;
    }
    return got * 100 / trials;
}

int main(void) {
    printf("Banc rx_stream : appuis simules, decodeur et confirmation reels\n");
    static const uint32_t noise[] = { 0, 300, 1500 };
    const size_t node = NODE;   /* le decoupage compile (rx_dma.h) */
    printf("  descripteurs de %u symboles, file de %u evenements\n", (unsigned)NODE, (unsigned)RX_EVENT_QUEUE_DEPTH);
    const int trials = 120;
    char name[200];
    int lost_windows = 0;
    for (size_t z = 0; z < sizeof noise / sizeof noise[0]; z++) {
        for (int n = 1; n <= 6; n++) {
            int fmax_c = 0, fmax_w = 0;
            int rc = capture_rate(listen_continuous, node, n, noise[z], trials, &fmax_c);
            int rw = capture_rate(listen_windows, 128, n, noise[z], trials, &fmax_w);
            printf("  bruit %4u imp/s, appui de %d trame(s) : continue %3d %%, fenetres %3d %%\n",
                   (unsigned)noise[z], n, rc, rw);
            if (n == 1) {
                snprintf(name, sizeof name, "bruit %u : un appui d'UNE trame n'est jamais confirme (#39), continue", (unsigned)noise[z]);
                check(rc == 0, name);
                snprintf(name, sizeof name, "bruit %u : un appui d'UNE trame n'est jamais confirme (#39), fenetres", (unsigned)noise[z]);
                check(rw == 0, name);
            } else {
                snprintf(name, sizeof name, "bruit %u, appui de %d trames : l'ecoute continue le capte toujours", (unsigned)noise[z], n);
                check(rc == 100, name);
                if (rw < 100) lost_windows++;
            }
        }
    }
    check(lost_windows > 0, "temoin : l'ecoute par fenetres perd des appuis (le defaut constate sur la carte)");
    snprintf(name, sizeof name, "toute trame rendue par l'ecoute continue a ses %d bits (%d trame(s) courte(s))", RXC_FULL_BITS, g_short);
    check(g_short == 0, name);

    /* Consommateur en retard de 0 a RX_EVENT_QUEUE_DEPTH evenements, bruit 1500 imp/s, appui d'UNE
     * trame apres que l'anneau a deja tourne : jamais confirme (#39), jamais rendu deux fois. */
    for (int lag = 0; lag <= RX_EVENT_QUEUE_DEPTH; lag++) {
        int conf = 0, twice = 0;
        for (int k = 0; k < 100; k++) {
            char bits[67]; random_bits(bits);
            int64_t t0 = rnd_in(600000, 900000);
            build_press(t0, 1, bits, 1500, t0 + 1500000);
            to_symbols();
            int frames = 0;
            if (listen_lag(bits, node, lag, &frames) > 0) conf++;
            if (frames > 1) twice++;
        }
        snprintf(name, sizeof name, "retard de %d evenement(s) : appui d'UNE trame confirme %d/100, rendu deux fois %d/100 (#39)", lag, conf, twice);
        check(conf == 0 && twice == 0, name);
    }

    /* Bouton tenu : 30 trames, l'anneau de 1024 symboles reboucle plusieurs fois. L'ecoute continue
     * doit rendre presque chaque trame (la premiere attend parfois la seconde pour se completer). */
    for (size_t z = 0; z < sizeof noise / sizeof noise[0]; z++) {
        int worst = 1000;
        for (int k = 0; k < 20; k++) {
            char bits[67]; random_bits(bits);
            int64_t t0 = rnd_in(20000, WINDOW_US + 20000);
            build_press(t0, 30, bits, noise[z], t0 + 30 * 120000 + 600000);
            to_symbols();
            int frames = 0;
            listen_continuous(bits, node, &frames);
            if (frames < worst) worst = frames;
        }
        snprintf(name, sizeof name, "bruit %u, bouton tenu 30 trames (anneau reboucle) : au moins 28 trames rendues (pire cas %d)",
                 (unsigned)noise[z], worst);
        check(worst >= 28, name);
    }

    /* File pleine au rebouclage : l'evenement du dernier descripteur est perdu, et signale. Le
     * suivant commence AVANT la position courante dans l'anneau : la position absolue doit le
     * suivre, sinon l'ecoute reste aveugle pendant presque un tour d'anneau. */
    g_drop_wrap = DROP_SIGNALED;
    {
        int worst = 1000;
        for (int k = 0; k < 20; k++) {
            char bits[67]; random_bits(bits);
            int64_t t0 = rnd_in(20000, WINDOW_US + 20000);
            build_press(t0, 30, bits, 300, t0 + 30 * 120000 + 600000);
            to_symbols();
            int frames = 0;
            listen_continuous(bits, node, &frames);
            if (frames < worst) worst = frames;
        }
        snprintf(name, sizeof name, "file pleine au rebouclage, bouton tenu 30 trames : au moins 24 trames rendues (pire cas %d)", worst);
        check(worst >= 24, name);
    }
    /* Perte NON signalee au rebouclage : rx_stream doit voir que l'evenement ne suit pas le
     * precedent, repartir de lui, et ne jamais confirmer un appui d'une trame. */
    g_drop_wrap = DROP_SILENT;
    {
        int worst = 1000, conf1 = 0;
        for (int k = 0; k < 20; k++) {
            char bits[67]; random_bits(bits);
            int64_t t0 = rnd_in(20000, WINDOW_US + 20000);
            build_press(t0, 30, bits, 300, t0 + 30 * 120000 + 600000);
            to_symbols();
            int frames = 0;
            listen_continuous(bits, node, &frames);
            if (frames < worst) worst = frames;
            build_press(t0, 1, bits, 1500, t0 + 1500000);
            to_symbols();
            if (listen_continuous(bits, node, &frames) > 0) conf1++;
        }
        snprintf(name, sizeof name, "perte non signalee au rebouclage : au moins 24 trames sur 30 (pire cas %d), appui d'UNE trame jamais confirme (%d/20)", worst, conf1);
        check(worst >= 24 && conf1 == 0, name);
    }
    g_drop_wrap = DROP_NONE;
    /* ── Deux radios : la 868 (KeeLoq, anneau DMA) et la 433 (Somfy + CAME, anneau sans DMA) ── */
    const rx_stream_decoders_t decs868 = { { rx_decoder(RX_DEC_KEELOQ) }, 1 };
    const rx_stream_decoders_t decs433 = { { rx_decoder(RX_DEC_SOMFY_RTS), rx_decoder(RX_DEC_CAME_TOP432) }, 2 };
    printf("  radio 433 : anneau de %u symboles, evenements de %u symboles (demi-bloc RMT)\n", (unsigned)SEC_RING, (unsigned)SEC_CHUNK);
    static const int protos433[] = { RX_DEC_SOMFY_RTS, RX_DEC_CAME_TOP432 };
    for (size_t pi = 0; pi < 2; pi++) {
        const int dec = protos433[pi];
        const char *pname = rx_decoder(dec)->name;
        const int nmin = dec == RX_DEC_SOMFY_RTS ? 2 : 3;   /* CAME : la 1re trame d'une rafale n'a pas de silence avant elle */
        for (int lag = 0; lag <= RX_EVENT_QUEUE_DEPTH; lag++) {
            int conf1 = 0, twice = 0, conf2 = 0;
            for (int k = 0; k < 40; k++) {
                char expect[80], expect2[80];
                int64_t t0 = rnd_in(200000, 400000);
                build_press_433(dec, t0, 1, 1500, t0 + 1200000, expect);
                to_symbols();
                int frames = 0;
                if (listen_decs(&decs433, SEC_RING, SEC_CHUNK, lag, expect, &frames) > 0) conf1++;
                if (frames > 1) twice++;
                build_press_433(dec, t0, nmin, 1500, t0 + 1500000, expect2);
                to_symbols();
                if (listen_decs(&decs433, SEC_RING, SEC_CHUNK, lag, expect2, &frames) > 0) conf2++;
            }
            snprintf(name, sizeof name, "433 %s, retard %d : appui d'UNE trame confirme %d/40, rendu deux fois %d/40 (#39) ; appui de %d trames capte %d/40",
                     pname, lag, conf1, twice, nmin, conf2);
            check(conf1 == 0 && twice == 0 && conf2 == 40, name);
        }
    }
    /* Une reception qui porte la trame Somfy ET sa repetition (27 ms apres, sous le silence de fin) :
     * les deux sont rendues, donc l'appui se confirme. Mesure sur carte le 2026-12-21 : seule la
     * premiere l'etait (fin de reception consommee d'un coup, dernier bas = marqueur de duree 0). */
    {
        int ok2 = 0;
        for (int k = 0; k < 40; k++) {
            char expect[80]; int good = 0;
            build_press_433(RX_DEC_SOMFY_RTS, 300000, 2, 0, 900000, expect);
            to_symbols();
            if (reception_frames(&decs433, expect, &good) == 2 && good == 2) ok2++;
        }
        snprintf(name, sizeof name, "433 : une reception portant la trame Somfy et sa repetition rend les deux (%d/40)", ok2);
        check(ok2 == 40, name);
    }

    /* Aucune confusion de radio : une trame 433 n'est jamais lue par le flux 868, ni l'inverse. */
    {
        int wrong = 0;
        for (int k = 0; k < 40; k++) {
            char expect[80]; int frames = 0;
            for (size_t pi = 0; pi < 2; pi++) {
                build_press_433(protos433[pi], 300000, 4, 300, 1500000, expect);
                to_symbols();
                listen_decs(&decs868, CAP, NODE, 0, NULL, &frames);
                wrong += frames;
            }
            char bits[67]; random_bits(bits);
            build_press(300000, 4, bits, 300, 1500000);
            to_symbols();
            listen_decs(&decs433, SEC_RING, SEC_CHUNK, 0, NULL, &frames);
            wrong += frames;
        }
        snprintf(name, sizeof name, "radios separees : %d trame(s) 433 lue(s) en 868 ou 868 en 433 (sur 120 appuis)", wrong);
        check(wrong == 0, name);
    }

    printf(g_fail ? "ECHEC : %d controle(s)\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
