/* io_radio : voir io_radio.h. Config CC1101 io reprise de samr037/iohc-flipper (MIT). */
#include "io_radio.h"
#include "io_radio_regs.h"
#include "io_pair.h"
#include "cc1101_modem.h"
#include "io_trace.h"
#include "cc1101.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "io_unframer.h"
#include "io_framer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include <stdbool.h>
#include <stdio.h>

static const char *TAG = "io_radio";
static bool first_tx = true;

/* Strobes et registres CC1101 en mode paquet (adresses standard). Les registres d'etat se
 * lisent avec le bit burst (via cc1101_read_reg(addr | 0x40)). */
#define CC_SIDLE        0x36
#define CC_STX          0x35
#define CC_SRX          0x34
#define CC_SFRX         0x3A
#define CC_SFTX         0x3B
#define CC_TXFIFO       0x3F
#define CC_RXFIFO       0x3F
#define CC_REG_PKTLEN   0x06
#define CC_STAT_MARC    0x35   /* MARCSTATE */
#define CC_STAT_RXBYTES 0x3B   /* RXBYTES (7 bits bas = octets en FIFO) */
#define CC_STAT_FREQEST 0x32   /* FREQEST : offset de frequence estime du dernier paquet recu (signed) */
#define MARC_IDLE       0x01

/* La table de registres io (IO_REGS) et sa puissance vivent dans io_radio_regs.h. */

static const uint32_t IO_CH_KHZ[3] = { 868250u, 868950u, 869850u };

/* Correction de quartz des canaux io (NVS cfg/io_offset), lue une fois puis tenue a jour par
 * io_radio_set_freq_offset : la config io est reposee a chaque fenetre d'ecoute. */
static int32_t s_offset_khz;
static bool s_offset_loaded;
/* Porteuse reelle MESUREE sur la DERNIERE trame captee : canal io + FREQEST (offset estime du signal
 * recu), en kHz ABSOLUS, hors offset quartz de la carte (celui-ci est rajoute au TX par
 * io_radio_set_carrier_khz). Sert a apprendre la frequence reelle de l'appareil a la 1re capture
 * (geste 1), rangee dans le parametre frequence par appareil existant (volet_t.freq_khz). 0 = pas encore mesure. */
static uint32_t s_last_rx_carrier_khz;
/* Base de porteuse reellement posee (canal ou surcharge par appareil), hors offset carte : sert de
 * reference a la mesure FREQEST, pour ne pas supposer CH2 quand on ecoute a la frequence d'un profil. */
static uint32_t s_base_carrier_khz;

void io_radio_set_freq_offset(int32_t khz) {
    s_offset_khz = (khz < -100 || khz > 100) ? 0 : khz;
    s_offset_loaded = true;
}

uint32_t io_radio_last_carrier_khz(void) { return s_last_rx_carrier_khz; }
void io_radio_set_last_carrier_khz(uint32_t khz) { s_last_rx_carrier_khz = khz; }

uint32_t io_radio_channel_khz(io_channel_t ch) {
    if (ch < IO_CH1 || ch > IO_CH3) ch = IO_CH2;
    return IO_CH_KHZ[ch];
}

void io_radio_set_carrier_khz(uint32_t khz) {
    /* Surcharge de porteuse PAR APPAREIL : l'offset quartz de la carte s'applique encore par-dessus.
     * Appelee apres io_radio_config, donc s_offset_khz est deja charge. */
    s_base_carrier_khz = khz;
    cc1101_set_freq_khz((uint32_t)((int32_t)khz + s_offset_khz));
}

void io_radio_set_channel(io_channel_t ch) {
    if (ch < IO_CH1 || ch > IO_CH3) ch = IO_CH2;
    if (!s_offset_loaded) {
        int32_t offset = 0;
        nvs_handle_t h;
        if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
            nvs_get_i32(h, "io_offset", &offset);
            nvs_close(h);
        }
        io_radio_set_freq_offset(offset);
    }
    s_base_carrier_khz = IO_CH_KHZ[ch];
    cc1101_set_freq_khz((uint32_t)((int32_t)IO_CH_KHZ[ch] + s_offset_khz));
}

