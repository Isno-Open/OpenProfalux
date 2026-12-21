/* rx_stream : voir rx_stream.h. */
#include "rx_stream.h"
#include <string.h>

void rx_stream_reset(rx_stream_t *s, size_t cap, size_t node, size_t queue_depth) {
    s->cap = cap; s->node = node; s->head = 0; s->consumed = 0;   /* continuous : garde par l'appelant */
    size_t ahead = node * (queue_depth + 1);   /* descripteurs que le DMA a pu ecrire apres head */
    s->span = cap > ahead ? cap - ahead : 0;
}

void rx_stream_overrun(rx_stream_t *s) {
    s->consumed = s->head;
    s->overruns++;
}

int rx_stream_event(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work, size_t off, size_t num,
                    bool is_last, char *out, int max_bits, int *te) {
    const rx_stream_decoders_t keeloq = { { rx_decoder(RX_DEC_KEELOQ) }, 1 };
    int which = 0;
    return rx_stream_event_decs(s, ring, work, off, num, is_last, &keeloq, &which, out, max_bits, te);
}

int rx_stream_event_decs(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work, size_t off, size_t num,
                         bool is_last, const rx_stream_decoders_t *decs, int *which,
                         char *out, int max_bits, int *te) {
    rx_stream_note(s, off, num);
    return rx_stream_decode(s, ring, work, is_last, decs, which, out, max_bits, te);
}

void rx_stream_note(rx_stream_t *s, size_t off, size_t num) {
    /* Un evenement commence la ou le precedent finit. Sinon, un evenement a ete perdu sans etre
     * signale : ce qui precede n'est plus sur, on repart de celui-ci. Seules comptent les positions
     * modulo l'anneau et l'ecart consumed..head : head peut donc reculer d'un tour sans dommage. */
    size_t pos = (size_t)(s->head % s->cap);
    uint64_t start = s->head - pos + off;
    if (start != s->head) { s->consumed = start; s->overruns++; }
    s->head = start + num;
}

int rx_stream_decode_pending(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work,
                             const rx_stream_decoders_t *decs, int *which, char *out, int max_bits, int *te) {
    if (!s->final_pending) return -4;
    s->final_pending = false;
    *which = -1;
    return rx_stream_decode(s, ring, work, s->pending_final, decs, which, out, max_bits, te);
}

int rx_stream_decode(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work, bool is_last,
                     const rx_stream_decoders_t *decs, int *which, char *out, int max_bits, int *te) {
    /* Symboles surs : ceux que le DMA n'a pas pu ecraser, meme avec la file pleine (voir
     * RX_EVENT_QUEUE_DEPTH). Ce qui est plus vieux est perdu, quoi qu'il arrive. Sans cette marge, une
     * trame pas encore signalee pouvait etre lue dans un vieux descripteur ecrase, rendue une premiere
     * fois, puis une seconde a son vrai evenement : une seule emission confirmee (#39 cassee). */
    uint64_t oldest = s->head > s->span ? s->head - s->span : 0;
    uint64_t from = s->consumed > oldest ? s->consumed : oldest;
    size_t n = (size_t)(s->head - from);
    int r = -4;
    bool found = false;
    s->last_len = n;
    if (n > 0) {
        size_t at = (size_t)(from % s->cap);
        size_t first = n < s->cap - at ? n : s->cap - at;
        memcpy(work, ring + at, first * sizeof *work);
        if (n > first) memcpy(work + first, ring, (n - first) * sizeof *work);
        int partial = 0;   /* meilleure partielle lue, pour le diagnostic */
        for (int d = 0; d < decs->n && !found; d++) {
            const rx_decoder_desc_t *dec = decs->dec[d];
            size_t keep = n;
            int rd = dec->decode(work, n, out, max_bits, te, is_last, &keep);
            /* Trame rendue : ses symboles sont consommes ; ce qui la suit, ou une trame encore en
             * cours de reception (keep < n), est garde pour le decodage suivant. */
            if (rd >= dec->cmp_bits) { s->consumed = from + keep; s->frames++; *which = d; r = rd; found = true; }
            else if (rd > partial) partial = rd;
        }
        if (!found && partial >= 1) { s->partials++; r = partial; }
    }
    if (is_last) {
        if (!s->continuous) { s->head = 0; s->consumed = 0; }   /* re-armement : l'anneau repart de 0 */
        else if (!found) { s->consumed = s->head; }   /* ce qui precede est definitif */
    }
    /* Anneau continu : une trame rendue laisse peut-etre une autre trame complete juste derriere. */
    if (s->continuous && found) { s->final_pending = true; s->pending_final = is_last; }
    return r;
}
