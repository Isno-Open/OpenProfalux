/* rx_stream : voir rx_stream.h. */
#include "rx_stream.h"
#include <string.h>

void rx_stream_reset(rx_stream_t *s, size_t cap, size_t node, size_t queue_depth) {
    s->cap = cap; s->node = node; s->head = 0; s->consumed = 0;
    size_t ahead = node * (queue_depth + 1);   /* descripteurs que le DMA a pu ecrire apres head */
    s->span = cap > ahead ? cap - ahead : 0;
}

void rx_stream_overrun(rx_stream_t *s) {
    s->consumed = s->head;
    s->overruns++;
}

int rx_stream_event(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work, size_t off, size_t num,
                    bool is_last, char *out, int max_bits, int *te) {
    /* Un evenement commence la ou le precedent finit. Sinon, un evenement a ete perdu sans etre
     * signale : ce qui precede n'est plus sur, on repart de celui-ci. Seules comptent les positions
     * modulo l'anneau et l'ecart consumed..head : head peut donc reculer d'un tour sans dommage. */
    size_t pos = (size_t)(s->head % s->cap);
    uint64_t start = s->head - pos + off;
    if (start != s->head) { s->consumed = start; s->overruns++; }
    s->head = start + num;

    /* Symboles surs : ceux que le DMA n'a pas pu ecraser, meme avec la file pleine (voir
     * RX_EVENT_QUEUE_DEPTH). Ce qui est plus vieux est perdu, quoi qu'il arrive. Sans cette marge, une
     * trame pas encore signalee pouvait etre lue dans un vieux descripteur ecrase, rendue une premiere
     * fois, puis une seconde a son vrai evenement : une seule emission confirmee (#39 cassee). */
    uint64_t oldest = s->head > s->span ? s->head - s->span : 0;
    uint64_t from = s->consumed > oldest ? s->consumed : oldest;
    size_t n = (size_t)(s->head - from);
    int r = -4;
    s->last_len = n;
    if (n > 0) {
        size_t at = (size_t)(from % s->cap);
        size_t first = n < s->cap - at ? n : s->cap - at;
        memcpy(work, ring + at, first * sizeof *work);
        if (n > first) memcpy(work + first, ring, (n - first) * sizeof *work);
        size_t keep = n;
        r = keeloq_decode_tail(work, n, out, max_bits, te, is_last, &keep);
        /* Trame rendue : ses repetitions completes sont consommees ; une repetition encore en cours
         * de reception (keep < n) est gardee pour le decodage suivant. */
        if (r >= 64) { s->consumed = from + keep; s->frames++; }
        else if (r >= 1) s->partials++;
    }
    if (is_last) { s->head = 0; s->consumed = 0; }   /* re-armement : l'anneau repart de 0 */
    return r;
}
