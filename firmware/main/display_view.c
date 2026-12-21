/* Ce que montre l'ecran du mikroBUS : voir display_view.h. Pur, eprouve sur le poste
 * (firmware/test/display). */
#include "display_view.h"

#include <stdio.h>
#include <string.h>

#include "font5x7.h"
#include "shutter_cmd.h"

/* Largeur minimale : une adresse IP entiere (15 caracteres) et un intitule. */
#define DISPLAY_COLS_NEEDED 16

/* RGB565. Vert, blanc et gris ne changent pas si l'ecran inverse le rouge et le bleu ; l'orange, le
 * cyan et le bleu de la vitre, si : leur ordre est celui que la dalle a montre juste le 2026-12-21
 * (jaune orange de DISPLAY_COLOR_WARN), a reverifier a l'oeil sur une autre dalle. */
static const uint16_t COLOR_RGB565[DISPLAY_COLOR_COUNT] = {
    [DISPLAY_COLOR_VALUE]   = 0xFFFF,   /* blanc */
    [DISPLAY_COLOR_LABEL]   = 0x8410,   /* gris */
    [DISPLAY_COLOR_OK]      = 0x07E0,   /* vert */
    [DISPLAY_COLOR_WARN]    = 0xFE00,   /* jaune orange */
    [DISPLAY_COLOR_TRACE_0] = 0xFD00,   /* orange */
    [DISPLAY_COLOR_TRACE_1] = 0x05FF,   /* cyan */
    [DISPLAY_COLOR_TRACE_2] = 0xF81F,   /* magenta */
    [DISPLAY_COLOR_RULE]    = 0x2104,   /* gris tres sombre */
    /* Fenetre du volet : la photo de la Super (2026-12-21) confondait un ciel bleu clair et des lames
     * gris clair, l'OLED surexpose. D'ou un ciel tres sombre, des lames blanches pleines separees
     * par un lisere sombre, et un cadre clair qui detache la fenetre du fond noir. */
    [DISPLAY_COLOR_FRAME]    = 0xC618,  /* gris clair */
    [DISPLAY_COLOR_SLAT]     = 0xFFFF,  /* blanc */
    [DISPLAY_COLOR_SLAT_GAP] = 0x2104,  /* gris tres sombre : le lisere entre deux lames */
    [DISPLAY_COLOR_ORIGIN_TX] = 0xFFE0, /* jaune : la carte emet */
    [DISPLAY_COLOR_ORIGIN_RX] = 0xFC1F, /* rose : la carte recoit */
    [DISPLAY_COLOR_GLASS]    = 0x0010,  /* bleu marine (R 0, V 0, B 16 sur 31), plus sombre que l'ancien bleu nuit 0x19CD */
};

/* Couleur de la courbe de rang r (de la plus basse frequence a la plus haute). */
static const uint8_t TRACE_COLOR[DISPLAY_TRACES_MAX] = {
    DISPLAY_COLOR_TRACE_0, DISPLAY_COLOR_TRACE_1, DISPLAY_COLOR_TRACE_2,
};

uint16_t display_color_rgb565(display_color_t c) {
    return (unsigned)c < DISPLAY_COLOR_COUNT ? COLOR_RGB565[c] : COLOR_RGB565[DISPLAY_COLOR_VALUE];
}

static const struct { const char *cmd; display_action_t action; } CMD_ACTION[] = {
    { SH_CMD_UP,   DISPLAY_ACTION_OPEN },
    { SH_CMD_DOWN, DISPLAY_ACTION_CLOSE },
    { SH_CMD_STOP, DISPLAY_ACTION_STOP },
    { SH_CMD_POS,  DISPLAY_ACTION_POSITION },
};

display_action_t display_action_from_cmd(const char *cmd) {
    if (!cmd) return DISPLAY_ACTION_NONE;
    for (size_t i = 0; i < sizeof CMD_ACTION / sizeof CMD_ACTION[0]; i++)
        if (!strcmp(cmd, CMD_ACTION[i].cmd)) return CMD_ACTION[i].action;
    return DISPLAY_ACTION_NONE;
}

display_power_t display_power(uint32_t now_ms, uint32_t last_activity_ms) {
    uint32_t idle = now_ms - last_activity_ms;   /* juste aussi apres le tour des 32 bits */
    if (idle < DISPLAY_DIM_AFTER_MS) return DISPLAY_POWER_ON;
    if (idle < DISPLAY_OFF_AFTER_MS) return DISPLAY_POWER_DIM;
    return DISPLAY_POWER_OFF;
}

