/* sched : voir sched.h. */
#include <string.h>
#include "sched.h"

uint32_t sched_day(int year, int month, int mday) {
    /* Jours depuis le 1970-01-01 du calendrier civil (algorithme de Howard Hinnant). */
    int y = year - (month <= 2);
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + mday - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (uint32_t)(era * 146097 + doe - 719468);
}

int sched_offset(uint32_t day, int idx, int jitter) {
    if (jitter <= 0) return 0;
    uint32_t h = day * 0x9E3779B1u ^ (uint32_t)(idx + 1) * 0x85EBCA77u;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return (int)(h % (uint32_t)(2 * jitter + 1)) - jitter;
}

int sched_minute_for(const sched_prog_t *p, int idx, uint32_t day, const sched_opts_t *o) {
    int m = p->minute;
    if (o && o->presence && p->vary) m += sched_offset(day, idx, o->jitter);
    if (m < 0) m = 0;
    if (m > SCHED_DAY_MINUTES - 1) m = SCHED_DAY_MINUTES - 1;
    return m;
}

bool sched_due(const sched_prog_t *p, int idx, uint32_t day, int wday, int minute,
               const sched_opts_t *o, uint32_t last_day) {
    if (!p->on || wday < 0 || wday > 6 || !(p->days & (1u << wday))) return false;
    if (last_day == day) return false;   /* une seule fois par jour (heure repetee a l'automne) */
    int at = sched_minute_for(p, idx, day, o);
    return minute >= at && minute <= at + SCHED_CATCHUP;
}

int sched_next(const sched_prog_t *progs, int n, uint32_t day, int wday, int minute,
               const sched_opts_t *o, const uint32_t *last_day, int *in_days, int *at) {
    for (int d = 0; d <= 7; d++) {
        int best = -1, best_at = 0;
        int wd = (wday + d) % 7;
        for (int i = 0; i < n; i++) {
            const sched_prog_t *p = &progs[i];
            if (!p->on || !(p->days & (1u << wd))) continue;
            int m = sched_minute_for(p, i, day + (uint32_t)d, o);
            if (d == 0 && (m < minute || (last_day && last_day[i] == day))) continue;
            if (best < 0 || m < best_at) { best = i; best_at = m; }
        }
        if (best >= 0) { if (in_days) *in_days = d; if (at) *at = best_at; return best; }
    }
    return -1;
}

const char *sched_check(const sched_prog_t *p, sched_target_kind_t target_kind) {
    if (p->minute >= SCHED_DAY_MINUTES) return "heure invalide";
    if (!(p->days & SCHED_ALL_DAYS)) return "aucun jour coché";
    if (p->action >= SCHED_ACTION_COUNT) return "action inconnue";
    if (p->action == SCHED_POS && p->value > SCHED_POS_MAX) return "position hors de 0 à 100 %";
    if (!p->target[0]) return "aucune cible";
    if (target_kind == SCHED_TARGET_NONE) return "cible introuvable (volet renommé ou supprimé ?)";
    if (target_kind == SCHED_TARGET_NOT_SHUTTER) return "un portail ne se programme pas (volets, centrales et zones seulement)";
    if (target_kind == SCHED_TARGET_CENTRAL_MIXED) return "cette centrale contient un portail : elle ne se programme pas";
    if (target_kind == SCHED_TARGET_ZONE_MIXED) return "cette zone fait suivre un portail : elle ne se programme pas";
    if (p->action == SCHED_POS && target_kind == SCHED_TARGET_CENTRAL) return "position impossible vers une centrale";
    if (p->action == SCHED_POS && target_kind == SCHED_TARGET_ZONE) return "position impossible vers une zone";
    return 0;
}

bool sched_int_in(double v, int lo, int hi, int *out) {
    if (!(v >= lo && v <= hi)) return false;   /* NaN compris : toute comparaison est fausse */
    int i = (int)v;                            /* defini : v est dans les bornes d'un int */
    if ((double)i != v) return false;          /* 20.5 n'est pas une valeur entiere */
    *out = i;
    return true;
}

static const sched_device_t *find_device(const sched_device_t *devs, int n, const char *id) {
    for (int i = 0; i < n; i++) if (devs[i].id && !strcmp(devs[i].id, id)) return &devs[i];
    return NULL;
}
/* Meme decoupage que cfg_members_next (cfg_model.c) : virgules, espaces de tete, nom trop long ignore. */
static const char *next_member(const char *p, char id[SCHED_TARGET_LEN]) {
    if (!p) return NULL;
    while (*p == ',') p++;
    if (!*p) return NULL;
    while (*p == ' ') p++;
    size_t n = strcspn(p, ",");
    if (n < SCHED_TARGET_LEN) { memcpy(id, p, n); id[n] = 0; }
    else id[0] = 0;
    return p + n;
}
static bool is_zone_device(const sched_device_t *d) { return !d->central && d->members && *d->members; }
/* Un suiveur que zone_follow fait bouger (ni la zone elle-meme, ni une centrale, ni une autre zone) n'est pas
 * un volet ? */
static bool zone_moves_non_shutter(const sched_device_t *devs, int n, const sched_device_t *z) {
    char mid[SCHED_TARGET_LEN];
    for (const char *p = next_member(z->members, mid); p; p = next_member(p, mid)) {
        const sched_device_t *m = find_device(devs, n, mid);
        if (!m || m == z || m->central || is_zone_device(m)) continue;
        if (!m->shutter) return true;
    }
    return false;
}

