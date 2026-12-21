/* Banc de l'ecran du mikroBUS (display_view.c) : ce qui s'affiche selon l'etat du boitier, quand
 * l'ecran s'attenue et s'eteint, et les pixels d'une ligne. Pur : un simple cc suffit. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "display_png.h"
#include "display_view.h"
#include "font5x7.h"
#include "shutter_cmd.h"

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("ECHEC : %s\n", msg); failures++; } else printf("ok   : %s\n", msg); } while (0)

/* Ecran de la Click : 96 x 96 points, soit 16 x 12 cellules. Le banc prend la taille de la mise en
 * page la plus courante ; display.c la tire de la declaration de l'ecran. */
#define COLS (96 / DISPLAY_CELL_W)
#define ROWS (96 / DISPLAY_CELL_H)

/* 2026-12-18 14:32:00 UTC (le banc tourne en TZ=UTC0) */
#define T_CMD ((time_t)1797604320)

static display_state_t connected(void) {
    display_state_t s;
    memset(&s, 0, sizeof s);
    s.net = DISPLAY_NET_CONNECTED;
    strcpy(s.ip, "192.168.20.143");
    strcpy(s.host, "openprofalux-a1b2");
    return s;
}

static int row_of(const display_view_t *v, const char *text) {
    for (int r = 0; r < v->rows; r++) if (!strcmp(v->text[r], text)) return r;
    return -1;
}

/* Couleur d'un point (x, y) de l'ecran : la bande qui le contient, calculee seule. */
static uint16_t pixel_at(const display_scene_t *sc, int x, int y) {
    static uint8_t b[DISPLAY_TRACE_LEN_MAX * DISPLAY_CELL_H * 2];
    display_render_band(sc, y / DISPLAY_CELL_H, b);
    const uint8_t *p = b + ((size_t)(y % DISPLAY_CELL_H) * (size_t)sc->width + (size_t)x) * 2;
    return (uint16_t)(p[0] << 8 | p[1]);
}

/* Nombre de points de couleur c dans le rectangle [x0, x1] x [y0, y1]. */
static int count_color(const display_scene_t *sc, int x0, int x1, int y0, int y1, uint16_t c) {
    int n = 0;
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) n += pixel_at(sc, x, y) == c;
    return n;
}

/* Couleur de la cellule col de la ligne row (deux couleurs par ligne au plus). */
static int cell_color(const display_view_t *v, int row, int col) {
    if (row < 0 || row >= v->rows) return -1;   /* ligne introuvable : un echec, pas un debordement */
    return v->split[row] > 0 && col >= v->split[row] ? v->color_right[row] : v->color[row];
}


/* ── Copie d'ecran : un PNG en memoire, relu par un decodeur minimal (blocs « stored » seulement) ── */
typedef struct { uint8_t *buf; size_t len, cap; int calls; } membuf_t;
static int mem_write(const uint8_t *b, size_t n, void *ctx) {
    membuf_t *m = ctx;
    if (m->len + n > m->cap) return 1;
    memcpy(m->buf + m->len, b, n); m->len += n; m->calls++;
    return 0;
}
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t ref_crc(const uint8_t *p, size_t n) {   /* CRC-32 de reference, bit a bit */
    uint32_t c = 0xFFFFFFFFu;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1; }
    return c ^ 0xFFFFFFFFu;
}
/* Relit le PNG : signature, CRC de chaque bloc, IHDR, flux zlib (blocs stored, Adler-32). Rend les
 * dimensions et les pixels RGB888 (sans octets de filtre) dans out, ou -1 sur le premier defaut. */
static int png_decode(const uint8_t *png, size_t len, uint32_t *w, uint32_t *h, uint8_t *out, size_t out_cap) {
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (len < 8 || memcmp(png, sig, 8)) return -1;
    size_t at = 8, o = 0; int ended = 0, ihdr = 0;
    static uint8_t z[2 * 1024 * 1024]; size_t zl = 0;
    while (at + 12 <= len && !ended) {
        uint32_t n = rd32(png + at);
        if (at + 12 + n > len || rd32(png + at + 8 + n) != ref_crc(png + at + 4, n + 4)) return -1;
        const uint8_t *t = png + at + 4, *d = t + 4;
        if (!memcmp(t, DISPLAY_PNG_CHUNK_IHDR, DISPLAY_PNG_CHUNK_TYPE_LEN)) { *w = rd32(d); *h = rd32(d + 4); if (d[8] != 8 || d[9] != 2) return -1; ihdr = 1; }
        else if (!memcmp(t, DISPLAY_PNG_CHUNK_IDAT, DISPLAY_PNG_CHUNK_TYPE_LEN)) { if (zl + n > sizeof z) return -1; memcpy(z + zl, d, n); zl += n; }
        else if (!memcmp(t, DISPLAY_PNG_CHUNK_IEND, DISPLAY_PNG_CHUNK_TYPE_LEN)) ended = 1;
        at += 12 + n;
    }
    if (!ended || !ihdr || zl < 6 || (z[0] << 8 | z[1]) % 31) return -1;
    size_t p = 2; int last = 0; uint32_t a = 1, b = 0;
    size_t row = 1 + (size_t)*w * 3, inrow = 0;
    while (!last) {
        if (p + 5 > zl || (z[p] & 6) != 0) return -1;   /* BTYPE 00 : stored */
        last = z[p] & 1;
        uint16_t n = (uint16_t)(z[p + 1] | z[p + 2] << 8), nn = (uint16_t)(z[p + 3] | z[p + 4] << 8);
        if ((uint16_t)~n != nn || p + 5 + n > zl) return -1;
        for (size_t i = 0; i < n; i++) {
            uint8_t v = z[p + 5 + i];
            a = (a + v) % 65521; b = (b + a) % 65521;
            if (inrow == 0) { if (v != 0) return -1; }   /* filtre 0 */
            else { if (o >= out_cap) return -1; out[o++] = v; }
            inrow = (inrow + 1) % row;
        }
        p += 5 + n;
    }
    if (p + 4 != zl || rd32(z + p) != (b << 16 | a) || o != (size_t)*w * *h * 3) return -1;
    return 0;
}

/* Les radios de la Super, dans l'ordre de leur declaration : BOARD_RADIOS, RADIO_868 et RADIO_433
 * viennent de boards/isno-super.json (board_radios.h, engendre par gen_board_radios.py). */
#include "board_radios.h"

