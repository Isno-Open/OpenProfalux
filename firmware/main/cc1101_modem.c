/* cc1101_modem : voir cc1101_modem.h. Formules de la fiche technique du CC1101, quartz 26 MHz. */
#include "cc1101_modem.h"
#include "io/io_radio_regs.h"
#include <stdio.h>
#include <string.h>

#define XOSC_HZ ((uint64_t)CC1101_XOSC_HZ)

/* Ce qu'exige chaque couche radio. Une borne a 0 = grandeur sans objet pour cette couche. */
typedef struct {
    const char         *name;
    const char         *profile_modulation;   /* valeur du champ « modulation » de profiles.json */
    cc1101_modulation_t modulation;
    cc1101_pkt_format_t pkt_format;
    bool     packet_framing;   /* trame par la FIFO : longueur fixe, ni Manchester, ni blanchiment, ni CRC */
    uint16_t sync_word;        /* controle seulement si packet_framing */
    uint32_t drate_min, drate_max;
    uint32_t dev_min, dev_max;
    bool     ook_keying;       /* le symbole 0 doit eteindre la porteuse (PATABLE[0] nul, index >= 1) */
} phy_spec_t;

static const phy_spec_t PHY_SPECS[RADIO_PHY_COUNT] = {
    [RADIO_PHY_OOK_ASYNC] = {
        .name = "OOK asynchrone", .profile_modulation = "OOK", .modulation = CC1101_MOD_OOK, .pkt_format = CC1101_PKT_ASYNC_SERIAL,
        .ook_keying = true,
    },
    /* io-homecontrol : 2-FSK, 38 400 bit/s, excursion 19,2 kHz, mot de synchro 0x57FD. Tolerances :
     * 1 % sur le debit (un UART 8N1 en supporte davantage), 2 % sur l'excursion. */
    [RADIO_PHY_IO_FSK] = {
        .name = "io 2-FSK", .profile_modulation = "2-FSK", .modulation = CC1101_MOD_2FSK, .pkt_format = CC1101_PKT_FIFO,
        .packet_framing = true, .sync_word = 0x57FD,
        .drate_min = 38016, .drate_max = 38784,
        .dev_min = 18816, .dev_max = 19584,
    },
};

void cc1101_modem_decode(const uint8_t *regs, const uint8_t *patable, cc1101_modem_t *out) {
    memset(out, 0, sizeof(*out));
    const uint8_t mdm2 = regs[CC_MDMCFG2], pkt0 = regs[CC_PKTCTRL0], dev = regs[CC_DEVIATN];
    out->modulation = (cc1101_modulation_t)((mdm2 >> 4) & 0x07);
    out->manchester = (mdm2 & 0x08) != 0;
    out->sync_mode  = mdm2 & 0x07;
    out->pkt_format = (cc1101_pkt_format_t)((pkt0 >> 4) & 0x03);
    out->whitening  = (pkt0 & 0x40) != 0;
    out->hw_crc     = (pkt0 & 0x04) != 0;
    out->length     = (cc1101_length_t)(pkt0 & 0x03);
    out->sync_word  = (uint16_t)((regs[0x04] << 8) | regs[0x05]);
    /* Porteuse = mot de frequence * f_xosc / 2^16, arrondie au kHz le plus proche. */
    const uint64_t word = ((uint64_t)regs[CC_FREQ2] << 16) | ((uint64_t)regs[CC_FREQ1] << 8) | regs[CC_FREQ0];
    out->freq_khz = (uint32_t)((word * (XOSC_HZ / 1000) + 32768) >> 16);
    /* Debit = (256 + DRATE_M) * 2^DRATE_E * f_xosc / 2^28. */
    out->drate_bps = (uint32_t)((((256ULL + regs[CC_MDMCFG3]) << (regs[CC_MDMCFG4] & 0x0F)) * XOSC_HZ) >> 28);
    /* Excursion = f_xosc / 2^17 * (8 + DEVIATION_M) * 2^DEVIATION_E. */
    out->deviation_hz = (uint32_t)((((8ULL + (dev & 0x07)) << ((dev >> 4) & 0x07)) * XOSC_HZ) >> 17);
    out->pa_index  = regs[CC_FREND0] & 0x07;
    out->pa_level  = patable[out->pa_index];
    out->pa_level0 = patable[0];
}

unsigned cc1101_modem_check(const cc1101_modem_t *m, radio_phy_t phy) {
    if (phy < 0 || phy >= RADIO_PHY_COUNT) return ~0u;
    const phy_spec_t *s = &PHY_SPECS[phy];
    unsigned bad = 0;
    if (m->modulation != s->modulation) bad |= MODEM_BAD_MODULATION;
    if (m->pkt_format != s->pkt_format) bad |= MODEM_BAD_PKT_FORMAT;
    if (s->packet_framing) {
        if (m->manchester || m->whitening || m->hw_crc || m->length != CC1101_LEN_FIXED) bad |= MODEM_BAD_FRAMING;
        /* Mode de synchro 16/16 bits (2), avec ou sans detection de porteuse (bit 2). */
        if (m->sync_word != s->sync_word || (m->sync_mode & 0x03) != 2) bad |= MODEM_BAD_SYNC;
    }
    if (s->drate_max && (m->drate_bps < s->drate_min || m->drate_bps > s->drate_max)) bad |= MODEM_BAD_DRATE;
    if (s->dev_max && (m->deviation_hz < s->dev_min || m->deviation_hz > s->dev_max)) bad |= MODEM_BAD_DEVIATION;
    if (s->ook_keying) {
        if (m->pa_index == 0) bad |= MODEM_BAD_PA_INDEX;
        if (m->pa_level0 != 0) bad |= MODEM_BAD_PA_ZERO;
    } else if (m->pa_index != 0) {
        bad |= MODEM_BAD_PA_INDEX;   /* en FSK la puce n'utilise qu'une puissance : l'index 0 */
    }
    if (m->pa_level == 0) bad |= MODEM_BAD_PA_LEVEL;
    return bad;
}

