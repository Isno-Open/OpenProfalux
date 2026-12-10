#include "improv_codec.h"

#include <string.h>

static const uint8_t HEADER[6] = { 'I', 'M', 'P', 'R', 'O', 'V' };
#define VERSION     1
#define HEADER_LEN  9      /* IMPROV + version + type + longueur */
#define NEWLINE     '\n'

static uint8_t checksum(const uint8_t *b, size_t n)
{
    unsigned sum = 0;
    for (size_t i = 0; i < n; i++) sum += b[i];
    return (uint8_t)(sum & 0xFF);
}

void improv_parser_init(improv_parser_t *p) { p->n = 0; }

improv_rx_t improv_parser_feed(improv_parser_t *p, uint8_t byte, improv_command_t *out)
{
    /* Tant que l'entete n'est pas reconnu, on ne garde que ce qui peut encore l'etre : un octet
     * qui ne suit pas « IMPROV » remet a zero (et peut lui-meme commencer un entete). */
    if (p->n < sizeof HEADER) {
        if (byte != HEADER[p->n]) {
            p->n = (byte == HEADER[0]) ? 1 : 0;
            if (p->n) p->buf[0] = byte;
            return IMPROV_RX_NONE;
        }
        p->buf[p->n++] = byte;
        return IMPROV_RX_NONE;
    }
    p->buf[p->n++] = byte;
    if (p->n < HEADER_LEN) {
        return IMPROV_RX_NONE;
    }
    size_t total = HEADER_LEN + p->buf[8] + 1;   /* + la somme */
    if (p->n < total) {
        return IMPROV_RX_NONE;
    }
    /* Paquet complet : quoi qu'il arrive, le suivant repart de zero. */
    p->n = 0;
    const uint8_t *b = p->buf;
    if (b[6] != VERSION || b[7] != IMPROV_TYPE_RPC || checksum(b, total - 1) != b[total - 1]) {
        return IMPROV_RX_BAD;
    }
    /* Une commande : [commande][longueur des donnees][donnees]. */
    uint8_t plen = b[8];
    if (plen < 2 || b[HEADER_LEN + 1] != plen - 2) {
        return IMPROV_RX_BAD;
    }
    if (out != NULL) {
        out->cmd = b[HEADER_LEN];
        out->len = b[HEADER_LEN + 1];
        out->data = &b[HEADER_LEN + 2];
    }
    return IMPROV_RX_COMMAND;
}

bool improv_parse_wifi(const improv_command_t *c, char *ssid, size_t ssid_cap, char *pass, size_t pass_cap)
{
    if (c == NULL || c->len < 2) return false;
    size_t sl = c->data[0];
    if (1 + sl + 1 > c->len) return false;
    size_t pl = c->data[1 + sl];
    if (1 + sl + 1 + pl != c->len) return false;          /* ni trop court, ni octets en trop */
    if (sl + 1 > ssid_cap || pl + 1 > pass_cap) return false;
    memcpy(ssid, &c->data[1], sl); ssid[sl] = '\0';
    memcpy(pass, &c->data[1 + sl + 1], pl); pass[pl] = '\0';
    /* Un zero dans une chaine la raccourcirait en silence : refuse. */
    return strlen(ssid) == sl && strlen(pass) == pl;
}

/* Encadre des donnees : saut de ligne, entete, donnees, somme, saut de ligne. */
static size_t frame(uint8_t *out, size_t cap, improv_type_t type, const uint8_t *data, size_t len)
{
    if (len > IMPROV_DATA_MAX || cap < 1 + HEADER_LEN + len + 2) return 0;
    size_t n = 0;
    out[n++] = NEWLINE;                      /* le client ne reconnait un paquet qu'en debut de ligne */
    uint8_t *start = &out[n];
    memcpy(&out[n], HEADER, sizeof HEADER); n += sizeof HEADER;
    out[n++] = VERSION;
    out[n++] = (uint8_t)type;
    out[n++] = (uint8_t)len;
    if (len) memcpy(&out[n], data, len);
    n += len;
    out[n] = checksum(start, HEADER_LEN + len); n++;
    out[n++] = NEWLINE;
    return n;
}

size_t improv_frame_state(uint8_t *out, size_t cap, improv_state_t state)
{
    uint8_t d = (uint8_t)state;
    return frame(out, cap, IMPROV_TYPE_STATE, &d, 1);
}

size_t improv_frame_error(uint8_t *out, size_t cap, improv_error_t error)
{
    uint8_t d = (uint8_t)error;
    return frame(out, cap, IMPROV_TYPE_ERROR, &d, 1);
}

size_t improv_frame_result(uint8_t *out, size_t cap, uint8_t cmd, const char *const *strings, size_t count)
{
    uint8_t d[IMPROV_DATA_MAX];
    size_t n = 2;                             /* [commande][longueur de la liste] */
    for (size_t i = 0; i < count; i++) {
        size_t l = strings[i] ? strlen(strings[i]) : 0;
        if (l > 255 || n + 1 + l > sizeof d) return 0;
        d[n++] = (uint8_t)l;
        if (l) memcpy(&d[n], strings[i], l);
        n += l;
    }
    d[0] = cmd;
    d[1] = (uint8_t)(n - 2);
    return frame(out, cap, IMPROV_TYPE_RESULT, d, n);
}
