/* Position partagee entre boitiers : le texte echange, puis deux boitiers simules relies par un broker. */
#include "pos_share.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void text(void) {
    pos_share_msg_t m = { .from = "A1B2C3", .dir = -1, .closed = 532 }, r;
    char t[POS_SHARE_TEXT_LEN];
    assert(pos_share_format(&m, t, sizeof t) && !strcmp(t, "{\"from\":\"A1B2C3\",\"dir\":-1,\"closed\":532}"));
    assert(pos_share_parse(t, strlen(t), &r) && !strcmp(r.from, m.from) && r.dir == -1 && r.closed == 532);
    assert(!pos_share_format(&m, t, 20));
    static const char *const bad[] = {
        "", "{}", "{\"from\":\"A1B2C3\",\"dir\":2,\"closed\":0}", "{\"from\":\"A1B2C3\",\"dir\":0,\"closed\":1001}",
        "{\"from\":\"A1B2C3\",\"dir\":0,\"closed\":-1}", "{\"from\":\"A1B2\",\"dir\":0,\"closed\":5}",
        "{\"from\":\"A1B2C3\",\"dir\":0,\"closed\":5", "{\"from\":\"A1B2C3\",\"dir\":0,\"closed\":5}x",
        "{\"from\":\"A1B2C3\",\"dir\":0}", "{\"from\":\"A1B2C3\",\"dir\":0,\"closed\":0000000000000000000000000000000000005}" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) assert(!pos_share_parse(bad[i], strlen(bad[i]), &r));
}

static void rules(void) {
    const pos_share_local_t idle = { 0 };
    const pos_share_local_t mine = { .dir = 1, .own_move = true }, fresh = { .dir = 1, .own_move = true, .just_sent = true };
    const pos_share_local_t heard = { .dir = 1 }, following = { .dir = 1, .follows = true }, unsent = { .unsent = true };
    assert(pos_share_decide(&idle, false, false, 1) == POS_SHARE_MOVE);          /* l'autre lance le volet */
    assert(pos_share_decide(&idle, false, false, 0) == POS_SHARE_STOP);          /* il l'arrete */
    assert(pos_share_decide(&following, false, false, 0) == POS_SHARE_STOP);
    assert(pos_share_decide(&following, false, false, 1) == POS_SHARE_FIX);
    assert(pos_share_decide(&following, false, false, -1) == POS_SHARE_MOVE);    /* il change de sens */
    assert(pos_share_decide(&heard, false, false, 1) == POS_SHARE_IGNORE);       /* les deux ont entendu la telecommande : chacun suit */
    assert(pos_share_decide(&heard, false, false, 0) == POS_SHARE_STOP);         /* STOP entendu par l'autre seulement */
    assert(pos_share_decide(&mine, false, false, 0) == POS_SHARE_STOP);          /* l'autre arrete notre mouvement */
    assert(pos_share_decide(&mine, false, false, 1) == POS_SHARE_IGNORE);
    assert(pos_share_decide(&fresh, false, false, 0) == POS_SHARE_IGNORE);       /* annonce partie avant notre ordre */
    assert(pos_share_decide(&unsent, false, false, 0) == POS_SHARE_IGNORE);      /* mouvement fait hors connexion : le notre est plus recent */
    assert(pos_share_decide(&unsent, false, false, 1) == POS_SHARE_IGNORE);
    assert(pos_share_decide(&idle, true, false, 0) == POS_SHARE_STOP);           /* notre echo, dans l'ordre du broker */
    assert(pos_share_decide(&mine, true, false, 0) == POS_SHARE_IGNORE);         /* notre ancien arret ne coupe pas le nouvel ordre */
    assert(pos_share_decide(&idle, true, false, 1) == POS_SHARE_IGNORE);
    assert(pos_share_decide(&idle, false, true, 0) == POS_SHARE_STOP);           /* position retenue, lue a la connexion */
    assert(pos_share_decide(&mine, false, true, 0) == POS_SHARE_IGNORE);         /* la meme, relue pendant notre mouvement */
    assert(pos_share_decide(&heard, false, true, 0) == POS_SHARE_IGNORE);
}

/* Deux boitiers entendent le meme STOP et annoncent chacun leur estimation. Le broker garde un ordre, et chacun relit
 * les deux messages dans cet ordre : ils finissent sur la meme valeur. */
static void same_stop(void) {
    const int sent[2] = { 480, 510 };
    for (int first = 0; first < 2; first++) {
        int closed[2] = { sent[0], sent[1] };
        for (int k = 0; k < 2; k++) {
            const int author = k ? !first : first;
            for (int box = 0; box < 2; box++) {
                const pos_share_local_t l = { 0 };
                if (pos_share_decide(&l, box == author, false, 0) == POS_SHARE_STOP) closed[box] = sent[author];
            }
        }
        assert(closed[0] == closed[1] && closed[0] == sent[!first]);
    }
}

int main(void) { text(); rules(); same_stop(); puts("position partagee : texte, regles et arret entendu par les deux OK"); return 0; }