/* Lettres de U+00C0 a U+00FF ramenees a l'ASCII ('?' : pas d'equivalent d'une lettre). */
static const char LATIN1_BASE[] =
    "AAAAAAACEEEEIIII" "DNOOOOOxOUUUUYTs"
    "aaaaaaaceeeeiiii" "dnooooo/ouuuuyty";

void display_ascii(const char *utf8, char *out, size_t cap) {
    if (!out || !cap) return;
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)(utf8 ? utf8 : "");
    while (*p && n + 1 < cap) {
        uint32_t cp; int len;
        if (*p < 0x80) { cp = *p; len = 1; }
        else if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) { cp = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu); len = 2; }
        else if ((*p & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) { cp = 0xFFFD; len = 3; }
        else if ((*p & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) { cp = 0xFFFD; len = 4; }
        else { cp = 0xFFFD; len = 1; }   /* octet isole : un caractere inconnu, sans lire plus loin */
        p += len;
        if (cp >= FONT5X7_FIRST && cp <= FONT5X7_LAST) { out[n++] = (char)cp; continue; }
        if (cp == 0x152 || cp == 0x153) {   /* Œ œ : deux lettres, s'il y a la place */
            if (n + 2 >= cap) break;
            out[n++] = cp == 0x152 ? 'O' : 'o'; out[n++] = cp == 0x152 ? 'E' : 'e';
            continue;
        }
        out[n++] = (cp >= 0xC0 && cp <= 0xFF) ? LATIN1_BASE[cp - 0xC0] : '?';
    }
    out[n] = 0;
}

/* Ecrit text (deja en ASCII) sur au plus `lines` lignes de v a partir de `row`, coupe a la largeur.
 * S'il depasse, le dernier caractere visible devient '~' : le lecteur sait qu'il en manque. Rend la
 * ligne suivante. */
static int put_wrapped(display_view_t *v, int row, int lines, const char *text, display_color_t color) {
    size_t len = strlen(text), at = 0;
    for (int i = 0; i < lines && row < v->rows; i++, row++) {
        size_t take = len - at < (size_t)v->cols ? len - at : (size_t)v->cols;
        memcpy(v->text[row], text + at, take);
        v->text[row][take] = 0;
        v->color[row] = (uint8_t)color;
        at += take;
        if (at >= len) return row + 1;
    }
    if (at < len && row > 0) v->text[row - 1][v->cols - 1] = '~';
    return row;
}

static int put_line(display_view_t *v, int row, const char *text, display_color_t color) {
    return put_wrapped(v, row, 1, text, color);
}

static const char *net_title(display_net_t net) {
    switch (net) {
    case DISPLAY_NET_CONNECTED: return "Wi-Fi connecte";
    case DISPLAY_NET_SEARCHING: return "Wi-Fi: recherche";
    case DISPLAY_NET_FALLBACK:  return "Wi-Fi perdu";
    case DISPLAY_NET_SETUP:     break;
    }
    return "Wi-Fi a regler";
}

static void action_text(const display_state_t *s, char *out, size_t cap) {
    switch (s->action) {
    case DISPLAY_ACTION_OPEN:  snprintf(out, cap, "Ouvrir"); return;
    case DISPLAY_ACTION_CLOSE: snprintf(out, cap, "Fermer"); return;
    case DISPLAY_ACTION_STOP:  snprintf(out, cap, "Stop"); return;
    case DISPLAY_ACTION_POSITION: {
        int closed = s->value < 0 ? 0 : s->value > 100 ? 100 : s->value;
        snprintf(out, cap, "Ferme a %d%%", closed);
        return;
    }
    case DISPLAY_ACTION_NONE: break;
    }
    out[0] = 0;
}

static void when_text(const display_state_t *s, time_t now, uint32_t uptime_s, char *out, size_t cap) {
    if (s->cmd_time >= DISPLAY_CLOCK_VALID_EPOCH && now >= DISPLAY_CLOCK_VALID_EPOCH) {
        struct tm t;
        localtime_r(&s->cmd_time, &t);
        snprintf(out, cap, "a %02d:%02d", t.tm_hour, t.tm_min);
        return;
    }
    uint32_t ago = uptime_s >= s->cmd_uptime_s ? uptime_s - s->cmd_uptime_s : 0;
    if (ago < 60)        snprintf(out, cap, "a l'instant");
    else if (ago < 3600) snprintf(out, cap, "il y a %u min", (unsigned)(ago / 60));
    else                 snprintf(out, cap, "il y a %u h", (unsigned)(ago / 3600));
}

