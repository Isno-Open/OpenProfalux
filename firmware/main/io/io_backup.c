/* io_backup : voir io_backup.h. */
#include "io_backup.h"
#include <stdio.h>
#include <string.h>

#define FORMAT_VERSION "1"

static bool put_hex(char **p, char *end, const uint8_t *b, size_t n) {
    if ((size_t)(end - *p) < 2 * n + 2) return false;   /* + la virgule et le zero final */
    for (size_t i = 0; i < n; i++) *p += sprintf(*p, "%02X", b[i]);
    return true;
}
static void comma(char **p) { *(*p)++ = ','; **p = 0; }

bool io_identity_format(const io_identity_t *id, char *out, size_t n) {
    if (!id || !out || n < IO_IDENTITY_TEXT_MAX || id->rolling > UINT16_MAX) return false;
    const io_profile_t *f = &id->profile;
    char *p = out, *end = out + n;
    p += sprintf(p, FORMAT_VERSION ",");
    bool ok = put_hex(&p, end, id->src, 3); if (ok) comma(&p);
    if (ok && (ok = put_hex(&p, end, id->key, 16))) p += sprintf(p, ",%u,", (unsigned)id->rolling);
    if (ok && (ok = put_hex(&p, end, f->cmd_target, 3))) comma(&p);
    if (ok && (ok = put_hex(&p, end, f->enroll_target, 3))) comma(&p);
    for (int a = 0; ok && a < IO_ACTION_COUNT; a++)
        if ((ok = f->payload_len[a] <= IO_PROFILE_PAYLOAD_MAX && put_hex(&p, end, f->payload[a], f->payload_len[a]))) comma(&p);
    if (ok && (ok = put_hex(&p, end, &f->low_power, 1))) comma(&p);
    if (ok && (ok = put_hex(&p, end, &f->man_id, 1))) comma(&p);
    if (ok) ok = put_hex(&p, end, &f->pair_status, 1);
    if (!ok) memset(out, 0, n);
    return ok;
}

static int nibble(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
/* Lit un champ hexadecimal de min a max octets, et la virgule (ou la fin) qui le suit. Rend sa longueur, -1 sinon. */
static int get_hex(const char **p, uint8_t *out, size_t min, size_t max, bool last) {
    size_t n = 0;
    for (; **p && **p != ','; n++) {
        const int hi = nibble((*p)[0]), lo = hi < 0 ? -1 : nibble((*p)[1]);
        if (lo < 0 || n >= max) return -1;
        out[n] = (uint8_t)(hi << 4 | lo);
        *p += 2;
    }
    if (n < min || (last ? **p != 0 : **p != ',')) return -1;
    if (!last) (*p)++;
    return (int)n;
}

bool io_identity_parse(const char *text, io_identity_t *out) {
    if (!text || !out || strncmp(text, FORMAT_VERSION ",", 2) != 0) return false;
    const char *p = text + 2;
    io_identity_t id = { 0 };
    io_profile_t *f = &id.profile;
    bool ok = get_hex(&p, id.src, 3, 3, false) == 3 && get_hex(&p, id.key, 16, 16, false) == 16;
    int digits = 0;
    for (; ok && *p >= '0' && *p <= '9' && digits < 5; digits++) id.rolling = id.rolling * 10 + (uint32_t)(*p++ - '0');
    ok = ok && digits > 0 && *p == ',' && id.rolling <= UINT16_MAX && id.src[0] != 0;   /* source : comme shutters_create_io_volet */
    if (ok) p++;
    ok = ok && get_hex(&p, f->cmd_target, 3, 3, false) == 3 && get_hex(&p, f->enroll_target, 3, 3, false) == 3;
    for (int a = 0; ok && a < IO_ACTION_COUNT; a++) {
        const int n = get_hex(&p, f->payload[a], IO_PAYLOAD_MIN, IO_PAYLOAD_SEND_MAX, false);
        ok = n > 0;
        if (ok) f->payload_len[a] = (uint8_t)n;
    }
    ok = ok && get_hex(&p, &f->low_power, 1, 1, false) == 1 && get_hex(&p, &f->man_id, 1, 1, false) == 1
         && get_hex(&p, &f->pair_status, 1, 1, true) == 1;
    if (ok) *out = id;
    memset(&id, 0, sizeof id);
    return ok;
}
