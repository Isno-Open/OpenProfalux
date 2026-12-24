#include "pos_share.h"
#include <stdio.h>
#include <string.h>

bool pos_share_format(const pos_share_msg_t *m, char *out, size_t cap) {
    const int n = snprintf(out, cap, "{\"from\":\"%s\",\"dir\":%d,\"closed\":%d}", m->from, m->dir, m->closed);
    return n > 0 && (size_t)n < cap;
}

bool pos_share_parse(const char *data, size_t len, pos_share_msg_t *m) {
    char text[POS_SHARE_TEXT_LEN];
    if (len == 0 || len >= sizeof text) return false;
    memcpy(text, data, len);
    text[len] = 0;
    int end = 0;
    if (sscanf(text, "{\"from\":\"%6[0-9A-F]\",\"dir\":%2d,\"closed\":%4d}%n", m->from, &m->dir, &m->closed, &end) != 3) return false;
    return (size_t)end == len && strlen(m->from) == POS_SHARE_ID_LEN - 1 && m->dir >= -1 && m->dir <= 1
        && m->closed >= 0 && m->closed <= POS_SHARE_CLOSED;
}

pos_share_act_t pos_share_decide(const pos_share_local_t *l, bool self, bool retained, int dir) {
    if (l->unsent) return POS_SHARE_IGNORE;
    if (retained && l->dir != 0) return POS_SHARE_IGNORE;   /* un arret ancien n'interrompt pas le mouvement en cours */
    /* Deux boitiers qui ont entendu le meme STOP annoncent chacun leur position : relire la notre, dans l'ordre du
     * broker, laisse les deux sur la derniere. */
    if (self) return dir == 0 && l->dir == 0 ? POS_SHARE_STOP : POS_SHARE_IGNORE;
    if (l->own_move && l->just_sent) return POS_SHARE_IGNORE;
    if (dir == 0) return POS_SHARE_STOP;
    if (dir == l->dir) return l->follows ? POS_SHARE_FIX : POS_SHARE_IGNORE;   /* chacun le suit deja par ses moyens */
    return POS_SHARE_MOVE;
}