int display_view_build(const display_state_t *s, time_t now, uint32_t uptime_s, int cols, int rows,
                       display_view_t *out) {
    if (!s || !out || cols < DISPLAY_COLS_NEEDED || rows < DISPLAY_ROWS_NEEDED
        || cols > DISPLAY_COLS_MAX || rows > DISPLAY_ROWS_MAX) return -1;
    memset(out, 0, sizeof *out);
    out->cols = cols; out->rows = rows;
    char buf[DISPLAY_COLS_MAX * 2 + 8];

    /* Le reseau, et l'adresse a taper dans le navigateur (un telephone Android ne resout pas
     * toujours les noms .local) */
    int row = put_line(out, 0, net_title(s->net), s->net == DISPLAY_NET_CONNECTED ? DISPLAY_COLOR_OK : DISPLAY_COLOR_WARN);
    bool has_ip = s->ip[0] != 0;   /* vide : pas d'adresse (display.c ne remplit que la vraie) */
    display_ascii(s->ip, buf, sizeof buf);
    row = put_line(out, row, has_ip ? buf : "pas d'adresse", has_ip ? DISPLAY_COLOR_VALUE : DISPLAY_COLOR_LABEL);
    row++;
    /* Le nom .local n'est annonce que sur le reseau de la maison (mDNS, main.c) */
    if (s->net == DISPLAY_NET_CONNECTED && s->host[0]) {
        char host[DISPLAY_HOST_LEN];
        display_ascii(s->host, host, sizeof host);
        snprintf(buf, sizeof buf, "%s.local", host);
        put_wrapped(out, row, 2, buf, DISPLAY_COLOR_VALUE);
    }
    row += 3;

    /* Le dernier ordre de volet envoye */
    row = put_line(out, row, "Dernier ordre", DISPLAY_COLOR_LABEL);
    if (!s->has_cmd) {
        put_line(out, row, "aucun", DISPLAY_COLOR_LABEL);
        return out->rows;
    }
    display_ascii(s->cmd_name, buf, sizeof buf);
    put_wrapped(out, row, 2, buf, DISPLAY_COLOR_VALUE);
    row += 2;
    action_text(s, buf, sizeof buf);
    row = put_line(out, row, buf, DISPLAY_COLOR_VALUE);
    when_text(s, now, uptime_s, buf, sizeof buf);
    put_line(out, row, buf, DISPLAY_COLOR_LABEL);
    return out->rows;
}

bool display_view_equal(const display_view_t *a, const display_view_t *b) {
    return a->cols == b->cols && a->rows == b->rows
        && !memcmp(a->text, b->text, sizeof a->text) && !memcmp(a->color, b->color, sizeof a->color)
        && !memcmp(a->color_right, b->color_right, sizeof a->color_right) && !memcmp(a->split, b->split, sizeof a->split);
}

/* Un point de la bande (x, ligne yr de la bande), en RGB565 octet de poids fort en tete. */
static void put_px(uint8_t *buf, int width, int x, int yr, uint16_t c) {
    uint8_t *px = buf + ((size_t)yr * (size_t)width + (size_t)x) * 2;
    px[0] = (uint8_t)(c >> 8); px[1] = (uint8_t)c;
}

/* Le texte de la ligne `row` de la vue, par-dessus ce que la bande porte deja (seuls les points des
 * lettres sont ecrits : le fond dessine reste). */
static void text_overlay(const display_view_t *v, int row, int width, uint8_t *buf) {
    if (!v || row < 0 || row >= v->rows) return;
    uint16_t left = display_color_rgb565((display_color_t)v->color[row]);
    uint16_t right = display_color_rgb565((display_color_t)v->color_right[row]);
    int split = v->split[row];
    const char *t = v->text[row];
    for (int i = 0; t[i] && (i + 1) * DISPLAY_CELL_W <= width; i++) {
        unsigned ch = (unsigned char)t[i];
        if (ch < FONT5X7_FIRST || ch > FONT5X7_LAST) ch = '?';
        const uint8_t *g = FONT5X7[ch - FONT5X7_FIRST];
        uint16_t c = (split > 0 && i >= split) ? right : left;
        for (int x = 0; x < FONT5X7_W; x++)
            for (int y = 0; y < FONT5X7_H; y++)
                if (g[x] & (1u << y)) put_px(buf, width, i * DISPLAY_CELL_W + x, y, c);
    }
}

