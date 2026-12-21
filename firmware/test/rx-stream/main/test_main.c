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

#define CAP        KEELOQ_CAP_SYMBOLS
#define TE         400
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

/* Une trame KeeLoq : preambule (23 alternances de Te, la derniere haute), entete basse de 10 Te,
 * puis 66 bits : '1' = Te haut + 2 Te bas, '0' = 2 Te haut + Te bas. Rend la fin de la trame. */
static int64_t add_frame(int64_t t, const char *bits) {
    for (int i = 0; i < 23; i++, t += TE) if (!(i & 1)) add_pulse(t, TE);
    t += 10 * TE;
    for (int i = 0; i < 66; i++) {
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
        g_sym[g_ns] = (kq_sym_t){ .duration0 = g_p[i].d, .level0 = 1, .duration1 = (uint16_t)(low > 32767 ? 32767 : low), .level1 = 0 };
        g_tend[g_ns] = g_p[i].t + g_p[i].d + low;
        g_eof[g_ns] = eof;
        g_ns++;
    }
}

/* ── Ecoute continue : rx_stream sur l'anneau, un evenement par descripteur plein ou fin. ──
 * g_drop_wrap : perd l'evenement du DERNIER descripteur de l'anneau (file pleine au moment du
 * rebouclage), signale par rx_stream_overrun comme le fait cc1101.c. L'evenement suivant commence
 * alors au debut de l'anneau, AVANT la position courante. */
static bool g_drop_wrap = false;
static int listen_continuous(const char *bits, size_t node, int *frames_out) {
    static kq_sym_t ring[CAP], work[CAP];
    rx_stream_t s; memset(&s, 0, sizeof s); rx_stream_reset(&s, CAP, node);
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
            if (g_drop_wrap && !last && w == 0) {   /* evenement du dernier descripteur perdu */
                dropped = true; ev_off = w; in_node = 0; continue;
            }
            if (dropped) { rx_stream_overrun(&s); dropped = false; }
            int te = 0;
            int n = rx_stream_event(&s, ring, work, ev_off, in_node, last, out, 79, &te);
            if (n >= 64) {
                frames++;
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
    const size_t node = CAP / 16;   /* le decoupage de rx_dma.h aujourd'hui : 64 symboles */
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
    g_drop_wrap = true;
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
    g_drop_wrap = false;
    printf(g_fail ? "ECHEC : %d controle(s)\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
