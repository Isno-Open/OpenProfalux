/* enrol_remote.c : voir enrol_remote.h. */
#include "enrol_remote.h"
#include "pfx_buttons.h"
#include <string.h>

const char *er_follow_name(er_follow_t f) {
    switch (f) {
    case ER_FOLLOW_ATTACHED: return ER_FOLLOW_NAME_ATTACHED;
    case ER_FOLLOW_CHOOSE:   return ER_FOLLOW_NAME_CHOOSE;
    case ER_FOLLOW_FAILED:   return ER_FOLLOW_NAME_FAILED;
    case ER_FOLLOW_NONE:     break;
    }
    return ER_FOLLOW_NAME_NONE;
}

void er_open(enrol_remote_t *t, int64_t now_ms) {
    memset(t, 0, sizeof(*t));
    t->open = true;
    t->opened_ms = now_ms;
}

void er_close(enrol_remote_t *t) { memset(t, 0, sizeof(*t)); }

bool er_is_open(const enrol_remote_t *t, int64_t now_ms) {
    return t->open && now_ms - t->opened_ms <= ER_SESSION_MS;
}

/* Bit de la commande portee par ce bouton, 0 si le bouton n'en porte pas (canal, apprentissage...). */
static uint8_t move_bit(uint8_t button) {
    for (int i = 0; i < PFX_MOVE_COUNT; i++) if (PFX_MOVES[i].button == button) return (uint8_t)(1u << i);
    return 0;
}

bool er_heard(enrol_remote_t *t, uint32_t serial, uint8_t button, int64_t now_ms) {
    uint8_t bit = move_bit(button);
    if (!bit || !serial || !er_is_open(t, now_ms)) return false;
    for (int i = 0; i < t->n; i++)
        if (t->remotes[i].serial == serial) { t->remotes[i].moves |= bit; return true; }
    if (t->n >= ER_MAX_REMOTES) { t->overflow = true; return false; }
    t->remotes[t->n++] = (er_remote_t){ .serial = serial, .moves = bit };
    return true;
}

er_follow_t er_decide(const enrol_remote_t *t, er_excluded_t excluded, void *ctx, uint32_t *serial) {
    int kept = 0; uint32_t one = 0;
    for (int i = 0; i < t->n; i++) {
        if (excluded && excluded(t->remotes[i].serial, ctx)) continue;
        kept++; one = t->remotes[i].serial;
    }
    /* Debordement : d'autres telecommandes ont ete entendues sans etre retenues, l'unique restante
     * n'est donc pas forcement la seule. */
    if (kept > 1 || (kept && t->overflow)) return ER_FOLLOW_CHOOSE;
    if (!kept) return ER_FOLLOW_NONE;
    if (serial) *serial = one;
    return ER_FOLLOW_ATTACHED;
}

size_t er_moves_csv(uint8_t moves, char *out, size_t cap) {
    size_t len = 0;
    if (!cap) return 0;
    out[0] = 0;
    for (int i = 0; i < PFX_MOVE_COUNT; i++) {
        if (!(moves & (1u << i))) continue;
        const char *a = PFX_MOVES[i].action;
        size_t need = strlen(a) + (len ? 1 : 0);
        if (len + need >= cap) break;
        if (len) out[len++] = ',';
        memcpy(out + len, a, strlen(a));
        len += strlen(a);
        out[len] = 0;
    }
    return len;
}
