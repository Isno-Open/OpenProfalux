/* Banc du decoupage DMA de l'ecoute (rx_dma.h), sur PC. Voir README.md.
 *
 * Rejoue, pour chaque alignement DMA possible, ce que fait l'ESP-IDF v6.1 avec les valeurs que le
 * firmware compile (rx_dma.h, rx_frames.h engendre depuis profiles.json) :
 *  - rmt_rx_init_dma_link : nombre de descripteurs = esp_dma_calculate_node_count(
 *    mem_block_symbols * 4, alignement, DMA_DESCRIPTOR_BUFFER_MAX_SIZE), au moins 2 ;
 *  - rmt_receive : buffer aligne, partage en parts egales, la derniere prenant le reste.
 * Puis exige que chaque part tienne dans la plus courte trame declaree. Le temoin integre rejoue
 * l'ancien reglage (mem_block_symbols = 1024) et exige qu'il soit refuse. */
#include <stdbool.h>
#include <stdio.h>
#include "rx_dma.h"

static int g_fail = 0;
static void check(bool ok, const char *name) {
    printf(ok ? "  ok   %s\n" : "  FAIL %s\n", name);
    if (!ok) g_fail++;
}

#define ALIGN_DOWN(x, a) ((x) & ~((size_t)(a) - 1))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

/* esp_driver_dma/src/esp_dma_utils.c, esp_dma_calculate_node_count (v6.1). */
static size_t idf_node_count(size_t buffer_size, size_t alignment, size_t max_per_node) {
    max_per_node &= ~(alignment - 1);
    return (buffer_size + max_per_node - 1) / max_per_node;
}

typedef struct { size_t nodes, part_max_symbols; bool fits_dma; } split_t;

/* Le decoupage que l'IDF fait du buffer de l'ecoute, pour un mem_block_symbols et un alignement. */
static split_t idf_split(size_t mem_block_symbols, size_t align) {
    split_t s = {0};
    /* rmt_rx_init_dma_link : alignement = MAX(interne, externe), ici `align`. */
    s.nodes = MAX((size_t)2, idf_node_count(mem_block_symbols * RX_SYMBOL_BYTES, align, DMA_DESCRIPTOR_BUFFER_MAX_SIZE));
    /* rmt_receive : buffer en RAM interne, aligne sur MAX(taille d'un symbole, alignement DMA). */
    size_t mem_align = MAX(RX_SYMBOL_BYTES, align);
    size_t buf = ALIGN_DOWN((size_t)RX_CAP_SYMBOLS * RX_SYMBOL_BYTES, mem_align);
    s.fits_dma = buf <= s.nodes * ALIGN_DOWN((size_t)DMA_DESCRIPTOR_BUFFER_MAX_SIZE, mem_align);
    size_t per = ALIGN_DOWN(buf / s.nodes, mem_align);
    size_t last = buf - per * (s.nodes - 1);
    s.part_max_symbols = MAX(per, last) / RX_SYMBOL_BYTES;
    return s;
}

int main(void) {
    printf("Banc rx_dma : buffer %u symboles, plus courte trame declaree %u symboles, "
           "DMA_DESCRIPTOR_BUFFER_MAX_SIZE %u\n", (unsigned)RX_CAP_SYMBOLS, (unsigned)RX_FRAME_SYMBOLS_MIN,
           (unsigned)DMA_DESCRIPTOR_BUFFER_MAX_SIZE);
    printf("  reglage compile : %u descripteurs de %u symboles, mem_block_symbols %u\n",
           (unsigned)RX_DMA_NODES, (unsigned)RX_DMA_NODE_SYMBOLS, (unsigned)RX_DMA_MEM_BLOCK_SYMBOLS);

    char name[160];
    for (size_t a = 1; a <= RX_DMA_ALIGN_MAX; a <<= 1) {
        split_t s = idf_split(RX_DMA_MEM_BLOCK_SYMBOLS, a);
        snprintf(name, sizeof name, "alignement %2u : %u descripteurs (attendu %u)", (unsigned)a,
                 (unsigned)s.nodes, (unsigned)RX_DMA_NODES);
        check(s.nodes == RX_DMA_NODES, name);
        snprintf(name, sizeof name, "alignement %2u : le buffer tient dans les descripteurs", (unsigned)a);
        check(s.fits_dma, name);
        snprintf(name, sizeof name, "alignement %2u : plus grande part %u symboles <= trame %u", (unsigned)a,
                 (unsigned)s.part_max_symbols, (unsigned)RX_FRAME_SYMBOLS_MIN);
        check(s.part_max_symbols <= RX_FRAME_SYMBOLS_MIN, name);
    }

    /* Temoin integre : le reglage de la 0.2.22 (mem_block_symbols = buffer) doit etre refuse par la
     * meme regle, sinon le banc ne sait pas voir le defaut qu'il garde. */
    split_t old = idf_split(RX_CAP_SYMBOLS, 4);
    snprintf(name, sizeof name, "temoin 0.2.22 : %u descripteurs de %u symboles, refuse", (unsigned)old.nodes,
             (unsigned)old.part_max_symbols);
    check(old.part_max_symbols > RX_FRAME_SYMBOLS_MIN, name);

    printf(g_fail ? "ECHEC : %d controle(s)\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
