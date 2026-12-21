#pragma once
/* rx_decoders : les decodeurs de l'ecoute permanente, au niveau des symboles RMT.
 *
 * Un decodeur par protocole recu, avec une signature commune, celle de keeloq_decode_tail : il lit
 * les symboles d'un flux encore en cours de reception (rx_stream.c) et dit jusqu'ou consommer.
 *  - KeeLoq (Profalux, Eveno, NeoSol) : keeloq_decode.c ;
 *  - Somfy RTS : en miroir de l'encodeur somfy_rts_tx_pulses (somfy_rts.c), durees de somfy_rts.h,
 *    somme de controle verifiee par somfy_rts_unpack ;
 *  - CAME TOP-432 (code fixe) : en miroir de came_tx_build_frame (came_frame.c), durees de came_tx.h.
 * Les constantes de protocole restent dans leur moteur (somfy_rts.h, came_tx.h), comme le veut le
 * _contract de profiles.json. Le catalogue dit QUEL decodeur ecoute sur QUELLE bande (rx.decoder,
 * tools/gen_rx_frames.py) ; les noms ci-dessous sont ceux qu'il emploie.
 *
 * Contrat commun de decode :
 *   raw/n     : symboles du flux, recopies a plat ;
 *   out       : bits '0'/'1' de la trame rendue (ordre propre au protocole, voir chaque decodeur) ;
 *   final     : la reception est finie (silence) ; sinon une trame coupee par la fin des donnees est
 *               EN COURS : elle n'est pas rendue, et *keep_from dit ou la reprendre ;
 *   keep_from : index du premier symbole a garder pour le decodage suivant (n = tout consommer). Une
 *               trame rendue n'est jamais gardee : une meme emission ne donne pas deux trames (#39).
 *   rend le nombre de bits : >= cmp_bits = une trame ; de 1 a cmp_bits - 1 = partielle ; < 1 = rien.
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC, cf firmware/test/rx-decoders. */
#include <stdbool.h>
#include <stddef.h>
#include "keeloq_decode.h"

/* L'ordre fixe les valeurs ENGENDREES dans rx_frames.h (RX_DEC_<NOM>) : le generateur refuse un
 * nom de decodeur que cette liste ne porte pas, et le compilateur un RX_DEC_ inconnu. */
/* Noms des decodeurs au catalogue (profiles.json, rx.decoder) : declares une fois, ici. */
#define RX_DEC_NAME_KEELOQ      "keeloq"
#define RX_DEC_NAME_SOMFY_RTS   "somfy-rts"
#define RX_DEC_NAME_CAME_TOP432 "came-top432"

typedef enum {
    RX_DEC_KEELOQ = 0,
    RX_DEC_SOMFY_RTS,
    RX_DEC_CAME_TOP432,
    RX_DEC_COUNT
} rx_decoder_t;

typedef int (*rx_decode_fn)(const kq_sym_t *raw, size_t n, char *out, int max_bits, int *out_te,
                            bool final, size_t *keep_from);

typedef struct {
    const char  *name;        /* nom du catalogue (profiles.json, rx.decoder) */
    int          frame_bits;  /* bits d'une trame complete */
    int          cmp_bits;    /* bits que la confirmation compare (#39), et seuil d'une trame rendue */
    bool         fixed_code;  /* code fixe : rien ne distingue deux appuis, la confirmation prend la fenetre courte */
    rx_decode_fn decode;
} rx_decoder_desc_t;

/* Description du decodeur d, ou NULL hors borne. */
const rx_decoder_desc_t *rx_decoder(int d);

/* Les decodeurs, exposes pour les bancs. Somfy : 56 bits du fil (octets obscurcis, poids fort en
 * tete), deja valides par la somme de controle ; somfy_rts_unpack en tire les champs. CAME : les 12
 * bits du code, poids fort en tete. */
int rx_decode_keeloq(const kq_sym_t *raw, size_t n, char *out, int max_bits, int *out_te, bool final, size_t *keep_from);
int rx_decode_somfy_rts(const kq_sym_t *raw, size_t n, char *out, int max_bits, int *out_te, bool final, size_t *keep_from);
int rx_decode_came_top432(const kq_sym_t *raw, size_t n, char *out, int max_bits, int *out_te, bool final, size_t *keep_from);

/* Champs d'une trame rendue par le decodeur d, pour le journal RF : identite de la telecommande,
 * bouton, code tournant. *has_rolling = false pour un code fixe (CAME) : rien ne distingue alors deux
 * appuis, l'appelant prend le numero de serie de la confirmation (rx_confirm.series). false si la
 * trame ne se relit pas. KeeLoq : serial 28 bits, bouton 4 bits, code 32 bits (ordre du fil, LSB). */
bool rx_decoder_fields(int d, const char *bits, uint32_t *id, uint8_t *button, uint32_t *rolling, bool *has_rolling);
