#pragma once
/* rx_stream : l'ecoute continue de la Super (S3), sur l'anneau DMA de la capture RMT.
 *
 * Pourquoi. Jusqu'a la 0.2.22, chaque fenetre d'ecoute de 250 ms (radio.c) repartait de zero :
 * reglage de la puce, SIDLE en fin de fenetre, re-armement du RMT, file videe. Une rafale de
 * telecommande (une trame de 78 symboles toutes les ~110 ms) a cheval sur deux fenetres etait
 * jetee, et chaque fenetre ne rendait qu'une trame au plus. La confirmation (rx_confirm, #39)
 * demande deux trames identiques : sur un appui court, la seconde manquait souvent. Constate le
 * 2026-12-21 sur une Super v1.1 : « ca capte mais pas tout le temps ».
 *
 * Ce que fait l'unite. Le DMA de reception est un ANNEAU (le dernier descripteur pointe sur le
 * premier, esp_driver_dma/src/gdma_link.c, v6.1) : il n'y a pas besoin de re-armer tant que la
 * reception dure. L'unite suit la position absolue des symboles ecrits (head) et le debut de ceux
 * qui n'ont pas encore donne de trame (consumed). A chaque evenement, elle recopie la partie non
 * consommee de l'anneau a plat, et la decode : une trame coupee au bord d'un descripteur se
 * complete donc a l'evenement suivant, et une fenetre d'ecoute qui se termine ne jette rien.
 *
 * Protection #39 intacte. Une trame rendue CONSOMME tous les symboles decodes : la suivante ne se
 * decode que sur des symboles recus APRES. Deux trames confirmees viennent donc toujours de deux
 * emissions distinctes, jamais du meme signal decode deux fois.
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC avec le vrai decodeur et la vraie
 * confirmation, sur des rafales simulees, cf firmware/test/rx-stream. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "keeloq_decode.h"
#include "rx_decoders.h"

/* Profondeur de la file des evenements de reception (cc1101.c, xQueueCreate). Elle borne l'AVANCE
 * du DMA sur le dernier evenement traite : avec k evenements en attente, le DMA a deja ecrit k
 * descripteurs apres head, et ecrit le suivant. Ces descripteurs ecrasent les plus VIEUX de l'anneau :
 * la zone sure n'est donc que cap - node x (profondeur + 1). Au-dela de la profondeur, un evenement
 * est perdu, et la perte re-arme tout (cc1101.c). Une seule definition, pour la file et la zone. */
#define RX_EVENT_QUEUE_DEPTH 8

/* Flux tres frequent (radio secondaire sans DMA, un evenement par demi-bloc RMT) : on ne decode que
 * tous les RX_SEC_DECODE_EVENTS evenements (et a chaque fin de reception), voir rx_stream_note. */
#define RX_SEC_DECODE_EVENTS 4
/* Canal d'une radio secondaire : RX_SEC_MEM_BLOCKS blocs de memoire RMT (ping-pong d'un demi), et son
 * anneau. Partages par cc1101.c et le banc firmware/test/rx-stream : les memes dimensions des deux cotes. */
#define RX_SEC_MEM_BLOCKS 3
#define RX_SEC_RING_SYMBOLS KEELOQ_CAP_SYMBOLS

typedef struct {
    size_t   cap;        /* symboles de l'anneau */
    size_t   node;       /* symboles d'un descripteur */
    size_t   span;       /* symboles surs derriere head : cap - node x (profondeur de file + 1) */
    uint64_t head;       /* symboles ecrits depuis l'armement, en position absolue */
    uint64_t consumed;   /* debut absolu des symboles qui n'ont pas encore donne de trame */
    /* Compteurs pour le diagnostic (DIAG ECOUTE), remis a zero par l'appelant quand il veut. */
    uint32_t frames;     /* trames rendues (>= 64 bits) */
    uint32_t partials;   /* decodages qui ont trouve une entete mais moins de 64 bits */
    uint32_t overruns;   /* evenements perdus : la position n'est plus sure, on repart de head */
    size_t   last_len;   /* symboles decodes au dernier evenement (recopies a plat dans work) */
    bool     continuous; /* l'anneau continue d'une reception a l'autre (rx_stream_set_continuous) */
    bool     final_pending; /* anneau continu : une trame vient d'etre rendue, le reliquat deja recu reste a
                             * decoder tout de suite (rx_stream_decode_pending) */
    bool     pending_final; /* ce reliquat est-il definitif (la trame venait d'une fin de reception) */
} rx_stream_t;