sched_target_kind_t sched_target_kind(const sched_device_t *devs, int n, const char *id) {
    const sched_device_t *v = (id && *id) ? find_device(devs, n, id) : NULL;
    if (!v) return SCHED_TARGET_NONE;
    if (v->central) {
        char mid[SCHED_TARGET_LEN];
        for (const char *p = next_member(v->members, mid); p; p = next_member(p, mid)) {
            const sched_device_t *m = find_device(devs, n, mid);
            if (!m || m == v || m->central) continue;   /* comme shutters_cmd : ni elle-meme ni une centrale */
            if (!m->shutter || (is_zone_device(m) && zone_moves_non_shutter(devs, n, m))) return SCHED_TARGET_CENTRAL_MIXED;
        }
        return SCHED_TARGET_CENTRAL;
    }
    if (!v->shutter) return SCHED_TARGET_NOT_SHUTTER;   /* le type d'abord : un portail a suiveurs reste un portail */
    if (is_zone_device(v)) return zone_moves_non_shutter(devs, n, v) ? SCHED_TARGET_ZONE_MIXED : SCHED_TARGET_ZONE;
    return SCHED_TARGET_SHUTTER;
}

bool sched_same_program(const sched_prog_t *a, const sched_prog_t *b) {
    return a->on == b->on && a->days == b->days && a->minute == b->minute && a->action == b->action
        && a->value == b->value && a->vary == b->vary && !strncmp(a->target, b->target, SCHED_TARGET_LEN);
}

void sched_carry_last(const sched_prog_t *progs, int n, const sched_prog_t *old, const uint32_t *old_last, int n_old,
                      bool synced, uint32_t day, int minute, const sched_opts_t *o, uint32_t *last) {
    bool used[SCHED_MAX] = { false }, set[SCHED_MAX] = { false };
    if (n > SCHED_MAX) n = SCHED_MAX;
    if (n_old > SCHED_MAX) n_old = SCHED_MAX;
    for (int i = 0; i < n && i < n_old; i++)   /* a la meme place d'abord */
        if (sched_same_program(&progs[i], &old[i])) { last[i] = old_last[i]; used[i] = set[i] = true; }
    for (int i = 0; i < n; i++) {              /* puis a la premiere place libre */
        for (int j = 0; !set[i] && j < n_old; j++)
            if (!used[j] && sched_same_program(&progs[i], &old[j])) { last[i] = old_last[j]; used[j] = set[i] = true; }
        if (!set[i]) last[i] = synced && sched_minute_for(&progs[i], i, day, o) < minute ? day : SCHED_NEVER;
    }
}

size_t sched_pack(const sched_prog_t *progs, int n, const sched_opts_t *o, uint8_t *buf, size_t cap) {
    size_t len = SCHED_PACK_HEADER + (size_t)(n < 0 ? 0 : n) * SCHED_PACK_PROG;
    if (n < 0 || n > SCHED_MAX || len > cap) return 0;
    buf[0] = SCHED_PACK_FORMAT; buf[1] = (uint8_t)n; buf[2] = o->presence ? 1 : 0; buf[3] = o->jitter;
    for (int i = 0; i < n; i++) {
        const sched_prog_t *p = &progs[i];
        uint8_t *r = buf + SCHED_PACK_HEADER + (size_t)i * SCHED_PACK_PROG;
        r[0] = p->on ? 1 : 0; r[1] = p->days; r[2] = (uint8_t)(p->minute & 0xFF); r[3] = (uint8_t)(p->minute >> 8);
        r[4] = p->action; r[5] = p->value; r[6] = p->vary ? 1 : 0;
        memset(r + 7, 0, SCHED_TARGET_LEN);
        memcpy(r + 7, p->target, strnlen(p->target, SCHED_TARGET_LEN - 1));
    }
    return len;
}

int sched_unpack(const uint8_t *buf, size_t len, sched_prog_t *progs, int *n, sched_opts_t *o) {
    if (!buf || len < SCHED_PACK_HEADER || buf[0] != SCHED_PACK_FORMAT || buf[1] > SCHED_MAX || buf[2] > 1) return -1;
    int count = buf[1];
    if (len != SCHED_PACK_HEADER + (size_t)count * SCHED_PACK_PROG) return -1;
    if (buf[3] < SCHED_JITTER_MIN || buf[3] > SCHED_JITTER_MAX) return -1;
    for (int i = 0; i < count; i++) {
        const uint8_t *r = buf + SCHED_PACK_HEADER + (size_t)i * SCHED_PACK_PROG;
        if (r[0] > 1 || r[6] > 1 || r[7 + SCHED_TARGET_LEN - 1] != 0) return -1;   /* cible terminee par un zero */
        sched_prog_t *p = &progs[i];
        memset(p, 0, sizeof(*p));
        p->on = r[0]; p->days = r[1]; p->minute = (uint16_t)(r[2] | (r[3] << 8));
        p->action = r[4]; p->value = r[5]; p->vary = r[6];
        memcpy(p->target, r + 7, SCHED_TARGET_LEN);
        if (p->days > SCHED_ALL_DAYS || sched_check(p, SCHED_TARGET_SHUTTER)) return -1;
    }
    *n = count; o->presence = buf[2]; o->jitter = buf[3];
    return 0;
}