void display_render_row(const display_view_t *v, int row, int width, uint8_t *buf) {
    memset(buf, 0, (size_t)width * DISPLAY_CELL_H * 2);
    text_overlay(v, row, width, buf);
}

/* ══ Choix de l'ecran ══ */

display_screen_t display_pick_screen(const display_pick_t *p) {
    /* Un ordre prend la main partout, meme hors du reseau de la maison : le point d'acces pilote
     * aussi les volets. Les soustractions restent justes apres le tour des 32 bits. */
    if (p->has_cmd && (p->moving || p->now_ms - p->shutter_ms < DISPLAY_SHUTTER_HOLD_MS))
        return DISPLAY_SCREEN_SHUTTER;
    if (p->net != DISPLAY_NET_CONNECTED || p->now_ms - p->net_change_ms < DISPLAY_NET_HOLD_MS)
        return DISPLAY_SCREEN_NETWORK;
    return DISPLAY_SCREEN_RADIO;
}

display_move_t display_move_from_dir(int dir) {
    return dir > 0 ? DISPLAY_MOVE_OPENING : dir < 0 ? DISPLAY_MOVE_CLOSING : DISPLAY_MOVE_STILL;
}

/* ══ Courbes ══ */

int display_traces_init(display_traces_t *ts, const display_radio_decl_t *radios, int n, int len) {
    if (!ts || !radios || n < 1 || n > DISPLAY_TRACES_MAX || len < 2 || len > DISPLAY_TRACE_LEN_MAX) return -1;
    memset(ts, 0, sizeof *ts);
    ts->n = n; ts->len = len;
    /* Ordre des frequences : un tri par insertion de n <= DISPLAY_TRACES_MAX index, stable (deux
     * radios de meme bande gardent l'ordre de la declaration). */
    int order[DISPLAY_TRACES_MAX];
    for (int i = 0; i < n; i++) {
        int j = i;
        while (j > 0 && radios[order[j - 1]].low_khz > radios[i].low_khz) { order[j] = order[j - 1]; j--; }
        order[j] = i;
    }
    for (int r = 0; r < n; r++) {
        const display_radio_decl_t *d = &radios[order[r]];
        display_trace_t *t = &ts->t[r];
        if (d->band && d->band[0]) display_ascii(d->band, t->band, sizeof t->band);
        else snprintf(t->band, sizeof t->band, "%u", (unsigned)((d->low_khz / 2 + d->high_khz / 2) / 1000));
        t->low_khz = d->low_khz;
        t->radio = (uint8_t)order[r];
        t->color = TRACE_COLOR[r];
        memset(t->dbm, DISPLAY_RSSI_NONE, sizeof t->dbm);
    }
    return n;
}

void display_traces_sample(display_traces_t *ts, int rank, uint32_t seq, int8_t dbm) {
    if (!ts || rank < 0 || rank >= ts->n) return;
    display_trace_t *t = &ts->t[rank];
    bool fresh = seq != 0 && seq != t->last_seq;
    t->last_seq = seq;
    /* Un vrai -128 dBm ne se confond pas avec l'absence d'echantillon */
    t->dbm[t->head] = !fresh ? DISPLAY_RSSI_NONE : dbm == DISPLAY_RSSI_NONE ? (int8_t)(DISPLAY_RSSI_NONE + 1) : dbm;
    t->head = (uint16_t)((t->head + 1) % ts->len);
}

int display_traces_rank(const display_traces_t *ts, int radio) {
    if (!ts) return -1;
    for (int r = 0; r < ts->n; r++) if (ts->t[r].radio == radio) return r;
    return -1;
}

bool display_trace_has_samples(const display_traces_t *ts, int rank) {
    if (!ts || rank < 0 || rank >= ts->n) return false;
    for (int i = 0; i < ts->len; i++) if (ts->t[rank].dbm[i] != DISPLAY_RSSI_NONE) return true;
    return false;
}

int display_rssi_y(int dbm, int top, int bottom) {
    if (dbm < DISPLAY_RSSI_FLOOR_DBM) dbm = DISPLAY_RSSI_FLOOR_DBM;
    if (dbm > DISPLAY_RSSI_CEIL_DBM) dbm = DISPLAY_RSSI_CEIL_DBM;
    int span = DISPLAY_RSSI_CEIL_DBM - DISPLAY_RSSI_FLOOR_DBM;
    return bottom - ((dbm - DISPLAY_RSSI_FLOOR_DBM) * (bottom - top) + span / 2) / span;
}

