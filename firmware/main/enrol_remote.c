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

void er_captured(enrol_remote_t *t, uint32_t serial, int64_t now_ms) {
    if (er_is_open(t, now_ms)) t->captured = serial;
}

bool er_heard(enrol_remote_t *t, uint32_t serial, uint8_t button, int64_t now_ms) {
    uint8_t bit = move_bit(button);
    if (!bit || !serial || !er_is_open(t, now_ms)) return false;
    for (int i = 0; i < t->n; i++)
        if (t->remotes[i].serial == serial) { t->remotes[i].moves |= bit; return true; }
    if (t->n >= ER_MAX_REMOTES) {
        t->overflow = true;
        if (!t->captured || serial != t->captured) return false;
        t->n--;   /* la captee prend la derniere place : une autre est perdue, d'ou le debordement */
    }
    t->remotes[t->n++] = (er_remote_t){ .serial = serial, .moves = bit };
    return true;
}

er_follow_t er_decide(const enrol_remote_t *t, int64_t now_ms, er_excluded_t excluded, void *ctx, uint32_t *serial) {
    if (!er_is_open(t, now_ms)) return ER_FOLLOW_NONE;
    int kept = 0; bool captured = false;
    for (int i = 0; i < t->n; i++) {
        if (excluded && excluded(t->remotes[i].serial, ctx)) continue;
        kept++;
        if (t->captured && t->remotes[i].serial == t->captured) captured = true;
    }
    if (!kept) return ER_FOLLOW_NONE;
    /* D'office : la captee, et elle seule. Une autre entendue (un voisin qui appuie une fois pendant la
     * session), ou un debordement (d'autres perdues), et c'est l'utilisateur qui choisit. */
    if (kept > 1 || !captured || t->overflow) return ER_FOLLOW_CHOOSE;
    if (serial) *serial = t->captured;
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
