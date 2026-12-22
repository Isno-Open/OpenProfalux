/*
 * rx_dma.h : decoupage DMA de la capture RMT de l'ecoute (S3), deduit du catalogue des protocoles.
 *
 * ⚠️ Avec le DMA, mem_block_symbols ne reserve AUCUNE memoire RMT (un bloc, toujours) : il ne sert
 * qu'a compter les descripteurs DMA (esp_driver_rmt/src/rmt_rx.c, ESP-IDF v6.1,
 * rmt_rx_init_dma_link : esp_dma_calculate_node_count(mem_block_symbols * 4, alignement,
 * DMA_DESCRIPTOR_BUFFER_MAX_SIZE), au moins 2). rmt_receive partage ensuite le buffer a parts egales
 * entre ces descripteurs, et en en_partial_rx le pilote ne previent qu'a CHAQUE DESCRIPTEUR PLEIN,
 * ou apres un silence de signal_range_max_ns (32 ms).
 *
 * Avec mem_block_symbols = 1024, cela faisait 2 descripteurs de 512 symboles. Une rafale Profalux,
 * c'est 78 symboles par trame toutes les ~110 ms, avec 16 a 23 ms entre trames, donc jamais 32 ms :
 * une fenetre d'ecoute de 250 ms (radio.c) voyait ~180 symboles, n'atteignait jamais 512, et la
 * fenetre suivante re-armait et jetait tout. Constate sur une Super v1.1 le 2026-12-21 (0.2.22) : le
 * RSSI montait a chaque appui, mais ni trame ni ligne « DIAG RX ».
 *
 * Regle : un descripteur ne depasse pas la plus courte trame que le catalogue declare
 * (RX_FRAME_SYMBOLS_MIN, engendre depuis profiles.json par tools/gen_rx_frames.py). On prend le
 * plus petit nombre de descripteurs, en puissance de deux, qui la respecte : le buffer (une
 * puissance de deux de symboles) se partage alors en parts egales, quel que soit l'alignement.
 *
 * Unite sans dependance a l'IDF hors DMA_DESCRIPTOR_BUFFER_MAX_SIZE : le banc
 * firmware/test/rx-dma la compile sur PC, et y rejoue le decoupage exact de l'IDF.
 */
#pragma once
#include <stddef.h>
#include "keeloq_decode.h"   /* KEELOQ_CAP_SYMBOLS, kq_sym_t (meme disposition que rmt_symbol_word_t) */
#include "rx_frames.h"       /* RX_FRAME_SYMBOLS_MIN, ENGENDRE depuis profiles.json */
#ifndef DMA_DESCRIPTOR_BUFFER_MAX_SIZE
#include "hal/dma_types.h"   /* le banc PC la passe en -D, lue dans le meme en-tete de l'IDF */
#endif

/* Buffer de l'ecoute, en symboles : celui que cc1101.c alloue et passe a rmt_receive. */
#define RX_CAP_SYMBOLS KEELOQ_CAP_SYMBOLS
#define RX_SYMBOL_BYTES sizeof(kq_sym_t)

/* Plus grand alignement DMA envisage pour le buffer (octets). Le pilote aligne chaque part sur
 * l'alignement du DMA ; des parts multiples de cette valeur restent egales pour tout alignement
 * inferieur. Le banc rejoue le decoupage pour chaque puissance de deux jusqu'a elle. */
#define RX_DMA_ALIGN_MAX 64

/* Plus petit nombre de descripteurs (puissance de deux, 2 a 64) dont la part tient dans f symboles ;
 * 0 si aucun : la trame declaree est plus courte que la plus petite part possible. */
#define RX_DMA_NODES_FOR(f) \
    ((f) >= RX_CAP_SYMBOLS / 2  ? 2  : (f) >= RX_CAP_SYMBOLS / 4  ? 4  : \
     (f) >= RX_CAP_SYMBOLS / 8  ? 8  : (f) >= RX_CAP_SYMBOLS / 16 ? 16 : \
     (f) >= RX_CAP_SYMBOLS / 32 ? 32 : (f) >= RX_CAP_SYMBOLS / 64 ? 64 : 0)
#define RX_DMA_NODES RX_DMA_NODES_FOR(RX_FRAME_SYMBOLS_MIN)
#define RX_DMA_NODE_SYMBOLS (RX_DMA_NODES ? RX_CAP_SYMBOLS / RX_DMA_NODES : 0)

/* mem_block_symbols a donner au canal : juste au-dessus de (RX_DMA_NODES - 1) descripteurs pleins,
 * pour que le compte de l'IDF tombe sur RX_DMA_NODES quel que soit l'alignement (1 a 64 octets). */
#define RX_DMA_MEM_BLOCK_SYMBOLS \
    ((((RX_DMA_NODES - 1) * (size_t)DMA_DESCRIPTOR_BUFFER_MAX_SIZE) / RX_SYMBOL_BYTES + 2) & ~(size_t)1)

/* Le compte de descripteurs de l'IDF (esp_dma_calculate_node_count), pour un alignement a. */
#define RX_DMA_IDF_NODES(a) \
    ((RX_DMA_MEM_BLOCK_SYMBOLS * RX_SYMBOL_BYTES + ((size_t)DMA_DESCRIPTOR_BUFFER_MAX_SIZE & ~((size_t)(a) - 1)) - 1) \
     / ((size_t)DMA_DESCRIPTOR_BUFFER_MAX_SIZE & ~((size_t)(a) - 1)))

/* La construction REFUSE une declaration que le decoupage ne sait pas tenir. */
_Static_assert(RX_DMA_NODES != 0,
               "profiles.json declare une trame (rx.frame_symbols) plus courte que la plus petite part DMA possible");
_Static_assert(RX_CAP_SYMBOLS % RX_DMA_NODES == 0, "le buffer de l'ecoute se partage en parts egales");
_Static_assert(RX_DMA_NODE_SYMBOLS <= RX_FRAME_SYMBOLS_MIN,
               "une part DMA depasse la plus courte trame declaree : elle la garderait sans la rendre");
_Static_assert((RX_DMA_NODE_SYMBOLS * RX_SYMBOL_BYTES) % RX_DMA_ALIGN_MAX == 0,
               "les parts doivent rester egales pour tout alignement DMA");
_Static_assert(RX_DMA_IDF_NODES(1) == RX_DMA_NODES && RX_DMA_IDF_NODES(RX_DMA_ALIGN_MAX) == RX_DMA_NODES,
               "le compte de descripteurs de l'IDF ne tombe pas sur RX_DMA_NODES");