/* ══ Mise en page des ecrans graphiques ══
 * Tout se deduit de la taille de l'ecran, en cellules de texte : rien n'est ecrit pour 96 x 96.
 *
 * Radio : ligne 0 l'en-tete, un filet dessous ; les courbes se partagent les lignes de
 * RADIO_FIRST_CHART_ROW a rows - 3 (une ligne d'etiquette, le reste pour la courbe) ; les deux
 * dernieres lignes, sur fond sombre, disent la derniere trame.
 *
 * Volet : ligne 0 le nom et la bande ; la fenetre de la ligne 2 a rows - 3, centree sur les
 * WINDOW_SPAN_16 seiziemes du milieu de la largeur ; la fleche a sa droite ; derniere ligne le
 * pourcentage. */
#define RADIO_FIRST_CHART_ROW  2
#define FOOTER_ROWS            2
#define FOOTER_PAD             2     /* points de fond sombre au-dessus du texte du pied de page */
#define CURVE_GAP              2     /* points laisses libres sous une courbe, avant la suivante */
#define WINDOW_SIDE_16         3     /* marge de chaque cote de la fenetre, en seiziemes de la largeur */
#define SLAT_PITCH             4     /* une lame = SLAT_PITCH - 1 points, puis un point de lisere */
#define ARROW_H                6     /* hauteur de la fleche, en points (sa demi-largeur la suit) */
#define ORIGIN_SHAFT           FONT5X7_W   /* longueur de la fleche d'origine : une lettre de large */
#define ORIGIN_MID             (FONT5X7_H / 2)   /* sa rangee, au milieu des lettres de la ligne */
#define HEADER_LEFT            "ISNO"
/* « RADIO LIVE » : nom de la vue choisi par le proprietaire du projet (maquette validee le
 * 2026-12-21), comme la marque « ISNO » a cote. Ce n'est pas un texte d'interface a traduire. */
#define HEADER_RIGHT           "RADIO LIVE"

static int rule_y(void) { return DISPLAY_CELL_H + DISPLAY_CELL_H / 4; }

/* Lignes de texte par courbe, pour n courbes sur un ecran de rows lignes. La courbe de rang r a son
 * etiquette a la ligne RADIO_FIRST_CHART_ROW + r * k. */
static int trace_rows(int rows, int n) {
    return n > 0 ? (rows - FOOTER_ROWS - RADIO_FIRST_CHART_ROW) / n : 0;
}

static void fill_span(uint8_t *buf, int width, int y0, int ya, int yb, int xa, int xb, uint16_t c) {
    /* [ya, yb] x [xa, xb] en coordonnees de l'ecran, coupe a la bande qui commence en y0 */
    if (ya < y0) ya = y0;
    if (yb > y0 + DISPLAY_CELL_H - 1) yb = y0 + DISPLAY_CELL_H - 1;
    if (xa < 0) xa = 0;
    if (xb > width - 1) xb = width - 1;
    for (int y = ya; y <= yb; y++) for (int x = xa; x <= xb; x++) put_px(buf, width, x, y - y0, c);
}

static int8_t trace_at(const display_traces_t *ts, const display_trace_t *t, int width, int x) {
    int skip = width - ts->len;   /* ecran plus large que la courbe : elle s'aligne a droite */
    if (x < skip) return DISPLAY_RSSI_NONE;
    return t->dbm[(t->head + x - skip) % ts->len];
}

static void draw_radio(const display_scene_t *sc, int y0, uint8_t *buf) {
    int w = sc->width;
    fill_span(buf, w, y0, rule_y(), rule_y(), 0, w - 1, display_color_rgb565(DISPLAY_COLOR_RULE));
    int footer = (sc->text.rows - FOOTER_ROWS) * DISPLAY_CELL_H - FOOTER_PAD;
    fill_span(buf, w, y0, footer, sc->height - 1, 0, w - 1, display_color_rgb565(DISPLAY_COLOR_RULE));
    const display_traces_t *ts = sc->traces;
    if (!ts) return;
    const int first = RADIO_FIRST_CHART_ROW, k = trace_rows(sc->text.rows, ts->n);
    if (k < 2) return;   /* pas la place d'une etiquette et d'une courbe */
    for (int r = 0; r < ts->n; r++) {
        const display_trace_t *t = &ts->t[r];
        int top = (first + r * k + 1) * DISPLAY_CELL_H;
        int bottom = (first + (r + 1) * k) * DISPLAY_CELL_H - 1 - CURVE_GAP;
        if (bottom < y0 || top > y0 + DISPLAY_CELL_H - 1) continue;   /* courbe hors de cette bande */
        uint16_t c = display_color_rgb565((display_color_t)t->color);
        for (int x = 0; x < w; x++) {
            int8_t v = trace_at(ts, t, w, x);
            if (v == DISPLAY_RSSI_NONE) continue;
            int y = display_rssi_y(v, top, bottom);
            int8_t pv = x > 0 ? trace_at(ts, t, w, x - 1) : DISPLAY_RSSI_NONE;
            int yp = pv == DISPLAY_RSSI_NONE ? y : display_rssi_y(pv, top, bottom);
            /* Trait continu : de la hauteur de l'echantillon precedent a celle de celui-ci */
            fill_span(buf, w, y0, y < yp ? y : yp, y < yp ? yp : y, x, x, c);
        }
    }
}

