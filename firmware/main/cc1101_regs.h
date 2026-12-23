#pragma once

/* Quartz du CC1101 : la porteuse, le debit et l'excursion en derivent tous. Une seule definition. */
#define CC1101_XOSC_HZ 26000000
/* Registres du CC1101 et configuration OOK asynchrone (Profalux, KeeLoq, Somfy RTS, CAME).
 *
 * PROPRIETAIRE UNIQUE de cette table : cc1101.c l'applique, et le banc
 * firmware/test/radio-modem la relit pour verifier la modulation que chaque protocole obtient.
 * En-tete PUR (ni ESP-IDF, ni FreeRTOS). */
#include <stdint.h>

#define CC_IOCFG2   0x00
#define CC_IOCFG0   0x02
#define CC_FIFOTHR  0x03
#define CC_PKTLEN   0x06
#define CC_PKTCTRL0 0x08
#define CC_FREQ2    0x0D
#define CC_FREQ1    0x0E
#define CC_FREQ0    0x0F
#define CC_MDMCFG4  0x10
#define CC_MDMCFG3  0x11
#define CC_MDMCFG2  0x12
#define CC_MDMCFG1  0x13
#define CC_MDMCFG0  0x14
#define CC_DEVIATN  0x15
#define CC_MCSM0    0x18
#define CC_FOCCFG   0x19
#define CC_WORCTRL  0x20
#define CC_FSCAL3   0x23
#define CC_FSCAL2   0x24
#define CC_FSCAL1   0x25
#define CC_FSCAL0   0x26
#define CC_TEST2    0x2C
#define CC_TEST1    0x2D
#define CC_TEST0    0x2E
#define CC_PARTNUM  0x30
#define CC_FREQEST  0x32   /* offset de frequence estime du signal recu (signed) */
#define CC_RSSI     0x34
#define CC_MARCSTATE 0x35   /* etat machine radio (0x0D=RX, 0x13=TX, 0x01=IDLE) */
#define CC_MCSM1    0x17
#define CC_FREND1   0x21
#define CC_FREND0   0x22    /* PA_POWER : bit0..2 = index PATABLE utilise */
#define CC_PATABLE  0x3E


/* Dernier registre de configuration relisible (0x00..0x2E), et taille de la table de puissance. */
#define CC1101_CFG_REG_COUNT 0x2F
#define CC1101_PATABLE_SIZE  8

typedef struct { uint8_t reg, val; } cc1101_reg_t;

/* OOK 868,425 MHz, mode serie asynchrone : les donnees passent par GDO0, pas par la FIFO. */
static const cc1101_reg_t CC1101_OOK_REGS[] = {
    {CC_IOCFG2,   0x0D},  /* Serial data output */
    {CC_IOCFG0,   0x0D},  /* Serial data output on GDO0 */
    {CC_FIFOTHR,  0x47},
    {CC_PKTLEN,   0xFF},
    {CC_PKTCTRL0, 0x32},  /* Async serial, no CRC, infinite packet */
    {CC_FREQ2,    0x21},  /* 868.425 MHz (mesure 2026-08-10, etait 868.35 = hors bande) */
    {CC_FREQ1,    0x66},
    {CC_FREQ0,    0xA5},
    {CC_MDMCFG4,  0xC6},  /* RX BW 102 kHz (mesure) */
    {CC_MDMCFG3,  0x83},
    {CC_MDMCFG2,  0x30},  /* OOK/ASK modulation, no preamble/sync */
    {CC_MDMCFG1,  0x22},
    {CC_MDMCFG0,  0xF8},
    {CC_DEVIATN,  0x15},
    {CC_MCSM1,    0x3C},   /* reste en RX apres reception (comme le sniffer) */
    {CC_MCSM0,    0x18},   /* FS_AUTOCAL: calibre le PLL a IDLE->TX/RX */
    {CC_FREND1,   0xB6},   /* front analogique (ref sniffer qui capte) */
    {CC_FREND0,   0x11},   /* PA_POWER=1 => OOK utilise PATABLE[0] et [1] */
    {CC_FOCCFG,   0x14},
    {CC_WORCTRL,  0xFB},
    {CC_FSCAL3,   0xE9},
    {CC_FSCAL2,   0x2A},
    {CC_FSCAL1,   0x00},
    {CC_FSCAL0,   0x1F},
    {CC_TEST2,    0x81},
    {CC_TEST1,    0x35},
    {CC_TEST0,    0x09},
};
#define CC1101_OOK_REG_COUNT (sizeof(CC1101_OOK_REGS) / sizeof(CC1101_OOK_REGS[0]))

/* Table de puissance OOK : index 0 = porteuse eteinte (bit 0), index 1 = puissance (bit 1). */
static const uint8_t CC1101_OOK_PATABLE[2] = { 0x00, 0xC0 };
