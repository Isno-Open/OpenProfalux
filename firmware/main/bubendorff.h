/*
 * bubendorff.h : codec PUR des volets Bubendorff radio 868,95 MHz (OOK, code tournant).
 *
 * Aucune dependance ESP-IDF : teste sur PC, cf firmware/test/bubendorff. L'emission est dans
 * bubendorff_tx. Description de la trame et de l'enrolement : docs/BUBENDORFF.md.
 *
 * ETAT : trame et code tournant verifies par le calcul. RIEN n'a encore ete essaye sur un volet.
 */
#ifndef BUBENDORFF_H
#define BUBENDORFF_H

#include <stdbool.h>
#include <stdint.h>

#define BUB_FREQ_KHZ        868950
#define BUB_CHIP_US         400       /* 2500 bauds */
#define BUB_FRAME_BYTES     15
#define BUB_COUNTER_PERIOD  0xC8F4u   /* le code tournant reboucle apres ce nombre d'appuis */

/* Une source fait 16 bits, precedes de l'octet 01 : c'est l'identite de l'emetteur sur l'air. */
#define BUB_SOURCE_PREFIX   0x010000u
#define BUB_SOURCE_MASK     0x00FFFFu

/* Un envoi : un silence, quatre blocs de trame, quatre blocs de remplissage. */
#define BUB_FRAME_BLOCKS    4
#define BUB_FILL_BLOCKS     4
#define BUB_LEAD_CHIPS      20
#define BUB_CARRIER_CHIPS   25
#define BUB_TAIL_CHIPS      12
#define BUB_BLOCK_CHIPS     (BUB_CARRIER_CHIPS + 2 + BUB_FRAME_BYTES * 8 * 2 + BUB_TAIL_CHIPS)
#define BUB_BURST_CHIPS     (BUB_LEAD_CHIPS + (BUB_FRAME_BLOCKS + BUB_FILL_BLOCKS) * BUB_BLOCK_CHIPS)
/* Majorant : le silence de tete, puis par bloc la porteuse, le bit de depart, les bits et le silence. */
#define BUB_MAX_PULSES      (1 + (BUB_FRAME_BLOCKS + BUB_FILL_BLOCKS) * (1 + 2 + BUB_FRAME_BYTES * 8 * 2 + 1))

typedef enum {
    BUB_CMD_UP   = 0x00,   /* aussi la commande d'enrolement : il n'y en a pas d'autre */
    BUB_CMD_DOWN = 0x01,
    BUB_CMD_STOP = 0x0A,
} bub_cmd_t;

/* Identite complete d'une telecommande virtuelle. La graine est un SECRET : avec elle, n'importe qui
 * calcule les codes suivants. Elle se tire au hasard et ne s'affiche nulle part. */
typedef struct {
    uint32_t source;     /* BUB_SOURCE_PREFIX | 16 bits */
    uint32_t rolling_seed;
} bub_remote_t;

/* Batit la trame de la commande `cmd` au compteur `counter`. Au compteur 0, elle porte la graine en
 * clair : c'est ce qui permet au volet d'apprendre l'emetteur. */
void bub_frame(const bub_remote_t *r, uint16_t counter, bub_cmd_t cmd, uint8_t out[BUB_FRAME_BYTES]);

/* CRC-16/ARC (0xA001, depart 0) des `n` octets. */
uint16_t bub_crc(const uint8_t *d, int n);

/* Compteur de l'appui suivant. Un envoi au compteur 0 contient AUSSI la trame du compteur 1 : le suivant est donc 2. */
uint16_t bub_next_counter(uint16_t counter);

/* Batit le train d'impulsions d'un envoi (un niveau et une duree par impulsion, niveaux alternes).
 * Rend le nombre d'impulsions, ou -1 si `max` est trop petit. */
int bub_burst(const bub_remote_t *r, uint16_t counter, bub_cmd_t cmd, uint8_t *levels, uint32_t *us, int max);

#endif