/* Cadre de la fenetre de l'ecran du volet : bords inclus. */
static void window_box(const display_scene_t *sc, int *l, int *r, int *t, int *b) {
    *l = sc->width * WINDOW_SIDE_16 / 16;
    *r = sc->width - 1 - sc->width * WINDOW_SIDE_16 / 16;
    *t = 2 * DISPLAY_CELL_H;
    *b = (sc->text.rows - FOOTER_ROWS) * DISPLAY_CELL_H - 1;
}

/* Fleche d'origine, dans la cellule laissee libre devant la bande (build_shutter) : sa pointe vers
 * la droite et la bande pour une emission (l'ordre sort de la carte), vers la gauche pour une
 * reception (la trame entre). Une hampe sur ORIGIN_MID, et une pointe de deux points de chaque cote. */
static void draw_origin(const display_scene_t *sc, int y0, uint8_t *buf) {
    display_origin_t o = sc->shutter.origin;
    if (o == DISPLAY_ORIGIN_NONE || sc->text.split[0] == 0) return;
    int x0 = sc->text.split[0] * DISPLAY_CELL_W, w = sc->width;
    bool out = o == DISPLAY_ORIGIN_TX;
    uint16_t c = display_color_rgb565(out ? DISPLAY_COLOR_ORIGIN_TX : DISPLAY_COLOR_ORIGIN_RX);
    fill_span(buf, w, y0, ORIGIN_MID, ORIGIN_MID, x0, x0 + ORIGIN_SHAFT - 1, c);
    int tip = out ? x0 + ORIGIN_SHAFT - 1 : x0;
    for (int k = 1; k <= 2; k++) {
        int x = out ? tip - k : tip + k;
        fill_span(buf, w, y0, ORIGIN_MID - k, ORIGIN_MID - k, x, x, c);
        fill_span(buf, w, y0, ORIGIN_MID + k, ORIGIN_MID + k, x, x, c);
    }
}

static void draw_shutter(const display_scene_t *sc, int y0, uint8_t *buf) {
    int w = sc->width, l, r, t, b;
    window_box(sc, &l, &r, &t, &b);
    fill_span(buf, w, y0, t, b, l, r, display_color_rgb565(DISPLAY_COLOR_FRAME));
    fill_span(buf, w, y0, t + 1, b - 1, l + 1, r - 1, display_color_rgb565(DISPLAY_COLOR_GLASS));
    int pct = sc->shutter.closed_pct;
    if (pct >= 0) {
        if (pct > 100) pct = 100;
        int inner = b - t - 1;
        int cover = (pct * inner + 50) / 100;   /* points de hauteur couverts par les lames, du haut */
        for (int y = t + 1; y < t + 1 + cover; y++)
            fill_span(buf, w, y0, y, y, l + 1, r - 1, display_color_rgb565(
                (y - t - 1) % SLAT_PITCH == SLAT_PITCH - 1 ? DISPLAY_COLOR_SLAT_GAP : DISPLAY_COLOR_SLAT));
    }
    draw_origin(sc, y0, buf);
    if (sc->shutter.move == DISPLAY_MOVE_STILL) return;
    int cx = (r + 1 + w) / 2, cy = (t + b) / 2 - ARROW_H / 2;
    for (int i = 0; i < ARROW_H; i++) {
        int half = sc->shutter.move == DISPLAY_MOVE_OPENING ? i : ARROW_H - 1 - i;   /* pointe en haut ou en bas */
        fill_span(buf, w, y0, cy + i, cy + i, cx - half, cx + half, display_color_rgb565(DISPLAY_COLOR_OK));
    }
}

