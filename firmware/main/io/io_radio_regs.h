#pragma once
/* Configuration CC1101 de l'io-homecontrol. PROPRIETAIRE UNIQUE de cette table : io_radio.c
 * l'applique, et le banc firmware/test/radio-modem la relit. En-tete PUR. */
#include "cc1101_regs.h"

/* Table de registres CC1101 pour io-homecontrol, d'apres iohc-flipper radio_cc1101_regs.h (MIT) :
 * 2-FSK, DRATE ~38 383 bps, deviation ~19 kHz, sync 16 bits 0x57FD (queue de preambule + 0xFF
 * encode UART), FIFO longueur fixe, sans whitening ni CRC materiel. Adresses CC1101 standard.
 * FREQ2/1/0 sont posees par io_radio_set_channel (via cc1101_set_freq_khz). */
static const cc1101_reg_t IO_REGS[] = {
    {0x00, 0x2E},  /* IOCFG2 : GDO2 desactive */
    {0x02, 0x06},  /* IOCFG0 : GDO0 = sync word recu/emis */
    {0x03, 0x07},  /* FIFOTHR */
    {0x04, 0x57},  /* SYNC1 */
    {0x05, 0xFD},  /* SYNC0 */
    {0x06, 0xFF},  /* PKTLEN */
    {0x07, 0x00},  /* PKTCTRL1 : pas de filtre d'adresse, pas de status */
    {0x08, 0x00},  /* PKTCTRL0 : FIFO, pas de whitening, pas de CRC materiel, longueur fixe */
    {0x09, 0x00},  /* ADDR */
    {0x0A, 0x00},  /* CHANNR */
    {0x0B, 0x06},  /* FSCTRL1 */
    {0x0C, 0x00},  /* FSCTRL0 */
    {0x10, 0x6A},  /* MDMCFG4 : BW 270 kHz, DRATE_E */
    {0x11, 0x83},  /* MDMCFG3 : DRATE_M -> ~38 383 bps */
    {0x12, 0x06},  /* MDMCFG2 : 2-FSK, pas de Manchester, sync 16/16 + carrier sense */
    {0x13, 0x22},  /* MDMCFG1 */
    {0x14, 0xF8},  /* MDMCFG0 */
    {0x15, 0x34},  /* DEVIATN : ~19 kHz */
    {0x16, 0x07},  /* MCSM2 */
    {0x17, 0x00},  /* MCSM1 : toujours TX (ignore RSSI), RX/TX -> IDLE */
    {0x18, 0x18},  /* MCSM0 : calibration IDLE -> RX/TX */
    {0x19, 0x16},  /* FOCCFG */
    {0x1A, 0x6C},  /* BSCFG */
    {0x1B, 0x43},  /* AGCCTRL2 */
    {0x1C, 0x40},  /* AGCCTRL1 */
    {0x1D, 0x91},  /* AGCCTRL0 */
    {0x21, 0x56},  /* FREND1 */
    {0x22, 0x10},  /* FREND0 */
    {0x23, 0xE9},  /* FSCAL3 */
    {0x24, 0x2A},  /* FSCAL2 */
    {0x25, 0x00},  /* FSCAL1 */
    {0x26, 0x1F},  /* FSCAL0 */
    {0x2C, 0x81},  /* TEST2 */
    {0x2D, 0x35},  /* TEST1 */
    {0x2E, 0x09},  /* TEST0 */
};
#define IO_REG_COUNT (sizeof(IO_REGS) / sizeof(IO_REGS[0]))

/* Puissance d'emission io : PATABLE[0], l'index que FREND0 = 0x10 designe (~+10 dBm). */
#define IO_PATABLE_TX 0xC0