int main(void) {
    setenv("TZ", "UTC0", 1);
    tzset();

    /* ── Les ordres tels qu'ils partent vers shutters_cmd ── */
    CHECK(display_action_from_cmd(SH_CMD_UP) == DISPLAY_ACTION_OPEN, "up = ouvrir");
    CHECK(display_action_from_cmd(SH_CMD_DOWN) == DISPLAY_ACTION_CLOSE, "down = fermer");
    CHECK(display_action_from_cmd(SH_CMD_STOP) == DISPLAY_ACTION_STOP, "stop = arreter");
    CHECK(display_action_from_cmd(SH_CMD_POS) == DISPLAY_ACTION_POSITION, "pos = position");
    CHECK(display_action_from_cmd("prog") == DISPLAY_ACTION_NONE, "prog (appairage Somfy) : rien a montrer");
    CHECK(display_action_from_cmd(NULL) == DISPLAY_ACTION_NONE, "pas d'ordre : rien a montrer");

    /* ── Allume, attenue, eteint ── */
    CHECK(display_power(1000, 1000) == DISPLAY_POWER_ON, "activite a l'instant : allume");
    CHECK(display_power(DISPLAY_DIM_AFTER_MS - 1, 0) == DISPLAY_POWER_ON, "juste avant le delai : encore allume");
    CHECK(display_power(DISPLAY_DIM_AFTER_MS, 0) == DISPLAY_POWER_DIM, "delai passe : attenue");
    CHECK(display_power(DISPLAY_OFF_AFTER_MS - 1, 0) == DISPLAY_POWER_DIM, "avant l'extinction : encore attenue");
    CHECK(display_power(DISPLAY_OFF_AFTER_MS, 0) == DISPLAY_POWER_OFF, "longtemps sans activite : eteint (la dalle ne marque pas)");
    CHECK(display_power(0x100u, 0xFFFFFF00u) == DISPLAY_POWER_ON, "l'horloge de 32 bits fait le tour : toujours allume");
    CHECK(DISPLAY_DIM_AFTER_MS < DISPLAY_OFF_AFTER_MS, "l'attenuation precede l'extinction");

    /* ── Texte ASCII ── */
    char a[32];
    display_ascii("Chambre \xC3\x89lodie", a, sizeof a);
    CHECK(!strcmp(a, "Chambre Elodie"), "lettre accentuee ramenee a sa base (E de Elodie)");
    display_ascii("C\xC5\x93ur", a, sizeof a);
    CHECK(!strcmp(a, "Coeur"), "oe en deux lettres");
    display_ascii("Salon \xE6\x97\xA5", a, sizeof a);
    CHECK(!strcmp(a, "Salon ?"), "caractere sans equivalent : un seul '?'");
    display_ascii("a\xC3", a, sizeof a);
    CHECK(!strcmp(a, "a?"), "sequence UTF-8 coupee : '?', sans lire au-dela");
    display_ascii("abcdef", a, 4);
    CHECK(!strcmp(a, "abc"), "coupe a la taille du tampon, toujours termine");

    /* ── Vue : reseau connecte, aucun ordre ── */
    display_view_t v, w;
    display_state_t s = connected();
    CHECK(display_view_build(&s, T_CMD, 100, COLS, ROWS, &v) == ROWS, "vue construite sur 96 x 96");
    CHECK(!strcmp(v.text[0], "Wi-Fi connecte") && v.color[0] == DISPLAY_COLOR_OK, "ligne 1 : Wi-Fi connecte, en vert");
    CHECK(!strcmp(v.text[1], "192.168.20.143") && v.color[1] == DISPLAY_COLOR_VALUE, "ligne 2 : l'adresse IP, a taper dans le navigateur");
    CHECK(!strcmp(v.text[3], "openprofalux-a1b") && !strcmp(v.text[4], "2.local"), "le nom .local, sur deux lignes");
    CHECK(row_of(&v, "Dernier ordre") > 4, "l'intitule du dernier ordre, sous le reseau");
    CHECK(row_of(&v, "aucun") == row_of(&v, "Dernier ordre") + 1, "aucun ordre depuis le demarrage : « aucun »");

    /* ── Un ordre envoye, horloge a l'heure ── */
    s.has_cmd = true;
    strcpy(s.cmd_name, "Chambre parents");
    s.action = display_action_from_cmd(SH_CMD_DOWN);
    s.cmd_time = T_CMD; s.cmd_uptime_s = 100;
    display_view_build(&s, T_CMD + 30, 130, COLS, ROWS, &v);
    int r = row_of(&v, "Dernier ordre");
    CHECK(r > 0 && !strcmp(v.text[r + 1], "Chambre parents"), "le nom du volet vise");
    CHECK(!strcmp(v.text[r + 3], "Fermer"), "l'action envoyee");
    CHECK(!strcmp(v.text[r + 4], "a 14:32"), "l'heure de l'ordre");
    CHECK(r + 4 < ROWS, "tout tient dans l'ecran");

    s.action = display_action_from_cmd(SH_CMD_POS); s.value = 40;
    display_view_build(&s, T_CMD + 30, 130, COLS, ROWS, &v);
    CHECK(!strcmp(v.text[r + 3], "Ferme a 40%"), "position : le % de fermeture vise");
    s.value = 250;
    display_view_build(&s, T_CMD + 30, 130, COLS, ROWS, &v);
    CHECK(!strcmp(v.text[r + 3], "Ferme a 100%"), "position hors bornes : ramenee a 100 %");

    /* ── Horloge pas encore a l'heure (SNTP) : l'anciennete de l'ordre ── */
    s.action = display_action_from_cmd(SH_CMD_UP);
    s.cmd_time = 5; s.cmd_uptime_s = 100;
    display_view_build(&s, 5 + 200, 100 + 200, COLS, ROWS, &v);
    CHECK(!strcmp(v.text[r + 3], "Ouvrir"), "ouvrir");
    CHECK(!strcmp(v.text[r + 4], "il y a 3 min"), "sans heure juste : il y a 3 min");
    display_view_build(&s, 5 + 20, 100 + 20, COLS, ROWS, &v);
    CHECK(!strcmp(v.text[r + 4], "a l'instant"), "sans heure juste, a l'instant");
    display_view_build(&s, 5, 100 + 7300, COLS, ROWS, &v);
    CHECK(!strcmp(v.text[r + 4], "il y a 2 h"), "sans heure juste, il y a 2 h");

    /* ── Nom de volet trop long : coupe sur deux lignes, et le dit ── */
    strcpy(s.cmd_name, "Bureau du fond a gauche");   /* 23 caracteres, le maximum d'un nom */
    display_view_build(&s, T_CMD, 100, COLS, ROWS, &v);
    CHECK(!strcmp(v.text[r + 1], "Bureau du fond a") && !strcmp(v.text[r + 2], " gauche"), "nom long : sur deux lignes, en entier");
    display_state_t big = s;
    big.net = DISPLAY_NET_CONNECTED;
    strcpy(big.host, "un-nom-de-boitier-tres-long-xyz");
    display_view_build(&big, T_CMD, 100, COLS, ROWS, &w);
    CHECK(w.text[4][COLS - 1] == '~' && strlen(w.text[4]) == COLS, "nom .local qui deborde : '~' en fin de seconde ligne");

    /* ── Reseau perdu, point d'acces, pas d'adresse ── */
    s = connected();
    s.net = DISPLAY_NET_FALLBACK; strcpy(s.ip, "192.168.4.1");
    display_view_build(&s, T_CMD, 100, COLS, ROWS, &v);
    CHECK(!strcmp(v.text[0], "Wi-Fi perdu") && v.color[0] == DISPLAY_COLOR_WARN, "reseau perdu : le dire, en couleur d'alerte");
    CHECK(!strcmp(v.text[1], "192.168.4.1"), "reseau perdu : l'adresse du point d'acces de secours");
    CHECK(v.text[3][0] == 0 && v.text[4][0] == 0, "reseau perdu : pas de nom .local (mDNS seulement sur le reseau de la maison)");
    s.net = DISPLAY_NET_SETUP;
    display_view_build(&s, T_CMD, 100, COLS, ROWS, &v);
    CHECK(!strcmp(v.text[0], "Wi-Fi a regler") && v.color[0] == DISPLAY_COLOR_WARN, "aucun reseau configure : a regler");
    s.net = DISPLAY_NET_SEARCHING; s.ip[0] = 0;
    display_view_build(&s, T_CMD, 100, COLS, ROWS, &v);
    CHECK(!strcmp(v.text[0], "Wi-Fi: recherche"), "reseau configure, pas encore d'adresse : recherche");
    CHECK(!strcmp(v.text[1], "pas d'adresse") && v.color[1] == DISPLAY_COLOR_LABEL, "pas d'adresse : le dire, en gris");

    /* ── Tailles d'ecran ── */
    CHECK(display_view_build(&s, T_CMD, 100, COLS, DISPLAY_ROWS_NEEDED - 1, &v) == -1, "ecran trop bas : refuse");
    CHECK(display_view_build(&s, T_CMD, 100, 15, ROWS, &v) == -1, "ecran trop etroit pour une adresse IP : refuse");
    CHECK(display_view_build(&s, T_CMD, 100, DISPLAY_COLS_MAX + 1, ROWS, &v) == -1, "plus large que la vue : refuse");

    /* ── Comparaison : redessiner seulement ce qui change ── */
    s = connected();
    display_view_build(&s, T_CMD, 100, COLS, ROWS, &v);
    display_view_build(&s, T_CMD, 100, COLS, ROWS, &w);
    CHECK(display_view_equal(&v, &w), "meme etat : meme vue, rien a redessiner");
    strcpy(s.ip, "192.168.20.144");
    display_view_build(&s, T_CMD, 100, COLS, ROWS, &w);
    CHECK(!display_view_equal(&v, &w), "adresse changee : vue differente");

    /* ── Pixels d'une ligne ── */
    static uint8_t band[96 * DISPLAY_CELL_H * 2];
    memset(&v, 0, sizeof v); v.cols = COLS; v.rows = ROWS;
    strcpy(v.text[0], "A"); v.color[0] = DISPLAY_COLOR_OK;
    display_render_row(&v, 0, 96, band);
    const uint8_t *gA = FONT5X7['A' - FONT5X7_FIRST];
    int lit = 0, wrong = 0;
    for (int y = 0; y < DISPLAY_CELL_H; y++)
        for (int x = 0; x < 96; x++) {
            const uint8_t *p = band + (y * 96 + x) * 2;
            uint16_t px = (uint16_t)(p[0] << 8 | p[1]);
            int want = x < FONT5X7_W && y < FONT5X7_H && (gA[x] >> y & 1);
            if (want) { lit++; if (px != display_color_rgb565(DISPLAY_COLOR_OK)) wrong++; }
            else if (px) wrong++;
        }
    CHECK(lit > 0 && wrong == 0, "la lettre A dessinee point par point, dans la couleur de sa ligne");
    uint16_t ok = display_color_rgb565(DISPLAY_COLOR_OK);
    int y0 = 0; while (y0 < FONT5X7_H && !(gA[0] >> y0 & 1)) y0++;   /* premier point allume de la 1re colonne */
    CHECK(y0 < FONT5X7_H && band[(y0 * 96) * 2] == (uint8_t)(ok >> 8) && band[(y0 * 96) * 2 + 1] == (uint8_t)ok,
          "octet de poids fort en tete, comme l'attend le SSD1351");
    /* Une ligne plus longue que l'ecran : AddressSanitizer arrete le banc si elle deborde du tampon,
     * et le dernier caractere (G) ne doit laisser aucun point au-dela de la 16e cellule. */
    strcpy(v.text[1], "0123456789ABCDEF@");   /* 17 caracteres pour 16 cellules */
    display_render_row(&v, 1, 93, band);      /* 93 points : 15 cellules entieres, la 16e n'en a que 3 */
    int beyond = 0;
    for (int y = 0; y < DISPLAY_CELL_H; y++) for (int x = 15 * DISPLAY_CELL_W; x < 93; x++) beyond |= band[(y * 93 + x) * 2] | band[(y * 93 + x) * 2 + 1];
    CHECK(!beyond, "une cellule qui ne tient pas entiere n'est pas dessinee");
    display_render_row(&v, 5, 96, band);
    int any = 0; for (size_t i = 0; i < sizeof band; i++) any |= band[i];
    CHECK(!any, "ligne vide : tout noir");


    /* ══ Choix de l'ecran ══ */
    display_pick_t pk = { .net = DISPLAY_NET_CONNECTED, .now_ms = 100000, .net_change_ms = 0 };
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_RADIO, "sur le reseau, sans ordre : la radio en direct (ecran par defaut)");
    pk.net = DISPLAY_NET_FALLBACK;
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_NETWORK, "reseau perdu : l'ecran du reseau (l'adresse du point d'acces)");
    pk.net = DISPLAY_NET_SETUP;
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_NETWORK, "Wi-Fi a regler : l'ecran du reseau");
    pk.net = DISPLAY_NET_CONNECTED; pk.net_change_ms = pk.now_ms - (DISPLAY_NET_HOLD_MS - 1);
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_NETWORK, "adresse tout juste obtenue : l'ecran du reseau, le temps de la lire");
    pk.net_change_ms = pk.now_ms - DISPLAY_NET_HOLD_MS;
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_RADIO, "apres DISPLAY_NET_HOLD_MS : retour a la radio");
    pk.has_cmd = true; pk.shutter_ms = pk.now_ms - (DISPLAY_SHUTTER_HOLD_MS - 1);
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_SHUTTER, "un ordre : l'ecran du volet prend la main");
    pk.shutter_ms = pk.now_ms - DISPLAY_SHUTTER_HOLD_MS;
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_RADIO, "DISPLAY_SHUTTER_HOLD_MS apres l'ordre, volet arrete : retour a la radio");
    pk.moving = true;
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_SHUTTER, "volet encore en mouvement : il garde la main, meme apres le delai");
    pk.moving = false; pk.net = DISPLAY_NET_FALLBACK; pk.shutter_ms = pk.now_ms;
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_SHUTTER, "un ordre prend la main meme hors du reseau de la maison");
    pk.net = DISPLAY_NET_CONNECTED; pk.now_ms = 0x100u; pk.shutter_ms = 0xFFFFFF00u; pk.net_change_ms = 0xFFFFFF00u - DISPLAY_NET_HOLD_MS;
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_SHUTTER, "l'horloge de 32 bits fait le tour : l'ordre garde la main");
    pk.has_cmd = false;
    CHECK(display_pick_screen(&pk) == DISPLAY_SCREEN_RADIO, "sans ordre (has_cmd faux), aucun ecran de volet");
    CHECK(display_move_from_dir(+1) == DISPLAY_MOVE_OPENING && display_move_from_dir(-1) == DISPLAY_MOVE_CLOSING
          && display_move_from_dir(0) == DISPLAY_MOVE_STILL, "sens : +1 monte (ouvre), -1 descend (ferme), 0 arret");

    /* ══ Courbes ══ */
    static display_traces_t ts;
    CHECK(display_traces_init(&ts, BOARD_RADIOS, BOARD_RADIO_COUNT, 96) == BOARD_RADIO_COUNT, "chaque radio declaree : une courbe");
    CHECK(ts.t[0].radio == RADIO_433 && !strcmp(ts.t[0].band, "433") && ts.t[0].color == DISPLAY_COLOR_TRACE_0,
          "la plus basse frequence d'abord : 433 en haut, couleur du premier rang");
    CHECK(ts.t[1].radio == RADIO_868 && !strcmp(ts.t[1].band, "868") && ts.t[1].color == DISPLAY_COLOR_TRACE_1,
          "868 ensuite, couleur du second rang");
    CHECK(display_traces_rank(&ts, RADIO_868) == 1 && display_traces_rank(&ts, RADIO_433) == 0 && display_traces_rank(&ts, 5) == -1,
          "rang d'une radio par son index");
    const display_radio_decl_t unnamed[] = { { "", 863000, 870000 } };
    static display_traces_t one;
    CHECK(display_traces_init(&one, unnamed, 1, 96) == 1 && !strcmp(one.t[0].band, "866"),
          "radio sans nom de bande : l'etiquette vient de ses bornes declarees");
    CHECK(display_traces_init(&one, BOARD_RADIOS, 0, 96) == -1, "aucune radio : refuse");
    CHECK(display_traces_init(&one, BOARD_RADIOS, DISPLAY_TRACES_MAX + 1, 96) == -1, "plus de radios que de couleurs : refuse");
    CHECK(display_traces_init(&one, BOARD_RADIOS, BOARD_RADIO_COUNT, DISPLAY_TRACE_LEN_MAX + 1) == -1, "courbe plus longue que ses tableaux : refuse");
    CHECK(!display_trace_has_samples(&ts, 0) && !display_trace_has_samples(&ts, 1), "au depart : aucun echantillon");
    display_traces_sample(&ts, 1, 0, -50);
    CHECK(ts.t[1].dbm[0] == DISPLAY_RSSI_NONE, "numero 0 (jamais d'ecoute) : un trou, pas une valeur");
    display_traces_sample(&ts, 1, 7, -50);
    CHECK(ts.t[1].dbm[1] == -50, "echantillon nouveau : sa valeur");
    display_traces_sample(&ts, 1, 7, -50);
    CHECK(ts.t[1].dbm[2] == DISPLAY_RSSI_NONE, "meme numero (pas de nouvelle fenetre d'ecoute) : un trou, la valeur n'est pas repetee");
    display_traces_sample(&ts, 1, 8, DISPLAY_RSSI_NONE);
    CHECK(ts.t[1].dbm[3] != DISPLAY_RSSI_NONE, "un vrai -128 dBm ne passe pas pour un trou");
    CHECK(display_trace_has_samples(&ts, 1) && !display_trace_has_samples(&ts, 0), "chaque courbe a ses echantillons");
    CHECK(ts.t[0].dbm[0] == DISPLAY_RSSI_NONE, "l'echantillon d'une radio ne va pas sur l'autre courbe");
    for (int i = 0; i < 96; i++) display_traces_sample(&ts, 1, 100 + (uint32_t)i, -90);
    CHECK(ts.t[1].head == 4 && !display_trace_has_samples(&ts, 0), "l'anneau fait le tour : la plus ancienne case est reprise");
    CHECK(display_rssi_y(DISPLAY_RSSI_FLOOR_DBM, 10, 40) == 40 && display_rssi_y(DISPLAY_RSSI_CEIL_DBM, 10, 40) == 10,
          "echelle : le plancher en bas, le plafond en haut");
    CHECK(display_rssi_y(-200, 10, 40) == 40 && display_rssi_y(0, 10, 40) == 10, "hors de l'echelle : ramene au bord, jamais hors de la courbe");
    CHECK(display_rssi_y((DISPLAY_RSSI_FLOOR_DBM + DISPLAY_RSSI_CEIL_DBM) / 2, 10, 40) == 25, "le milieu de l'echelle au milieu");

    /* ══ Ecran de la radio en direct ══ */
    display_state_t rs = connected();
    display_scene_t sc;
    display_traces_init(&ts, BOARD_RADIOS, BOARD_RADIO_COUNT, 96);
    CHECK(display_scene_build(&rs, &ts, DISPLAY_SCREEN_RADIO, T_CMD, 100, 96, 96, &sc) == 0, "ecran de la radio construit sur 96 x 96");
    CHECK(!strcmp(sc.text.text[0], "ISNO  RADIO LIVE") && cell_color(&sc.text, 0, 0) == DISPLAY_COLOR_VALUE
          && cell_color(&sc.text, 0, 6) == DISPLAY_COLOR_LABEL, "en-tete : ISNO en blanc, RADIO LIVE (nom de la vue) en gris");
    int l433 = row_of(&sc.text, "433 SANS ECOUTE"), l868 = row_of(&sc.text, "868 SANS ECOUTE");
    CHECK(l433 > 0 && l868 > l433, "radio pas a l'ecoute : le dire, 433 au-dessus de 868");
    CHECK(cell_color(&sc.text, l433, 0) == DISPLAY_COLOR_TRACE_0 && cell_color(&sc.text, l433, 4) == DISPLAY_COLOR_LABEL,
          "la bande dans sa couleur, « sans ecoute » en gris");
    CHECK(!strcmp(sc.text.text[ROWS - 2], "AUCUNE TRAME") && sc.text.color[ROWS - 2] == DISPLAY_COLOR_LABEL,
          "aucune trame recue : le dire, sans aucun volet appris");
    /* Une telecommande sur la 868, au milieu de l'historique, du bruit ailleurs */
    for (int i = 0; i < 96; i++) {
        display_traces_sample(&ts, 0, 1 + (uint32_t)i, -100);
        display_traces_sample(&ts, 1, 1 + (uint32_t)i, i == 95 ? -40 : -100);
    }
    rs.frame.has = true; rs.frame.radio = RADIO_433; rs.frame.proto = DISPLAY_PROTO_KEELOQ;
    strcpy(rs.frame.name, "Salon"); rs.frame.action = DISPLAY_ACTION_OPEN; rs.frame.rssi_dbm = -62;
    display_scene_build(&rs, &ts, DISPLAY_SCREEN_RADIO, T_CMD, 100, 96, 96, &sc);
    CHECK(l433 > 0 && l868 > 0 && !strcmp(sc.text.text[l433], "433") && !strcmp(sc.text.text[l868], "868"), "radio a l'ecoute : son etiquette seule");
    CHECK(!strcmp(sc.text.text[ROWS - 2], "433 SALON") && sc.text.color[ROWS - 2] == DISPLAY_COLOR_TRACE_0,
          "derniere trame d'une telecommande associee : sa bande et le NOM du volet, dans la couleur de la radio");
    CHECK(!strncmp(sc.text.text[ROWS - 1], "MONTEE", 6) && !strcmp(sc.text.text[ROWS - 1] + COLS - 6, "-62dBm"),
          "derniere trame : le bouton reconnu, et le niveau cale a droite");
    strcpy(rs.frame.name, "Chambre parents");
    display_scene_build(&rs, &ts, DISPLAY_SCREEN_RADIO, T_CMD, 100, 96, 96, &sc);
    CHECK(!strcmp(sc.text.text[ROWS - 2], "433 CHAMBRE PA" DISPLAY_ELLIPSIS) && sc.text.color[ROWS - 2] == DISPLAY_COLOR_TRACE_0,
          "nom de volet trop long en bas de la radio : coupe avec .., pas tranche net ni ~");
    CHECK(!strncmp(sc.text.text[ROWS - 1], "MONTEE", 6), "et l'action reconnue dessous");
    rs.frame.name[0] = 0; rs.frame.radio = RADIO_868; rs.frame.action = DISPLAY_ACTION_NONE; rs.frame.button = 0x2;
    display_scene_build(&rs, &ts, DISPLAY_SCREEN_RADIO, T_CMD, 100, 96, 96, &sc);
    CHECK(!strcmp(sc.text.text[ROWS - 2], "868 KEELOQ") && sc.text.color[ROWS - 2] == DISPLAY_COLOR_TRACE_1,
          "aucun volet associe a la telecommande : le protocole reconnu");
    CHECK(!strncmp(sc.text.text[ROWS - 1], "BTN 0x2", 7), "bouton qu'aucun volet ne connait : son code");
    /* Trames de la radio 433 (Somfy RTS, CAME), sans volet associe : le protocole reconnu, en orange */
    rs.frame.radio = RADIO_433; rs.frame.proto = DISPLAY_PROTO_SOMFY_RTS; rs.frame.action = DISPLAY_ACTION_OPEN;
    display_scene_build(&rs, &ts, DISPLAY_SCREEN_RADIO, T_CMD, 100, 96, 96, &sc);
    CHECK(!strcmp(sc.text.text[ROWS - 2], "433 SOMFY RTS") && sc.text.color[ROWS - 2] == DISPLAY_COLOR_TRACE_0
          && !strncmp(sc.text.text[ROWS - 1], "MONTEE", 6), "trame Somfy RTS : 433 SOMFY RTS, et la commande");
    rs.frame.proto = DISPLAY_PROTO_CAME_TOP432; rs.frame.action = DISPLAY_ACTION_NONE; rs.frame.button = 0x1;
    display_scene_build(&rs, &ts, DISPLAY_SCREEN_RADIO, T_CMD, 100, 96, 96, &sc);
    CHECK(!strcmp(sc.text.text[ROWS - 2], "433 CAME") && !strncmp(sc.text.text[ROWS - 1], "BTN 0x1", 7),
          "code fixe CAME : 433 CAME, et le bouton");
    rs.frame.radio = RADIO_868; rs.frame.proto = DISPLAY_PROTO_KEELOQ; rs.frame.button = 0x2;
    /* Les pixels de la courbe 868 : la derniere colonne monte, la premiere reste au plancher */
    uint16_t c868 = display_color_rgb565(DISPLAY_COLOR_TRACE_1), c433 = display_color_rgb565(DISPLAY_COLOR_TRACE_0);
    int top868 = (l868 + 1) * DISPLAY_CELL_H, bot868 = ROWS * DISPLAY_CELL_H - 2 * DISPLAY_CELL_H - 1;
    int y_noise = display_rssi_y(-100, top868, bot868 - 2), y_peak = display_rssi_y(-40, top868, bot868 - 2);
    CHECK(pixel_at(&sc, 0, y_noise) == c868, "868 : le bruit de fond dessine dans sa couleur, a sa hauteur");
    CHECK(pixel_at(&sc, 95, y_peak) == c868 && pixel_at(&sc, 0, y_peak) != c868,
          "le plus recent a droite : la telecommande au bord droit, pas a gauche");
    CHECK(count_color(&sc, 94, 94, top868, bot868, c868) == 1, "un echantillon, un point par colonne quand le niveau ne bouge pas");
    CHECK(count_color(&sc, 95, 95, top868, bot868, c868) == y_noise - y_peak + 1, "trait continu entre deux colonnes : la montee est dessinee");
    CHECK(count_color(&sc, 0, 95, top868, bot868, c433) == 0 && count_color(&sc, 0, 95, 0, l868 * DISPLAY_CELL_H - 1, c868) == 0,
          "chaque courbe reste dans sa zone et sa couleur");
    for (int i = 0; i < 10; i++) display_traces_sample(&ts, 1, 500, -100);   /* plus de nouvelle fenetre */
    display_scene_build(&rs, &ts, DISPLAY_SCREEN_RADIO, T_CMD, 100, 96, 96, &sc);
    /* colonnes : ..., 85 la telecommande, 86 la derniere fenetre, 87 a 95 sans fenetre nouvelle */
    CHECK(count_color(&sc, 86, 86, top868, bot868, c868) > 0 && count_color(&sc, 87, 95, top868, bot868, c868) == 0,
          "plus d'echantillon : un trou a droite, pas un niveau invente");

    /* ══ Ecran du volet ══ */
    display_state_t vs = connected();
    vs.has_cmd = true; strcpy(vs.cmd_name, "Salon"); vs.action = DISPLAY_ACTION_OPEN;
    vs.shutter.radio = RADIO_868; vs.shutter.closed_pct = 60; vs.shutter.move = DISPLAY_MOVE_OPENING;
    CHECK(display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc) == 0, "ecran du volet construit");
    CHECK(!strncmp(sc.text.text[0], "SALON", 5) && !strcmp(sc.text.text[0] + COLS - 3, "868")
          && cell_color(&sc.text, 0, 0) == DISPLAY_COLOR_VALUE && cell_color(&sc.text, 0, COLS - 1) == DISPLAY_COLOR_TRACE_1,
          "le nom du volet, et la bande de son emission dans la couleur de sa radio");
    CHECK(strstr(sc.text.text[ROWS - 1], "40% OUVERT") && sc.text.color[ROWS - 1] == DISPLAY_COLOR_OK, "60 % de fermeture : 40% OUVERT");
    uint16_t slat = display_color_rgb565(DISPLAY_COLOR_SLAT), glass = display_color_rgb565(DISPLAY_COLOR_GLASS);
    uint16_t green = display_color_rgb565(DISPLAY_COLOR_OK);
    int wl = 96 * 3 / 16 + 1, wr = 96 - 1 - 96 * 3 / 16 - 1, wt = 2 * DISPLAY_CELL_H + 1, wb = (ROWS - 2) * DISPLAY_CELL_H - 2;
    int inner = wb - wt + 1, cover = (60 * inner + 50) / 100;
    CHECK(pixel_at(&sc, 48, wt) == slat && pixel_at(&sc, 48, wb) == glass, "les lames en haut de la fenetre, la vitre en bas");
    /* Les lames ont un joint couleur de vitre : on cherche la plus basse, qui doit tomber dans le
     * dernier pas de lames (4 points) au-dessus de la hauteur couverte, la vitre seule en dessous. */
    int lowest = -1;
    for (int y = wt; y <= wb; y++) if (pixel_at(&sc, 48, y) == slat) lowest = y;
    CHECK(lowest >= wt + cover - 4 && lowest < wt + cover, "la hauteur des lames suit la position (60 % de la fenetre)");
    /* Lisibilite sur une dalle qui surexpose (photo de la Super, 2026-12-21) : lames blanches pleines,
     * un lisere sombre d'un point entre deux, ciel bien plus sombre que les lames, cadre clair. */
    uint16_t gap = display_color_rgb565(DISPLAY_COLOR_SLAT_GAP), frame = display_color_rgb565(DISPLAY_COLOR_FRAME);
    int gaps = 0, double_gap = 0, slat_run = 0, longest = 0;
    for (int y = wt; y < wt + cover; y++) {
        uint16_t c = pixel_at(&sc, 48, y);
        if (c == gap) { gaps++; double_gap |= y > wt && pixel_at(&sc, 48, y - 1) == gap; slat_run = 0; }
        else if (c == slat) { if (++slat_run > longest) longest = slat_run; }
    }
    CHECK(gaps >= 2 && !double_gap && longest >= 2, "un lisere d'un point entre deux lames, des lames pleines");
    CHECK(gap != slat && gap != glass, "le lisere n'a ni la couleur des lames ni celle du ciel");
    #define LUMA(c) ((((c) >> 11) & 31) * 2 + (((c) >> 5) & 63) + ((c) & 31) * 2)   /* sur 0..187 */
    CHECK(LUMA(slat) - LUMA(glass) >= 140 && LUMA(frame) - LUMA(glass) >= 100,
          "lames et cadre bien plus clairs que le ciel : ils ne se confondent pas");
    CHECK(LUMA(glass) < LUMA(0x19CD) && (glass & 31) > 0 && (glass >> 5) == 0, "ciel bleu fonce, plus sombre que l'ancien bleu nuit");
    CHECK(pixel_at(&sc, wl - 1, (wt + wb) / 2) == frame, "cadre de la fenetre en gris clair");
    CHECK(count_color(&sc, wr + 2, 95, wt, wb, green) > 0, "en mouvement : la fleche");
    int arrow_top = -1, arrow_bot = -1;
    for (int y = wt; y <= wb; y++) if (count_color(&sc, wr + 2, 95, y, y, green)) { if (arrow_top < 0) arrow_top = y; arrow_bot = y; }
    CHECK(arrow_top >= 0 && count_color(&sc, wr + 2, 95, arrow_top, arrow_top, green) < count_color(&sc, wr + 2, 95, arrow_bot, arrow_bot, green),
          "le volet s'ouvre : la fleche pointe vers le haut");
    vs.shutter.move = DISPLAY_MOVE_CLOSING;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(count_color(&sc, wr + 2, 95, arrow_top, arrow_top, green) > count_color(&sc, wr + 2, 95, arrow_bot, arrow_bot, green),
          "le volet se ferme : la fleche pointe vers le bas");
    vs.shutter.move = DISPLAY_MOVE_STILL; vs.shutter.closed_pct = 0;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(count_color(&sc, wr + 2, 95, wt, wb, green) == 0, "a l'arret : pas de fleche");
    /* Un ordre « up » sur un volet suivi ferme (fermeture 100, comme /api/status) : la vue part de FERME,
     * fleche vers le haut, puis l'ouverture suit la position suivie (cas reel de la Super, 2026-12-21) */
    vs.shutter.closed_pct = 100; vs.shutter.move = DISPLAY_MOVE_OPENING;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(strstr(sc.text.text[ROWS - 1], "FERME") && count_color(&sc, wr + 2, 95, wt, wb, green) > 0,
          "volet suivi ferme qui monte : FERME et la fleche, pas une ouverture inventee");
    vs.shutter.closed_pct = 92;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(strstr(sc.text.text[ROWS - 1], "8% OUVERT") != NULL, "1,5 s de montee sur 19 s : 8% OUVERT (la capture monte-1)");
    vs.shutter.move = DISPLAY_MOVE_STILL; vs.shutter.closed_pct = 0;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(count_color(&sc, wl, wr, wt, wb, slat) == 0 && strstr(sc.text.text[ROWS - 1], "100% OUVERT"), "ouvert : aucune lame, 100% OUVERT");
    vs.shutter.closed_pct = 100;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(pixel_at(&sc, 48, wb - 1) == slat || pixel_at(&sc, 48, wb) == slat, "ferme : les lames jusqu'en bas");
    CHECK(strstr(sc.text.text[ROWS - 1], "FERME") != NULL, "ferme : FERME");
    vs.shutter.closed_pct = -1; vs.action = DISPLAY_ACTION_CLOSE;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(count_color(&sc, wl, wr, wt, wb, slat) == 0 && strstr(sc.text.text[ROWS - 1], "DESCENTE"),
          "centrale ou zone (pas de position) : pas de lames inventees, l'ordre envoye");
    vs.shutter.radio = -1;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(!strcmp(sc.text.text[0], "SALON"), "radio de l'emission inconnue : pas de bande inventee");
    /* Origine du mouvement : fleche juste avant la bande, vers la droite pour une emission par la
     * carte (« -> 868 »), vers la gauche pour une telecommande captee (« <- 868 ») */
    strcpy(vs.cmd_name, "Salon"); vs.shutter.radio = RADIO_868;
    uint16_t ctx = display_color_rgb565(DISPLAY_COLOR_ORIGIN_TX), crx = display_color_rgb565(DISPLAY_COLOR_ORIGIN_RX);
    int ax = (COLS - 4) * DISPLAY_CELL_W, mid = FONT5X7_H / 2;   /* la cellule devant « 868 » */
    vs.shutter.origin = DISPLAY_ORIGIN_TX;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(!strcmp(sc.text.text[0] + COLS - 4, " 868") && sc.text.text[0][COLS - 5] == ' ', "une cellule libre devant la bande, pour la fleche");
    CHECK(count_color(&sc, ax, ax + 5, 0, DISPLAY_CELL_H - 1, ctx) > 0 && count_color(&sc, 0, 95, 0, DISPLAY_CELL_H - 1, crx) == 0,
          "ordre de la carte : la fleche d'emission, pas celle de reception");
    CHECK(pixel_at(&sc, ax + 3, mid - 1) == ctx && pixel_at(&sc, ax + 3, mid + 1) == ctx && pixel_at(&sc, ax + 1, mid - 1) != ctx,
          "emission : la pointe a droite, vers la bande (ca part)");
    vs.shutter.origin = DISPLAY_ORIGIN_RX;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(count_color(&sc, ax, ax + 5, 0, DISPLAY_CELL_H - 1, crx) > 0 && count_color(&sc, 0, 95, 0, DISPLAY_CELL_H - 1, ctx) == 0,
          "telecommande captee : la fleche de reception, pas celle d'emission");
    CHECK(pixel_at(&sc, ax + 1, mid - 1) == crx && pixel_at(&sc, ax + 1, mid + 1) == crx && pixel_at(&sc, ax + 3, mid - 1) != crx,
          "reception : la pointe a gauche (ca arrive)");
    CHECK(count_color(&sc, 0, ax - 1, 0, DISPLAY_CELL_H - 1, crx) == 0, "la fleche reste dans sa cellule, le nom n'est pas recouvert");
    vs.shutter.origin = DISPLAY_ORIGIN_NONE;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(count_color(&sc, 0, 95, 0, DISPLAY_CELL_H - 1, ctx) + count_color(&sc, 0, 95, 0, DISPLAY_CELL_H - 1, crx) == 0,
          "origine inconnue : pas de fleche inventee");
    CHECK(display_color_rgb565(DISPLAY_COLOR_ORIGIN_TX) != display_color_rgb565(DISPLAY_COLOR_ORIGIN_RX)
          && ctx != display_color_rgb565(DISPLAY_COLOR_OK) && crx != display_color_rgb565(DISPLAY_COLOR_OK),
          "fleches d'origine distinctes entre elles et de la fleche verte du mouvement");
    /* Nom trop long : coupe avec ".." (la police n'a pas « … »), la place se deduit de la bande a droite */
    strcpy(vs.cmd_name, "Chambre parents"); vs.shutter.radio = RADIO_868;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(!strncmp(sc.text.text[0], "CHAMBRE PA" DISPLAY_ELLIPSIS " ", 13) && !strcmp(sc.text.text[0] + COLS - 3, "868"),
          "nom trop long a cote de la bande : CHAMBRE PA.. 868, coupe proprement");
    vs.shutter.radio = -1;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(!strcmp(sc.text.text[0], "CHAMBRE PARENTS"), "sans bande a droite, toute la largeur : le nom entier");
    strcpy(vs.cmd_name, "Bureau du fond a gauche"); vs.shutter.radio = RADIO_868;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(!strncmp(sc.text.text[0], "BUREAU DU" DISPLAY_ELLIPSIS " ", 12), "coupe sur une espace : pas d'espace avant la marque");
    strcpy(vs.cmd_name, "Salle de bain du haut");
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(!strncmp(sc.text.text[0], "SALLE DE B" DISPLAY_ELLIPSIS " ", 13), "la marque suit la derniere lettre gardee");
    /* Avec la fleche d'origine, une cellule de moins pour le nom : toujours coupe proprement */
    strcpy(vs.cmd_name, "Chambre parents"); vs.shutter.origin = DISPLAY_ORIGIN_RX;
    display_scene_build(&vs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
    CHECK(!strcmp(sc.text.text[0], "CHAMBRE P" DISPLAY_ELLIPSIS "  868"), "nom, fleche et bande : CHAMBRE P.. <- 868");
    strcpy(vs.cmd_name, "Salon");

    /* ══ Ecran du reseau : le texte d'avant, inchange ══ */
    display_state_t ns = connected();
    CHECK(display_scene_build(&ns, &ts, DISPLAY_SCREEN_NETWORK, T_CMD, 100, 96, 96, &sc) == 0, "ecran du reseau construit");
    display_view_build(&ns, T_CMD, 100, COLS, ROWS, &v);
    CHECK(display_view_equal(&sc.text, &v), "l'ecran du reseau est la vue texte eprouvee plus haut");
    CHECK(count_color(&sc, 0, 95, 0, 95, display_color_rgb565(DISPLAY_COLOR_RULE)) == 0, "ecran du reseau : texte seul, aucun trait");
    CHECK(display_scene_build(&ns, &ts, DISPLAY_SCREEN_RADIO, T_CMD, 100, 96, DISPLAY_ROWS_NEEDED * DISPLAY_CELL_H - 1, &sc) == -1,
          "ecran trop bas pour la radio : refuse");
    display_scene_build(&ns, &ts, DISPLAY_SCREEN_RADIO, T_CMD, 100, 96, 96, &sc);
    memset(band, 0xAA, sizeof band);
    display_render_band(&sc, ROWS, band);
    any = 0; for (size_t i = 0; i < sizeof band; i++) any |= band[i];
    CHECK(!any, "bande hors de l'ecran : noire, sans deborder");


    /* ══ Copie d'ecran : le PNG de la vue rendue, point par point ══ */
    {
        /* L'image que display.c envoie au SSD1351 : les bandes de display_render_band, bout a bout */
        static uint8_t fb[96 * 96 * 2];
        display_state_t cs = connected();
        cs.has_cmd = true; strcpy(cs.cmd_name, "Salon"); cs.shutter.radio = RADIO_868;
        cs.shutter.closed_pct = 60; cs.shutter.move = DISPLAY_MOVE_OPENING; cs.shutter.origin = DISPLAY_ORIGIN_TX;
        display_scene_build(&cs, &ts, DISPLAY_SCREEN_SHUTTER, T_CMD, 100, 96, 96, &sc);
        for (int bnd = 0; bnd < ROWS; bnd++) display_render_band(&sc, bnd, fb + (size_t)bnd * 96 * DISPLAY_CELL_H * 2);
        const int SC = 6;
        static uint8_t png[2 * 1024 * 1024], rgb[576 * 576 * 3], work[2048];
        membuf_t m = { png, 0, sizeof png, 0 };
        CHECK(display_png_encode(fb, 96, 96, SC, work, sizeof work, mem_write, &m) == 0, "copie d'ecran encodee");
        CHECK(m.len == display_png_size(96, 96, SC), "taille annoncee = taille ecrite (en-tete Content-Length juste)");
        CHECK(m.calls > 1 && m.calls <= (int)(m.len / sizeof work) + 1, "encodage en flux : par tampons de travail pleins, jamais l'image entiere");
        uint32_t pw = 0, ph = 0;
        CHECK(png_decode(png, m.len, &pw, &ph, rgb, sizeof rgb) == 0, "PNG valide : signature, CRC des blocs, zlib stored, Adler-32");
        CHECK(pw == (uint32_t)(96 * SC) && ph == (uint32_t)(96 * SC), "576 x 576 : agrandi six fois");
        int bad = 0, colored = 0;
        for (uint32_t y = 0; y < ph; y++)
            for (uint32_t x = 0; x < pw; x++) {
                const uint8_t *s565 = fb + ((size_t)(y / SC) * 96 + x / SC) * 2;
                uint16_t v = (uint16_t)(s565[0] << 8 | s565[1]);
                const uint8_t *q = rgb + ((size_t)y * pw + x) * 3;
                uint8_t r = (uint8_t)((v >> 11) << 3 | (v >> 11) >> 2), g = (uint8_t)(((v >> 5) & 63) << 2 | ((v >> 5) & 63) >> 4),
                        b = (uint8_t)((v & 31) << 3 | (v & 31) >> 2);
                bad += q[0] != r || q[1] != g || q[2] != b;
                colored += q[0] != q[2];
            }
        CHECK(bad == 0, "chaque point du PNG = le point du tampon envoye au SPI, au plus proche voisin");
        CHECK(colored > 0, "l'image comparee n'est pas uniforme (la comparaison voit les couleurs)");
        /* Ordre des octets : un point orange (rouge fort, bleu nul) le reste dans le PNG */
        uint8_t one[2] = { 0xFD, 0x00 }, opng[256]; membuf_t om = { opng, 0, sizeof opng, 0 }; uint8_t ow[64];
        display_png_encode(one, 1, 1, 1, ow, sizeof ow, mem_write, &om);
        uint8_t px[3]; uint32_t w1, h1;
        CHECK(png_decode(opng, om.len, &w1, &h1, px, sizeof px) == 0 && px[0] == 0xFF && px[1] == 0xA2 && px[2] == 0x00,
              "RGB565 0xFD00 (poids fort en tete) : orange FF A2 00, pas d'octets inverses");
        membuf_t full = { png, 0, 100, 0 };
        CHECK(display_png_encode(fb, 96, 96, SC, work, sizeof work, mem_write, &full) != 0, "un envoi refuse arrete l'encodage");
        CHECK(display_png_encode(fb, 96, 96, 0, work, sizeof work, mem_write, &m) == -1 && display_png_size(96, 96, 0) == 0,
              "agrandissement nul : refuse");
        CHECK(display_png_encode(fb, 96, 96, SC, work, DISPLAY_PNG_WORK_MIN - 1, mem_write, &m) == -1, "tampon de travail trop petit : refuse");
    }
    printf("\n%s (%d echec%s)\n", failures ? "ECHEC" : "OK", failures, failures > 1 ? "s" : "");
    return failures ? 1 : 0;
}