const char *cc1101_modulation_name(cc1101_modulation_t m) {
    switch (m) {
        case CC1101_MOD_2FSK: return "2-FSK";
        case CC1101_MOD_GFSK: return "GFSK";
        case CC1101_MOD_OOK:  return "OOK";
        case CC1101_MOD_4FSK: return "4-FSK";
        case CC1101_MOD_MSK:  return "MSK";
    }
    return "modulation inconnue";
}

const char *cc1101_pkt_format_name(cc1101_pkt_format_t f) {
    switch (f) {
        case CC1101_PKT_FIFO:         return "FIFO";
        case CC1101_PKT_SYNC_SERIAL:  return "serie synchrone";
        case CC1101_PKT_RANDOM:       return "aleatoire";
        case CC1101_PKT_ASYNC_SERIAL: return "serie asynchrone";
    }
    return "format inconnu";
}

const char *radio_phy_name(radio_phy_t phy) {
    return (phy >= 0 && phy < RADIO_PHY_COUNT) ? PHY_SPECS[phy].name : "couche radio inconnue";
}

int radio_phy_from_modulation(const char *profile_modulation) {
    if (!profile_modulation) return -1;
    for (int p = 0; p < RADIO_PHY_COUNT; p++)
        if (!strcmp(PHY_SPECS[p].profile_modulation, profile_modulation)) return p;
    return -1;
}

void radio_phy_apply(radio_phy_t phy, const cc1101_bus_t *bus) {
    switch (phy) {
        case RADIO_PHY_OOK_ASYNC:
            for (size_t i = 0; i < CC1101_OOK_REG_COUNT; i++)
                bus->write_reg(CC1101_OOK_REGS[i].reg, CC1101_OOK_REGS[i].val);
            bus->write_patable(CC1101_OOK_PATABLE, sizeof(CC1101_OOK_PATABLE));
            break;
        case RADIO_PHY_IO_FSK: {
            for (size_t i = 0; i < IO_REG_COUNT; i++)
                bus->write_reg(IO_REGS[i].reg, IO_REGS[i].val);
            const uint8_t level = IO_PATABLE_TX;
            bus->write_patable(&level, 1);
            break;
        }
        case RADIO_PHY_COUNT: break;
    }
}

static const struct { modem_fault_t bit; const char *label; } FAULT_LABELS[] = {
    { MODEM_BAD_MODULATION, "modulation" },
    { MODEM_BAD_PKT_FORMAT, "format de paquet" },
    { MODEM_BAD_FRAMING,    "tramage" },
    { MODEM_BAD_SYNC,       "synchro" },
    { MODEM_BAD_DRATE,      "debit" },
    { MODEM_BAD_DEVIATION,  "excursion" },
    { MODEM_BAD_PA_INDEX,   "index de puissance" },
    { MODEM_BAD_PA_LEVEL,   "puissance nulle" },
    { MODEM_BAD_PA_ZERO,    "zero OOK non eteint" },
};

void cc1101_modem_describe(const cc1101_modem_t *m, radio_phy_t phy, char *out, size_t len) {
    if (!out || len == 0) return;
    int n = snprintf(out, len, "%s, %s, %u bit/s, excursion %u Hz, synchro 0x%04X, PATABLE[%u]=0x%02X, PATABLE[0]=0x%02X : ",
                     cc1101_modulation_name(m->modulation), cc1101_pkt_format_name(m->pkt_format),
                     (unsigned)m->drate_bps, (unsigned)m->deviation_hz, (unsigned)m->sync_word,
                     (unsigned)m->pa_index, (unsigned)m->pa_level, (unsigned)m->pa_level0);
    if (n < 0 || (size_t)n >= len) return;
    const unsigned bad = cc1101_modem_check(m, phy);
    if (!bad) { snprintf(out + n, len - (size_t)n, "conforme a %s", radio_phy_name(phy)); return; }
    n += snprintf(out + n, len - (size_t)n, "NON CONFORME a %s (", radio_phy_name(phy));
    bool first = true;
    for (size_t i = 0; i < sizeof(FAULT_LABELS) / sizeof(FAULT_LABELS[0]) && (size_t)n < len; i++) {
        if (!(bad & (unsigned)FAULT_LABELS[i].bit)) continue;
        n += snprintf(out + n, len - (size_t)n, "%s%s", first ? "" : ", ", FAULT_LABELS[i].label);
        first = false;
    }
    if ((size_t)n < len) snprintf(out + n, len - (size_t)n, ")");
}