/* Relit la puce et compare a la couche radio attendue. `always` : ecrit la ligne dans la trace meme
 * si tout est conforme (avant une emission) ; sinon seulement l'ecart, et sans noyer la trace quand
 * il se repete (l'ecoute io permanente repasse ici plusieurs fois par seconde). */
#define IO_PHY_TRACE_MAX 20
static unsigned verify_phy_traced(radio_phy_t phy, const char *when, bool always) {
    static unsigned s_bad_traced;
    cc1101_modem_t m;
    const unsigned bad = cc1101_verify_phy(phy, &m);
    if (!bad && !always) return 0;
    char line[224];
    cc1101_modem_describe(&m, phy, line, sizeof(line));
    if (bad) {
        ESP_LOGE(TAG, "RADIO %s : %s", when, line);
        if (s_bad_traced >= IO_PHY_TRACE_MAX) return bad;
        s_bad_traced++;
    }
    io_trace_event("RADIO %s : porteuse %u kHz, %s", when, (unsigned)cc1101_get_freq_khz(), line);
    return bad;
}

void io_radio_config(void) {
    first_tx = true;
    cc1101_gdo0_to_chip(true);            /* AVANT IOCFG0 : en mode paquet, c'est la puce qui pilote GDO0 */
    cc1101_apply_phy(RADIO_PHY_IO_FSK);   /* registres io + PATABLE[0], ecritures relues */
    io_radio_set_channel(IO_CH2);
    verify_phy_traced(RADIO_PHY_IO_FSK, "apres passage en io", false);
}

void io_radio_restore_ook(void) {
    cc1101_apply_config_ook();
    cc1101_gdo0_to_chip(false);
    verify_phy_traced(RADIO_PHY_OOK_ASYNC, "apres retour en OOK", false);
}

unsigned io_radio_selfcheck(radio_phy_t phy, char *desc, size_t len) {
    cc1101_modem_t m;
    const unsigned bad = cc1101_verify_phy(phy, &m);
    if (desc && len) cc1101_modem_describe(&m, phy, desc, len);
    return bad;
}

static void wait_until_us(int64_t target_us) {
    for (;;) {
        int64_t left = target_us - esp_timer_get_time();
        if (left <= 0) return;
        /* Dormir pour le gros du delai, puis finir en microsecondes sans depasser la cible. */
        if (left > 3000) {
            uint32_t ms = (uint32_t)((left - 2000) / 1000);
            TickType_t ticks = pdMS_TO_TICKS(ms);
            if (ticks > 0) { vTaskDelay(ticks); continue; }
        }
        esp_rom_delay_us((uint32_t)(left > 1000 ? 1000 : left));
    }
}

static int io_radio_tx_packet_at(const uint8_t *buf, size_t len, int64_t data_start_us,
                                 int64_t *actual_start_us) {
    if (!buf || len == 0 || len > 60) return -1;     /* trame io encapsulee ~40 o, < taille FIFO 64 */
    /* Pour une emission programmee, garder le preambule normal de 10 ms au lieu de commencer TX
     * tout de suite et de fabriquer artificiellement un preambule long de plus de 100 ms. */
    cc1101_strobe_cmd(CC_SIDLE);
    /* Premiere trame d'une rafale : ce que la puce va REELLEMENT emettre (modulation, format, debit,
     * excursion, puissance), relu juste avant STX et ecrit dans la trace. Les suivantes partent sous
     * la meme configuration ; ne pas les relire evite de decaler la rafale. */
    if (first_tx) verify_phy_traced(RADIO_PHY_IO_FSK, "avant emission io", true);
    if (data_start_us > 0) wait_until_us(data_start_us - 10000);   /* apres la relecture, qui mangerait le preambule */
    cc1101_strobe_cmd(CC_SFTX);                       /* vide la TXFIFO */
    cc1101_write_reg(CC_REG_PKTLEN, (uint8_t)len);    /* longueur fixe = ce paquet */
    /* FIFO vide au demarrage TX : le CC1101 prolonge le preambule (fiche technique 15.2). */
    cc1101_strobe_cmd(CC_STX);
    int tries = 20;
    while ((cc1101_read_reg(CC_STAT_MARC | 0x40) & 0x1F) != 0x13) {
        if (--tries == 0) goto failed;
        esp_rom_delay_us(500);
    }
    /* Reveil fixe de 500 ms (suffit a un Velux solaire), a affiner en mesurant la fenetre RX du moteur. */
    if (data_start_us > 0) wait_until_us(data_start_us);
    else if (first_tx) vTaskDelay(pdMS_TO_TICKS(500));
    else esp_rom_delay_us(10000);
    if (actual_start_us) *actual_start_us = esp_timer_get_time();
    /* Alimenter la FIFO par blocs SPI supportes avant qu'elle se vide. */
    for (size_t i = 0; i < len; i += 31) {
        size_t chunk = len - i;
        if (chunk > 31) chunk = 31;
        cc1101_write_burst(CC_TXFIFO, buf + i, chunk);
    }
    for (int i = 0; i < 200; i++) {
        const uint8_t state = cc1101_read_reg(CC_STAT_MARC | 0x40) & 0x1F;
        if (state == MARC_IDLE) { first_tx = false; return 0; }
        if (state == 0x16) goto failed;  /* FIFO TX vide. */
        esp_rom_delay_us(500);
    }
failed:
    cc1101_strobe_cmd(CC_SIDLE);
    cc1101_strobe_cmd(CC_SFTX);
    return -1;
}

