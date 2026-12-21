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

typedef struct {
    size_t   cap;        /* symboles de l'anneau */
    size_t   node;       /* symboles d'un descripteur : celui en cours d'ecriture n'est pas sur */
    uint64_t head;       /* symboles ecrits depuis l'armement, en position absolue */
    uint64_t consumed;   /* debut absolu des symboles qui n'ont pas encore donne de trame */
    /* Compteurs pour le diagnostic (DIAG ECOUTE), remis a zero par l'appelant quand il veut. */
    uint32_t frames;     /* trames rendues (>= 64 bits) */
    uint32_t partials;   /* decodages qui ont trouve une entete mais moins de 64 bits */
    uint32_t overruns;   /* evenements perdus : la position n'est plus sure, on repart de head */
    size_t   last_len;   /* symboles decodes au dernier evenement (recopies a plat dans work) */
} rx_stream_t;

/* Repart d'un anneau vide (armement, ou re-armement apres la fin d'une reception). Les compteurs
 * de diagnostic sont gardes. */
void rx_stream_reset(rx_stream_t *s, size_t cap, size_t node);

/* Des evenements ont ete perdus (file pleine) : les symboles d'avant ne sont plus surs. */
void rx_stream_overrun(rx_stream_t *s);

/* Evenement de reception : les symboles [off, off + num) de l'anneau `ring` viennent d'etre ecrits
 * (off en symboles depuis le debut de l'anneau ; num peut deborder la fin, il continue au debut).
 * is_last : la reception est finie (silence) ; l'appelant re-arme, et l'anneau repart de 0 (deja
 * fait ici). Decode les symboles non consommes, recopies a plat dans `work` (cap symboles au moins).
 * Rend le nombre de bits : >= 64, une trame, et ses symboles sont consommes ; sinon < 64. */
int rx_stream_event(rx_stream_t *s, const kq_sym_t *ring, kq_sym_t *work, size_t off, size_t num,
                    bool is_last, char *out, int max_bits, int *te);