/* Repart d'un anneau vide (armement, ou re-armement apres la fin d'une reception). queue_depth : la
 * profondeur de la file des evenements (RX_EVENT_QUEUE_DEPTH), qui borne l'avance du DMA. Les
 * compteurs de diagnostic sont gardes. */
void rx_stream_reset(rx_stream_t *s, size_t cap, size_t node, size_t queue_depth);

/* Anneau CONTINU : l'ecriture ne repart pas de 0 a une fin de reception (le canal est re-arme tout
 * de suite, sans vider l'anneau, pour ne pas perdre le debut de la trame suivante). Une fin de
 * reception rend alors seulement definitif ce qui precede : consomme, sans remise a zero. */
static inline void rx_stream_set_continuous(rx_stream_t *s, bool on) { s->continuous = on; }

/* Des evenements ont ete perdus (file pleine) : les symboles d'avant ne sont plus surs. */
void rx_stream_overrun(rx_stream_t *s);

/* Les decodeurs actifs sur un flux (une radio), essayes dans l'ordre (rx_decoders.h). */
typedef struct {
    const rx_decoder_desc_t *dec[RX_DEC_COUNT];
    int n;
} rx_stream_decoders_t;

/* Evenement de reception : les symboles [off, off + num) de l'anneau `ring` viennent d'etre ecrits
 * (off en symboles depuis le debut de l'anneau ; num peut deborder la fin, il continue au debut).
 * is_last : la reception est finie (silence) ; l'appelant re-arme, et l'anneau repart de 0 (deja
 * fait ici). Decode les symboles non consommes et surs (span), recopies a plat dans `work` (cap
 * symboles au moins). Une repetition qui s'arrete faute de donnees est EN COURS : elle ne compte pas
 * dans la trame et reste a decoder, sauf sur is_last. Rend le nombre de bits : >= 64, une trame, et
 * ses repetitions completes sont consommees ; sinon < 64. */
int rx_stream_event(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work, size_t off, size_t num,
                    bool is_last, char *out, int max_bits, int *te);

/* Comme rx_stream_event, pour plusieurs protocoles sur le meme flux (une radio 433 entend Somfy et
 * CAME) : chaque decodeur de `decs` lit les memes symboles, le premier qui rend une trame la donne
 * (*which = son rang dans decs) et consomme jusqu'a sa fin. Rend le nombre de bits de la trame, ou
 * < cmp_bits. Deux telecommandes de protocoles differents au meme instant : la trame la plus
 * tardive des deux peut faire perdre la plus ancienne (meme consommation) ; c'est accepte. */
int rx_stream_event_decs(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work, size_t off, size_t num,
                         bool is_last, const rx_stream_decoders_t *decs, int *which,
                         char *out, int max_bits, int *te);

/* Les deux moities de rx_stream_event_decs, pour un flux tres frequent (radio 433 sans DMA, un
 * evenement tous les quelques symboles dans le bruit) : rx_stream_note suit l'evenement sans le
 * decoder, rx_stream_decode decode ce qui est sur et non consomme. L'appelant decode au moins tous
 * les `span` symboles (sinon les plus vieux sont perdus) et a chaque fin de reception (is_last). */
void rx_stream_note(rx_stream_t *s, size_t off, size_t num);
int rx_stream_decode(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work, bool is_last,
                     const rx_stream_decoders_t *decs, int *which, char *out, int max_bits, int *te);

/* Anneau continu : apres une trame rendue, decode le reliquat DEJA recu sans attendre d'evenement (ni
 * le paquet suivant, ni une fin de reception). Un decodage ne rend qu'une trame ; une reception en
 * porte souvent plusieurs (Somfy : la trame et sa repetition, 27 ms apres). Sans ceci, la suivante
 * attendait un paquet de plus et pouvait sortir de la zone sure (revue Codex de la PR #200). Rend
 * comme rx_stream_decode ; < 1 quand il n'y a plus rien. */
int rx_stream_decode_pending(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work,
                             const rx_stream_decoders_t *decs, int *which, char *out, int max_bits, int *te);