int io_radio_tx_packet(const uint8_t *buf, size_t len) {
    return io_radio_tx_packet_at(buf, len, 0, NULL);
}

/* Ce qu'une ecoute a entendu, trames ou pas : dit si un « RIEN capte » est un silence ou un signal illisible. */
static io_rx_stats_t s_rx_stats;
void io_radio_rx_stats_reset(void) { s_rx_stats = (io_rx_stats_t){ .peak_dbm = INT8_MIN, .frame_dbm = INT8_MIN }; }
io_rx_stats_t io_radio_rx_stats(void) { return s_rx_stats; }

/* Recoit UNE trame io et la rend DESASSEMBLEE (octets io, pas les octets FIFO encapsules UART).
 * Le CC1101 n'ecrit dans la RXFIFO qu'apres detection du sync 0x57FD (donc aligne sur l'octet) ;
 * on vide la FIFO par morceaux (burst borne a 31) et on alimente l'unframer, qui termine la trame
 * a la longueur lue dans l'en-tete io. Modele repris de iohc-flipper phy_rx.c (MIT). Reste a
 * affiner au banc : erratum "ne pas lire le dernier octet FIFO en cours de reception". */
int io_radio_rx_packet(uint8_t *buf, size_t max, uint32_t timeout_ms) {
    if (!buf || max == 0) return -1;
    cc1101_strobe_cmd(CC_SIDLE);
    cc1101_strobe_cmd(CC_SFRX);
    cc1101_strobe_cmd(CC_SRX);
    IohcUnframer u;
    iohc_unframer_reset(&u);
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < end) {
        uint8_t avail = cc1101_read_reg(CC_STAT_RXBYTES | 0x40) & 0x7F;
        if (avail == 0) {
            const int8_t dbm = cc1101_get_rssi();
            if (dbm > s_rx_stats.peak_dbm) s_rx_stats.peak_dbm = dbm;
            esp_rom_delay_us(1000);
            continue;
        }
        uint8_t n = avail > 31 ? 31 : avail;   /* burst borne a 31 (max_transfer_sz) */
        uint8_t fifo[31];
        cc1101_read_burst(CC_RXFIFO, fifo, n);
        for (uint8_t i = 0; i < n; i++) {
            IohcUnframerResult r = iohc_unframer_feed_byte(&u, fifo[i]);
            if (r == IohcUnframerFrameDone) {
                /* Porteuse reelle de CET appareil : base reellement ecoutee (freq du profil ou canal) +
                 * FREQEST (offset estime du signal recu, signed, 1 LSB ~= 1,587 kHz). FREQEST est relatif
                 * a notre porteuse courante (base + offset carte) ; on range donc base + FREQEST, SANS
                 * l'offset carte, qui sera rajoute au TX par io_radio_set_carrier_khz. Lu AVANT SIDLE. */
                int8_t fq = (int8_t)cc1101_read_reg(CC_STAT_FREQEST | 0x40);
                s_last_rx_carrier_khz = (uint32_t)((int32_t)s_base_carrier_khz + ((int32_t)fq * 1587 / 1000));
                s_rx_stats.frame_dbm = cc1101_get_rssi();   /* avant SIDLE, comme FREQEST */
                if (s_rx_stats.frame_dbm > s_rx_stats.peak_dbm) s_rx_stats.peak_dbm = s_rx_stats.frame_dbm;
                size_t len = u.frame_pos < max ? u.frame_pos : max;
                for (size_t k = 0; k < len; k++) buf[k] = u.frame[k];
                cc1101_strobe_cmd(CC_SIDLE);
                return (int)len;
            }
            if (r == IohcUnframerFramingError || r == IohcUnframerOverflow) {
                s_rx_stats.broken++;
                iohc_unframer_reset(&u);            /* bruit ou desync : on repart propre */
                cc1101_strobe_cmd(CC_SIDLE);
                cc1101_strobe_cmd(CC_SFRX);
                cc1101_strobe_cmd(CC_SRX);
                break;                              /* relire RXBYTES apres re-armement */
            }
        }
    }
    cc1101_strobe_cmd(CC_SIDLE);
    return 0;   /* rien recu dans le delai */
}