void display_render_band(const display_scene_t *sc, int band, uint8_t *buf) {
    if (!sc || !buf) return;
    memset(buf, 0, (size_t)sc->width * DISPLAY_CELL_H * 2);
    if (band < 0 || band * DISPLAY_CELL_H >= sc->height) return;
    int y0 = band * DISPLAY_CELL_H;
    switch (sc->screen) {
    case DISPLAY_SCREEN_RADIO:   draw_radio(sc, y0, buf); break;
    case DISPLAY_SCREEN_SHUTTER: draw_shutter(sc, y0, buf); break;
    case DISPLAY_SCREEN_NETWORK: break;
    }
    text_overlay(&sc->text, band, sc->width, buf);
}

/* ══ Texte des ecrans graphiques ══ */

static const char *const PROTO_NAME[] = {
    [DISPLAY_PROTO_NONE]   = "",
    [DISPLAY_PROTO_KEELOQ] = "KEELOQ",
    [DISPLAY_PROTO_SOMFY_RTS] = "SOMFY RTS",
    [DISPLAY_PROTO_CAME_TOP432] = "CAME",
};

static const char *action_word(display_action_t a) {
    switch (a) {
    case DISPLAY_ACTION_OPEN:     return "MONTEE";
    case DISPLAY_ACTION_CLOSE:    return "DESCENTE";
    case DISPLAY_ACTION_STOP:     return "STOP";
    case DISPLAY_ACTION_POSITION: return "POSITION";
    case DISPLAY_ACTION_NONE:     break;
    }
    return "";
}

/* Ligne row : left en couleur cl, right cale a droite en couleur cr. Si tout ne tient pas, right
 * garde la priorite et left est coupe avec DISPLAY_ELLIPSIS a la fin (la police n'a pas de points de
 * suspension) : le lecteur voit qu'il en manque, au lieu d'un mot tranche net (« CHAMBRE PARE »,
 * vu sur la Super le 2026-12-21). La place se deduit de la largeur et de right, jamais en dur. */
static void put_two(display_view_t *v, int row, const char *left, display_color_t cl, const char *right, display_color_t cr) {
    int cols = v->cols, rl = (int)strlen(right);
    if (rl > cols) rl = cols;
    int room = cols - rl - (rl > 0 ? 1 : 0);
    if (room < 0) room = 0;
    int ll = (int)strlen(left), el = 0;
    const int ellipsis = (int)strlen(DISPLAY_ELLIPSIS);
    if (ll > room) {
        el = room > ellipsis ? ellipsis : 0;   /* trop etroit pour la marque : coupe seule */
        ll = room - el;
        while (el && ll > 0 && left[ll - 1] == ' ') ll--;   /* pas d'espace avant la marque */
    }
    memset(v->text[row], ' ', (size_t)cols);
    memcpy(v->text[row], left, (size_t)ll);
    memcpy(v->text[row] + ll, DISPLAY_ELLIPSIS, (size_t)el);
    ll += el;
    memcpy(v->text[row] + cols - rl, right, (size_t)rl);
    v->text[row][rl > 0 ? cols : ll] = 0;
    v->color[row] = (uint8_t)cl;
    v->color_right[row] = (uint8_t)cr;
    v->split[row] = (uint8_t)(rl > 0 ? cols - rl : 0);
}

static void upper(char *s) { for (; *s; s++) if (*s >= 'a' && *s <= 'z') *s = (char)(*s - 'a' + 'A'); }

