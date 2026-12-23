#pragma once
/* Ce que le CC1101 va REELLEMENT emettre, relu dans ses registres : modulation, format de paquet,
 * debit, excursion, puissance. Et ce que chaque couche radio (PHY) du boitier attend de lui.
 *
 * Deux usages de la meme regle :
 *  - le banc firmware/test/radio-modem verifie que les tables de registres donnent bien la couche
 *    radio de chaque protocole, y compris apres un passage par l'autre (OOK puis io, io puis OOK) ;
 *  - le firmware relit la puce avant d'emettre et ecrit le verdict dans la trace persistante.
 *
 * Module PUR (ni ESP-IDF, ni FreeRTOS). Quartz de 26 MHz, comme radio_cc1101_freq_word. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cc1101_regs.h"

/* Champ MOD_FORMAT de MDMCFG2 (valeurs de la fiche technique). */
typedef enum {
    CC1101_MOD_2FSK = 0,
    CC1101_MOD_GFSK = 1,
    CC1101_MOD_OOK  = 3,
    CC1101_MOD_4FSK = 4,
    CC1101_MOD_MSK  = 7,
} cc1101_modulation_t;

/* Champ PKT_FORMAT de PKTCTRL0 : d'ou viennent les donnees a emettre. */
typedef enum {
    CC1101_PKT_FIFO         = 0,   /* la FIFO, cadencee par la puce */
    CC1101_PKT_SYNC_SERIAL  = 1,
    CC1101_PKT_RANDOM       = 2,
    CC1101_PKT_ASYNC_SERIAL = 3,   /* la broche GDO0, cadencee par l'ESP */
} cc1101_pkt_format_t;

/* Champ LENGTH_CONFIG de PKTCTRL0. */
typedef enum {
    CC1101_LEN_FIXED    = 0,
    CC1101_LEN_VARIABLE = 1,
    CC1101_LEN_INFINITE = 2,
} cc1101_length_t;

/* Etat du modem, decode des registres. */
typedef struct {
    cc1101_modulation_t modulation;
    cc1101_pkt_format_t pkt_format;
    cc1101_length_t     length;
    bool     manchester, whitening, hw_crc;
    uint8_t  sync_mode;      /* 3 bits bas de MDMCFG2 */
    uint16_t sync_word;
    uint32_t freq_khz;       /* porteuse programmee (FREQ2:FREQ1:FREQ0), arrondie au kHz */
    uint32_t drate_bps;
    uint32_t deviation_hz;
    uint8_t  pa_index;       /* index de PATABLE designe par FREND0 */
    uint8_t  pa_level;       /* PATABLE[pa_index] : la puissance du symbole emis */
    uint8_t  pa_level0;      /* PATABLE[0] : le « zero » d'une emission OOK */
} cc1101_modem_t;

/* Les couches radio que le boitier sait produire. Chaque protocole gere en utilise une. */
typedef enum {
    RADIO_PHY_OOK_ASYNC = 0,   /* Profalux, Eveno, KeeLoq, Somfy RTS, CAME : impulsions OOK par GDO0 */
    RADIO_PHY_IO_FSK    = 1,   /* io-homecontrol (Somfy io, Velux io) : 2-FSK 38,4 kbit/s par la FIFO */
    RADIO_PHY_COUNT
} radio_phy_t;

/* Ecarts possibles entre l'etat du modem et la couche radio attendue (masque de bits). */
typedef enum {
    MODEM_BAD_MODULATION = 1 << 0,
    MODEM_BAD_PKT_FORMAT = 1 << 1,
    MODEM_BAD_FRAMING    = 1 << 2,   /* Manchester, blanchiment, CRC materiel ou longueur */
    MODEM_BAD_SYNC       = 1 << 3,
    MODEM_BAD_DRATE      = 1 << 4,
    MODEM_BAD_DEVIATION  = 1 << 5,
    MODEM_BAD_PA_INDEX   = 1 << 6,
    MODEM_BAD_PA_LEVEL   = 1 << 7,   /* puissance nulle : la puce « emet » sans rien rayonner */
    MODEM_BAD_PA_ZERO    = 1 << 8,   /* OOK : le « zero » n'eteint pas la porteuse */
} modem_fault_t;

/* Decode `regs` (CC1101_CFG_REG_COUNT octets, adresses 0x00..0x2E) et `patable`
 * (CC1101_PATABLE_SIZE octets). */
void cc1101_modem_decode(const uint8_t *regs, const uint8_t *patable, cc1101_modem_t *out);

/* Compare l'etat du modem a ce que la couche radio `phy` exige. Rend 0 si conforme, sinon le masque
 * des modem_fault_t. */
unsigned cc1101_modem_check(const cc1101_modem_t *m, radio_phy_t phy);

/* La couche radio d'un profil, depuis le champ « modulation » de profiles.json ("OOK", "2-FSK").
 * -1 si la modulation n'est portee par aucune couche radio du boitier. C'est le SEUL endroit ou ce
 * texte est compare : au-dela, le code ne manipule que radio_phy_t. */
int radio_phy_from_modulation(const char *profile_modulation);

/* Acces a la puce, pour appliquer une configuration : le firmware y branche le SPI, le banc une puce
 * simulee. `write_patable` ecrit `n` octets a partir de l'index 0 de la table de puissance. */
typedef struct {
    void (*write_reg)(uint8_t addr, uint8_t val);
    void (*write_patable)(const uint8_t *levels, size_t n);
} cc1101_bus_t;

/* Applique a la puce TOUTE la configuration de la couche radio `phy` : ses registres, puis sa table de
 * puissance. CHEMIN UNIQUE des changements de couche radio (retour en OOK, passage en io) : c'est lui
 * que le banc eprouve, dans les deux sens. La porteuse reste a la charge de l'appelant. */
void radio_phy_apply(radio_phy_t phy, const cc1101_bus_t *bus);

const char *cc1101_modulation_name(cc1101_modulation_t m);
const char *cc1101_pkt_format_name(cc1101_pkt_format_t f);
const char *radio_phy_name(radio_phy_t phy);

/* Une ligne lisible : l'etat du modem, puis « conforme » ou la liste des ecarts. Pour la trace. */
void cc1101_modem_describe(const cc1101_modem_t *m, radio_phy_t phy, char *out, size_t len);