int io_radio_tx_frame_at(const uint8_t *io_bytes, uint8_t n, int64_t data_start_us,
                         int64_t *actual_start_us) {
    char hex[2 * 32 + 1];
    uint8_t m = n > 32 ? 32 : n;
    io_frame_hex_public(io_bytes, m, hex, sizeof hex);
    ESP_LOGW(TAG, "Trame io emise (%u octets) : %s", (unsigned)n, hex);

    uint8_t fifo[64];
    size_t k = io_frame_to_fifo(io_bytes, n, fifo, sizeof fifo);
    if (k == 0 || k > 60) {
        ESP_LOGE(TAG, "encapsulation refusee (%u octets io)", (unsigned)n);
        io_trace_event("TX REFUSEE (encapsulation, %u octets) : %s", (unsigned)n, hex);
        return -1;
    }
    int rc = io_radio_tx_packet_at(fifo, k, data_start_us, actual_start_us);
    /* Trace persistante : la trame, la porteuse programmee et le resultat rendu par la radio. Ecrite
     * APRES l'emission (tampon memoire seul), pour ne rien decaler dans la rafale. */
    /* Chaque trame porte ce que la PUCE avait en registres pour l'emettre, relu sur elle et non dans
     * nos variables : porteuse, modulation, format de paquet, puissance, et le verdict. La relecture
     * se fait apres l'emission (les registres n'ont pas bouge), pour ne rien decaler dans la rafale. */
    cc1101_modem_t chip;
    const unsigned bad = cc1101_verify_phy(RADIO_PHY_IO_FSK, &chip);
    io_trace_event("TX %s [puce : %u kHz, %s, %s, PATABLE[%u]=0x%02X, %s] : %s", rc == 0 ? "ok" : "ECHEC",
                   (unsigned)chip.freq_khz, cc1101_modulation_name(chip.modulation), cc1101_pkt_format_name(chip.pkt_format),
                   (unsigned)chip.pa_index, (unsigned)chip.pa_level, bad ? "NON CONFORME" : "conforme", hex);
    if (bad) verify_phy_traced(RADIO_PHY_IO_FSK, "pendant une emission io", false);
    return rc;
}

int io_radio_tx_frame_quiet(const uint8_t *io_bytes, uint8_t n, int64_t data_start_us, int64_t *actual_start_us) {
    uint8_t fifo[64];
    const size_t k = io_frame_to_fifo(io_bytes, n, fifo, sizeof fifo);
    if (k == 0 || k > 60) return -1;
    return io_radio_tx_packet_at(fifo, k, data_start_us, actual_start_us);
}

int io_radio_tx_frame(const uint8_t *io_bytes, uint8_t n) {
    return io_radio_tx_frame_at(io_bytes, n, 0, NULL);
}
