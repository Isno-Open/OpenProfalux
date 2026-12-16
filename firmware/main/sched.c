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

/* ── SipHash-2-4 : 2 tours par bloc de 8 octets, 4 tours de fin. Lectures et ecritures poids faible d'abord,
 * octet par octet : le resultat ne depend ni du processeur ni de l'alignement. ── */
static const uint64_t SIP_INIT[4] = {   /* constantes d'initialisation de l'algorithme */
    0x736f6d6570736575ull, 0x646f72616e646f6dull, 0x6c7967656e657261ull, 0x7465646279746573ull };
#define SIP_FINAL_XOR 0xffu   /* marque du debut des tours de fin */
static uint64_t rotl64(uint64_t x, int b) { return (x << b) | (x >> (64 - b)); }
static uint64_t load_le64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}
static void store_le32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void sip_round(uint64_t v[4]) {
    v[0] += v[1]; v[1] = rotl64(v[1], 13); v[1] ^= v[0]; v[0] = rotl64(v[0], 32);
    v[2] += v[3]; v[3] = rotl64(v[3], 16); v[3] ^= v[2];
    v[0] += v[3]; v[3] = rotl64(v[3], 21); v[3] ^= v[0];
    v[2] += v[1]; v[1] = rotl64(v[1], 17); v[1] ^= v[2]; v[2] = rotl64(v[2], 32);
}

uint64_t sched_siphash24(const sched_seed_t *key, const uint8_t *msg, size_t len) {
    uint64_t k0 = load_le64(key->bytes), k1 = load_le64(key->bytes + 8);
    uint64_t v[4] = { SIP_INIT[0] ^ k0, SIP_INIT[1] ^ k1, SIP_INIT[2] ^ k0, SIP_INIT[3] ^ k1 };
    size_t full = len - len % 8;
    for (size_t i = 0; i < full; i += 8) {
        uint64_t m = load_le64(msg + i);
        v[3] ^= m; sip_round(v); sip_round(v); v[0] ^= m;
    }
    uint64_t last = (uint64_t)len << 56;   /* dernier bloc : les octets restants, la longueur dans l'octet de poids fort */
    for (size_t i = 0; i < len % 8; i++) last |= (uint64_t)msg[full + i] << (8 * i);
    v[3] ^= last; sip_round(v); sip_round(v); v[0] ^= last;
    v[2] ^= SIP_FINAL_XOR;
    for (int i = 0; i < 4; i++) sip_round(v);
    return v[0] ^ v[1] ^ v[2] ^ v[3];
}

int sched_offset(const sched_seed_t *seed, uint32_t day, int idx, int jitter) {
    if (jitter <= 0) return 0;
    uint8_t msg[8];   /* le jour, puis le numero du programme : 4 octets chacun, poids faible d'abord */
    store_le32(msg, day);
    store_le32(msg + 4, (uint32_t)idx);
    uint64_t h = sched_siphash24(seed, msg, sizeof(msg));
    /* 2^64 n'est pas un multiple de 2 * jitter + 1 : une valeur sort au plus 2^-57 fois plus souvent qu'une autre,
     * sans effet. */
    return (int)(h % (uint64_t)(2 * jitter + 1)) - jitter;
}

int sched_minute_for(const sched_prog_t *p, int idx, uint32_t day, const sched_opts_t *o, const sched_seed_t *seed) {
    int m = p->minute;
    if (o && o->presence && p->vary) m += sched_offset(seed, day, idx, o->jitter);
    if (m < 0) m = 0;
    if (m > SCHED_DAY_MINUTES - 1) m = SCHED_DAY_MINUTES - 1;
    return m;
}

bool sched_due(const sched_prog_t *p, int idx, uint32_t day, int wday, int minute,
               const sched_opts_t *o, const sched_seed_t *seed, uint32_t last_day) {
    if (!p->on || wday < 0 || wday > 6 || !(p->days & (1u << wday))) return false;
    if (last_day == day) return false;   /* une seule fois par jour (heure repetee a l'automne) */
    int at = sched_minute_for(p, idx, day, o, seed);
    return minute >= at && minute <= at + SCHED_CATCHUP;
}

int sched_next(const sched_prog_t *progs, int n, uint32_t day, int wday, int minute,
               const sched_opts_t *o, const sched_seed_t *seed, const uint32_t *last_day, int *in_days, int *at) {
    for (int d = 0; d <= 7; d++) {
        int best = -1, best_at = 0;
        int wd = (wday + d) % 7;
        for (int i = 0; i < n; i++) {
            const sched_prog_t *p = &progs[i];
            if (!p->on || !(p->days & (1u << wd))) continue;
            int m = sched_minute_for(p, i, day + (uint32_t)d, o, seed);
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
                      bool synced, uint32_t day, int minute, const sched_opts_t *o, const sched_seed_t *seed,
                      uint32_t *last) {
    bool used[SCHED_MAX] = { false }, set[SCHED_MAX] = { false };
    if (n > SCHED_MAX) n = SCHED_MAX;
    if (n_old > SCHED_MAX) n_old = SCHED_MAX;
    for (int i = 0; i < n && i < n_old; i++)   /* a la meme place d'abord */
        if (sched_same_program(&progs[i], &old[i])) { last[i] = old_last[i]; used[i] = set[i] = true; }
    for (int i = 0; i < n; i++) {              /* puis a la premiere place libre */
        for (int j = 0; !set[i] && j < n_old; j++)
            if (!used[j] && sched_same_program(&progs[i], &old[j])) { last[i] = old_last[j]; used[j] = set[i] = true; }
        if (!set[i]) last[i] = synced && sched_minute_for(&progs[i], i, day, o, seed) < minute ? day : SCHED_NEVER;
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
