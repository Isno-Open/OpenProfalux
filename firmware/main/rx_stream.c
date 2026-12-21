/* rx_stream : voir rx_stream.h. */
#include "rx_stream.h"
#include <string.h>

void rx_stream_reset(rx_stream_t *s, size_t cap, size_t node) {
    s->cap = cap; s->node = node; s->head = 0; s->consumed = 0;
}

void rx_stream_overrun(rx_stream_t *s) {
    s->consumed = s->head;
    s->overruns++;
}

int rx_stream_event(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work, size_t off, size_t num,
                    bool is_last, char *out, int max_bits, int *te) {
    /* Position absolue du debut de l'evenement. L'evenement suit le precedent (off >= position
     * dans l'anneau) ; s'il commence AVANT, l'anneau a reboucle entre les deux. */
    size_t pos = (size_t)(s->head % s->cap);
    uint64_t start = s->head - pos + off;
    if (off < pos) start += s->cap;
    if (start + num > s->head) s->head = start + num;

    /* Symboles surs : l'anneau entier moins le descripteur que le DMA est peut-etre en train
     * d'ecraser. Ce qui est plus vieux est perdu, quoi qu'il arrive. */
    uint64_t oldest = s->head > s->cap - s->node ? s->head - (s->cap - s->node) : 0;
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
        r = keeloq_decode_tail(work, n, out, max_bits, te, &keep);
        /* Trame rendue : ses repetitions completes sont consommees ; une repetition encore en cours
         * de reception (keep < n) est gardee pour le decodage suivant. */
        if (r >= 64) { s->consumed = from + keep; s->frames++; }
        else if (r >= 1) s->partials++;
    }
    if (is_last) rx_stream_reset(s, s->cap, s->node);
    return r;
}