static void build_radio(const display_state_t *s, const display_traces_t *ts, display_view_t *v) {
    put_two(v, 0, HEADER_LEFT, DISPLAY_COLOR_VALUE, HEADER_RIGHT, DISPLAY_COLOR_LABEL);
    if (ts) {
        const int first = RADIO_FIRST_CHART_ROW, k = trace_rows(v->rows, ts->n);
        for (int r = 0; k >= 2 && r < ts->n; r++) {
            int row = first + r * k;
            if (display_trace_has_samples(ts, r)) {
                put_two(v, row, ts->t[r].band, (display_color_t)ts->t[r].color, "", DISPLAY_COLOR_LABEL);
            } else {   /* radio pas a l'ecoute : le dire, plutot qu'une courbe plate qui ferait croire au silence */
                char buf[DISPLAY_COLS_MAX * 2];
                snprintf(buf, sizeof buf, "%s SANS ECOUTE", ts->t[r].band);
                put_line(v, row, buf, (display_color_t)ts->t[r].color);
                v->split[row] = (uint8_t)strlen(ts->t[r].band);
                v->color_right[row] = DISPLAY_COLOR_LABEL;
            }
        }
    }
    int row = v->rows - FOOTER_ROWS;
    const display_frame_t *f = &s->frame;
    if (!f->has) { put_line(v, row, "AUCUNE TRAME", DISPLAY_COLOR_LABEL); return; }
    int rank = display_traces_rank(ts, f->radio);
    char what[DISPLAY_NAME_LEN], buf[DISPLAY_COLS_MAX * 2 + 8];
    /* Le volet de la telecommande s'il est appris, sinon le protocole reconnu ; coupe avec
     * DISPLAY_ELLIPSIS s'il deborde (put_two), comme le nom de l'ecran du volet. */
    if (f->name[0]) display_ascii(f->name, what, sizeof what);
    else snprintf(what, sizeof what, "%s", (unsigned)f->proto < sizeof PROTO_NAME / sizeof PROTO_NAME[0] ? PROTO_NAME[f->proto] : "");
    upper(what);
    snprintf(buf, sizeof buf, "%s %s", rank >= 0 ? ts->t[rank].band : "?", what);
    display_color_t c = rank >= 0 ? (display_color_t)ts->t[rank].color : DISPLAY_COLOR_VALUE;
    put_two(v, row, buf, c, "", c);
    char btn[16], level[16];
    if (f->action != DISPLAY_ACTION_NONE) snprintf(btn, sizeof btn, "%s", action_word(f->action));
    else snprintf(btn, sizeof btn, "BTN 0x%X", (unsigned)f->button);
    snprintf(level, sizeof level, "%ddBm", f->rssi_dbm);
    put_two(v, row + 1, btn, DISPLAY_COLOR_VALUE, level, DISPLAY_COLOR_VALUE);
}

static void build_shutter(const display_state_t *s, const display_traces_t *ts, display_view_t *v) {
    char name[DISPLAY_NAME_LEN];
    display_ascii(s->cmd_name, name, sizeof name);
    upper(name);   /* comme l'en-tete de la radio : capitales, lisibles de loin */
    int rank = display_traces_rank(ts, s->shutter.radio);
    /* Une cellule libre devant la bande, pour la fleche d'origine (draw_origin) */
    char right[DISPLAY_BAND_LEN + 2];
    snprintf(right, sizeof right, "%s%s", s->shutter.origin != DISPLAY_ORIGIN_NONE ? " " : "", rank >= 0 ? ts->t[rank].band : "");
    put_two(v, 0, name, DISPLAY_COLOR_VALUE, right, rank >= 0 ? (display_color_t)ts->t[rank].color : DISPLAY_COLOR_LABEL);
    char buf[DISPLAY_COLS_MAX + 1];
    int pct = s->shutter.closed_pct;
    if (pct < 0) snprintf(buf, sizeof buf, "%s", action_word(s->action));   /* centrale, zone : pas de position */
    else if (pct >= 100) snprintf(buf, sizeof buf, "FERME");
    else snprintf(buf, sizeof buf, "%d%% OUVERT", 100 - pct);
    int pad = (v->cols - (int)strlen(buf)) / 2;
    char line[DISPLAY_COLS_MAX * 2 + 1];
    snprintf(line, sizeof line, "%*s%s", pad > 0 ? pad : 0, "", buf);
    put_line(v, v->rows - 1, line, DISPLAY_COLOR_OK);
}

int display_scene_build(const display_state_t *s, const display_traces_t *traces, display_screen_t screen,
                        time_t now, uint32_t uptime_s, int width, int height, display_scene_t *out) {
    if (!s || !out) return -1;
    int cols = width / DISPLAY_CELL_W, rows = height / DISPLAY_CELL_H;
    if (cols < DISPLAY_COLS_NEEDED || rows < DISPLAY_ROWS_NEEDED || cols > DISPLAY_COLS_MAX || rows > DISPLAY_ROWS_MAX)
        return -1;
    memset(out, 0, sizeof *out);
    out->screen = screen;
    out->width = width; out->height = height;
    out->shutter = s->shutter;
    switch (screen) {
    case DISPLAY_SCREEN_NETWORK:
        return display_view_build(s, now, uptime_s, cols, rows, &out->text) > 0 ? 0 : -1;
    case DISPLAY_SCREEN_RADIO:
        out->traces = traces;
        out->text.cols = cols; out->text.rows = rows;
        build_radio(s, traces, &out->text);
        return 0;
    case DISPLAY_SCREEN_SHUTTER:
        out->text.cols = cols; out->text.rows = rows;
        build_shutter(s, traces, &out->text);
        return 0;
    }
    return -1;
}
