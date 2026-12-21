/*
 * CC1101 driver : Profalux 868.425 MHz OOK
 *
 * NOTE: This is a functional skeleton. Config registers below are
 * validated against SmartRF Studio output for OOK 868.425 MHz ~1550 baud
 * asynchronous serial mode with GDO0 output on TX and GDO0 input on RX.
 */
#include "cc1101.h"
#include "radio_profile.h"
#include "tx_te.h"
#include "hardware_config.h"
#include <string.h>
#include <esp_log.h>
#include <driver/spi_master.h>
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <esp_rom_sys.h>
#include "soc/soc_caps.h"   /* SOC_RMT_MEM_WORDS_PER_CHANNEL : portabilite RMT (S3/C3) */
#include <esp_timer.h>
#include <driver/rmt_rx.h>
#include <driver/rmt_tx.h>
#include <driver/rmt_encoder.h>
#include <esp_rom_gpio.h>      /* rendre GDO0 au GPIO apres une emission RMT */
#include "soc/gpio_sig_map.h"  /* SIG_GPIO_OUT_IDX */
#include <esp_heap_caps.h>
#include "memprobe.h"   /* heap_caps_aligned_alloc : buffer RX DMA-capable aligne (S3) */
#include "keeloq_decode.h"   /* decodeur OOK HCS/KeeLoq, unite pure testable sur hote */
#include "rx_stream.h"      /* ecoute continue sur l'anneau DMA (S3), unite pure testable sur hote */
#include "rx_decoders.h"    /* decodeurs de l'ecoute permanente (KeeLoq, Somfy RTS, CAME) */
#include "somfy_rts.h"      /* SOMFY_RTS_MAX_PULSES : taille de l'anneau d'une radio secondaire */
#include "freertos/semphr.h"
#include <math.h>            /* fabs/lround : mapping debit/bande passante -> registres */

static const char *TAG = "cc1101";

/* ── Radios de la carte (issue #95) ──────────────────────────────────────────
 * La carte declare une ou plusieurs radios CC1101 sur le MEME bus SPI (SCK/MISO/
 * MOSI communs) ; elles ne different que par CS et GDO0/GDO2. board_pins.h fournit
 * CC1101_COUNT et la table CC1101_RADIO_TABLE_INIT (index 0 = radio primaire 868,
 * voir tools/gen_board.py). Le corps du driver pilote la radio ACTIVE : les macros
 * CC1101_PIN_CS/GDO0/GDO2 sont redefinies pour indirecter vers s_radios[s_active],
 * de sorte qu'aucune fonction du driver n'a a connaitre l'index. Une carte
 * mono-radio garde exactement le comportement d'avant (CC1101_COUNT==1, index 0). */
#ifndef CC1101_COUNT
#define CC1101_COUNT 1
#define CC1101_RADIO_TABLE_INIT { { "", CC1101_PIN_CS, CC1101_PIN_GDO0, CC1101_PIN_GDO2, \
                                    CC1101_BAND_LOW_KHZ, CC1101_BAND_HIGH_KHZ, 0 } }
#endif
typedef struct { const char *band; int cs, gdo0, gdo2; uint32_t band_low_khz, band_high_khz, carrier_khz; } cc1101_radio_cfg_t;
static const cc1101_radio_cfg_t s_radios[CC1101_COUNT] = CC1101_RADIO_TABLE_INIT;
static int s_active = 0;   /* radio courante (0 = primaire 868) */

/* A partir d'ici, CS et GDO suivent la radio active : aucune broche n'est figee. */
#undef  CC1101_PIN_CS
#undef  CC1101_PIN_GDO0
#undef  CC1101_PIN_GDO2
#define CC1101_PIN_CS    (s_radios[s_active].cs)
#define CC1101_PIN_GDO0  (s_radios[s_active].gdo0)
#define CC1101_PIN_GDO2  (s_radios[s_active].gdo2)

int cc1101_radio_count(void) { return CC1101_COUNT; }
int cc1101_active_radio(void) { return s_active; }
/* Index de la radio dont la bande declaree contient khz, ou -1 si aucune. */
int cc1101_radio_for_khz(uint32_t khz) {
    for (int i = 0; i < CC1101_COUNT; i++)
        if (khz >= s_radios[i].band_low_khz && khz <= s_radios[i].band_high_khz) return i;
    return -1;
}

/* Frequence porteuse : cache de la radio active (s_freq_khz) et valeur figee de chaque
 * radio (s_chip_khz), car chaque puce garde ses propres registres FREQ. */
static uint32_t s_freq_khz = PROFALUX_FREQ_HZ / 1000;   /* 868 au boot (s_regs) */
static uint32_t s_chip_khz[CC1101_COUNT];
/* PARTNUM/VERSION lus a l'init pour CHAQUE radio (presence + diagnostic par puce, issue #95). */
static uint8_t s_part[CC1101_COUNT], s_ver[CC1101_COUNT];

/* Description d'une radio declaree, pour l'UI (/api/radios). idx 0 = primaire 868.
 * Lecture seule (table + caches figes a l'init), pas de mutex necessaire. 0=OK, -1=hors borne. */
int cc1101_radio_info(int idx, const char **band, uint32_t *carrier_khz, uint32_t *cur_khz,
                      uint32_t *low_khz, uint32_t *high_khz, uint8_t *partnum, uint8_t *version) {
    if (idx < 0 || idx >= CC1101_COUNT) return -1;
    if (band)        *band = s_radios[idx].band;
    if (carrier_khz) *carrier_khz = s_radios[idx].carrier_khz;
    if (cur_khz)     *cur_khz = s_chip_khz[idx];
    if (low_khz)     *low_khz = s_radios[idx].band_low_khz;
    if (high_khz)    *high_khz = s_radios[idx].band_high_khz;
    if (partnum)     *partnum = s_part[idx];
    if (version)     *version = s_ver[idx];
    return 0;
}
/* ── Switch DEBUG capture RX (runtime, togglable depuis l'UI/MQTT) ──────────
 * Quand ON : logge CHAQUE paquet capte en ecoute (symboles RMT + RSSI + bits
 * decodes + classification KeeLoq), y compris les trames <64 bits normalement
 * jetees. Sert a diagnostiquer "ca ne capte pas" : distingue antenne morte /
 * reception mais decode KO / pas du Profalux. OFF par defaut (log verbeux). */
static volatile bool s_rx_debug = false;
void cc1101_set_rx_debug(bool on) { s_rx_debug = on; ESP_LOGW(TAG, "DEBUG capture RX %s", on ? "ON" : "OFF"); }
bool cc1101_get_rx_debug(void)    { return s_rx_debug; }
/* Gain RX reglable (AGCCTRL2) : plafond de gain LNA. 0x27=defaut (-9 dB). Plus GRAND
 * = moins de gain (0x37, 0x3F=-17 dB) -> l'AGC ne remonte plus sur le bruit dans les
 * creux OOK (moins de fausses transitions), au prix de la sensibilite aux signaux faibles. */
/* Reglages PAR RADIO (issue #95) : chaque CC1101 garde son gain, son TE et ses options.
 * Le set/get agit sur la radio ACTIVE (s_active) ; l'application (registre AGCCTRL2 en RX,
 * timing en TX) lit toujours le slot de la radio active, donc basculer de radio applique
 * naturellement ses reglages. Defauts poses dans cc1101_init. */
static volatile uint8_t s_rx_gain[CC1101_COUNT];
#if SOC_RMT_SUPPORT_DMA
/* Un reglage de l'ecoute a change : l'ecoute continue se re-arme a la prochaine fenetre (voir s_live). */
static volatile bool s_live_stale = false;
#endif
void cc1101_set_rx_gain(uint8_t v) {
#if SOC_RMT_SUPPORT_DMA
    s_live_stale = true;   /* applique au prochain armement (peut venir d'une tache sans le bus) */
#endif
    s_rx_gain[s_active] = v; ESP_LOGW(TAG, "radio %d : RX gain AGCCTRL2=0x%02X", s_active, v); }
uint8_t cc1101_get_rx_gain(void)   { return s_rx_gain[s_active]; }
/* Timing d'EMISSION : TE (temps elementaire), 400 us par defaut, le nominal de la datasheet HCS300
 * (plage garantie 260-660 us). Le TE d'une vraie telecommande depend de son oscillateur RC ; les
 * moteurs le mesurent sur chaque trame et acceptent toute la plage. On n'imite donc pas le TE de la
 * telecommande captee (issue #64), mais le reglage reste possible (Systeme > Appareil). On derive
 * bit '1'=TE, '0'=2*TE, preambule=TE, entete=10 TE. */
static volatile uint32_t s_tx_te[CC1101_COUNT];
/* Bit de repetition (bit 65 de la trame KeeLoq). Mesure 2026-10-10 au YARD Stick One sur les
 * murales Eveno (HCS30x) : la 1re trame d'un appui porte RPT=0, toutes les repetitions RPT=1
 * (meme code tournant), ~18 ms de silence entre trames. Le rejeu envoyait jusqu'ici N trames
 * identiques (le bit tel qu'enregistre, 0 pour une trame adoptee) a 2 ms d'intervalle. Option,
 * desactivee par defaut : les moteurs testes acceptent les deux ; elle sert aux moteurs qui
 * tiendraient compte du bit, et a un maintien fidele (appui long). */
#define TX_RPT_GAP_MS 18
static volatile bool s_tx_rpt[CC1101_COUNT];
void cc1101_set_tx_repeat_bit(bool on) { s_tx_rpt[s_active] = on; ESP_LOGW(TAG, "radio %d : TX bit de repetition %s", s_active, on ? "ON" : "OFF"); }
bool cc1101_get_tx_repeat_bit(void)    { return s_tx_rpt[s_active]; }
/* Emission par le RMT (timing materiel) au lieu du bit-bang (esp_rom_delay_us + GPIO,
 * preemptible par le WiFi, voir issue upstream #37). Option, desactivee par defaut. */
static volatile bool s_tx_rmt[CC1101_COUNT];
void cc1101_set_tx_rmt(bool on) { s_tx_rmt[s_active] = on; ESP_LOGW(TAG, "radio %d : TX par RMT %s", s_active, on ? "ON" : "OFF"); }
bool cc1101_get_tx_rmt(void)    { return s_tx_rmt[s_active]; }
void cc1101_set_tx_te(uint32_t te) { if (tx_te_accepted(te)) { s_tx_te[s_active] = te; ESP_LOGW(TAG, "radio %d : TX TE=%u us", s_active, (unsigned)te); } }
uint32_t cc1101_get_tx_te(void)    { return s_tx_te[s_active]; }
/* TE (us) mesure sur la DERNIERE trame decodee (periode de bit / 3). Diagnostic seulement
 * (te= sur la ligne RX) : il ne regle plus l'emission. */
static volatile int s_last_te = 455;
int cc1101_last_te(void) { return s_last_te; }
/* Diagnostic radio expose a l'UI : detection de la puce + resultat du self-test TX. */
static int     s_tx_ok   = -1;      /* -1=non teste, 0=HS, 1=OK (puce passe en TX) */
static uint8_t s_partnum = 0xFF;    /* CC1101 attendu : PARTNUM 0x00, VERSION 0x04/0x14 */
static uint8_t s_version = 0xFF;
/* GDO0 libre (issue #60) : -1 = non teste, 1 = libre, 0 = tenu par un autre composant
 * (s_gdo0_lvl = niveau auquel il est tenu). */
static int s_gdo0 = -1, s_gdo0_lvl = -1;
int cc1101_gdo0_state(int *level) { if (level) *level = s_gdo0_lvl; return s_gdo0; }
void cc1101_get_diag(int *tx_ok, uint8_t *partnum, uint8_t *version) {
    if (tx_ok)   *tx_ok   = s_tx_ok;
    if (partnum) *partnum = s_partnum;
    if (version) *version = s_version;
}
int g_tx_marc = -1;   /* MARCSTATE lu juste apres le dernier STX (0x13=TX). Diagnostic expose via HTTP. */
static spi_device_handle_t s_spi = NULL;
static rmt_channel_handle_t s_cap = NULL;
static QueueHandle_t s_capq = NULL;
/* Buffer de reception RMT. Sur ESP32-S3 avec DMA, ce buffer DOIT etre en RAM
 * interne DMA-capable et aligne 64 octets, sinon le GDMA lit/ecrit les mauvaises
 * lignes de cache -> symboles parasites (glitches ~55 us) et corruption silencieuse
 * (cf esp-idf #12564, FastLED #2156). Un simple tableau statique ne garantit NI
 * l'alignement NI MALLOC_CAP_DMA. On l'alloue donc a l'init avec heap_caps. */
#define CAP_SYMBOLS KEELOQ_CAP_SYMBOLS   /* source unique (keeloq_decode.h) */
#if SOC_RMT_SUPPORT_DMA
#include "rx_dma.h"   /* decoupage DMA de l'ecoute, deduit de profiles.json : voir cc1101_capture_init */
_Static_assert(CAP_SYMBOLS == RX_CAP_SYMBOLS, "rx_dma.h decoupe le buffer que l'ecoute alloue");
/* Avec la file pleine, le DMA a pu ecrire RX_EVENT_QUEUE_DEPTH + 1 descripteurs apres le dernier
 * evenement traite : la zone sure de l'anneau (rx_stream.h) doit encore tenir deux trames. */
_Static_assert(CAP_SYMBOLS >= RX_DMA_NODE_SYMBOLS * (RX_EVENT_QUEUE_DEPTH + 1) + 2 * RX_FRAME_SYMBOLS_MIN,
               "l'anneau de l'ecoute est trop petit pour la profondeur de file et la trame la plus courte");
#define CAPBUF_ALIGN RX_DMA_ALIGN_MAX   /* buffer aligne pour le GDMA (une seule definition : rx_dma.h) */
#else
#define CAPBUF_ALIGN sizeof(rmt_symbol_word_t)   /* sans DMA, l'alignement d'un symbole suffit */
#endif
_Static_assert(sizeof(kq_sym_t) == sizeof(rmt_symbol_word_t), "kq_sym_t doit avoir la meme disposition que rmt_symbol_word_t");
static rmt_symbol_word_t *s_capbuf = NULL;
static size_t s_capbuf_sz = 0;
/* Evenements de reception perdus (file pleine) : l'ecoute continue ne sait plus ou elle en est. */
static volatile uint32_t s_capq_drops = 0;
#if SOC_RMT_SUPPORT_DMA
/* ── Ecoute continue (S3), voir rx_stream.h ──────────────────────────────────
 * s_live : la puce est en RX et la reception RMT tourne sur l'anneau DMA, suivie par s_rs. La
 * fenetre d'ecoute suivante CONTINUE ce flux au lieu de repartir de zero. Toute autre operation
 * sur la puce (emission, changement de radio ou de frequence, capture brute, balayage...) l'arrete
 * d'abord (cc1101_rx_listen_stop) ; un changement de gain, qui peut venir d'une autre tache sans
 * le bus, la marque seulement a re-armer (s_live_stale). */
static bool s_live = false;
static rx_stream_t s_rs;
static kq_sym_t *s_work = NULL;   /* l'anneau recopie a plat pour le decodeur */
static uint32_t s_drops_seen = 0;
/* Un evenement de reception est arrive (radio 0 ou suivantes) : l'ecoute de toutes les radios
 * attend sur ce signal, puis vide les deux files. Compteur borne : un signal de trop ne coute
 * qu'un tour de boucle. */
static SemaphoreHandle_t s_rx_sig = NULL;
#define RX_SIG_MAX 64
/* Silence qui termine une reception : 32 ms, au-dela de la garde HCS (~16-23 ms) et de l'inter-trame
 * Somfy, sous le plafond du compteur RMT (15 bits a 1 MHz). Une rafale reste une seule reception. */
#define RX_IDLE_END_NS 32000000

/* ── Ecoute de TOUTES les radios (carte a plusieurs radios, S3) ─────────────────
 * Le plan vient de rx_frames.h, engendre depuis profiles.json et la carte : quel decodeur ecoute
 * sur quelle radio, et le reglage d'ecoute des radios suivantes (centre, bande passante, debit).
 * La radio 0 garde sa capture DMA (s_cap). Le S3 n'a qu'UN canal RMT de reception avec DMA : les
 * radios suivantes prennent chacune un canal sans DMA, en reception partielle (ping-pong). Le
 * pilote y reutilise son petit tampon des le rappel : le rappel (ISR) recopie donc les symboles
 * dans un anneau propre a la radio, puis signale l'evenement sur une file commune. rx_stream y
 * applique les memes regles que sur l'anneau DMA (zone sure, trames en cours, #39). */
#define RX_MULTI (CC1101_COUNT > 1)
_Static_assert(RX_LISTEN_RADIOS == CC1101_COUNT, "rx_frames.h et board_pins.h ne decrivent pas la meme carte");
typedef struct { int radio; int dec; uint32_t khz, bw_khz, drate_baud; bool agc_hyst; } rx_listen_decl_t;
static const rx_listen_decl_t s_listen_decl[RX_LISTEN_DECL_COUNT] = RX_LISTEN_DECL_INIT;
static const uint32_t s_listen_default[CC1101_COUNT] = RX_LISTEN_DEFAULT_KHZ_INIT;
static bool s_listen_tuned[CC1101_COUNT];   /* un reglage de profil a ete pose (a rendre a l'arret) */
static rx_stream_decoders_t s_listen_decs[CC1101_COUNT];   /* decodeurs actifs par radio (du plan) */
static bool s_live_all = false;   /* s_live porte sur TOUTES les radios (cc1101_rx_listen_frame) */
#if RX_MULTI
/* Un demi-bloc de memoire RMT : la granularite du ping-pong d'un canal sans DMA d'un bloc. */
#define RX_SEC_CHUNK (RX_SEC_MEM_BLOCKS * SOC_RMT_MEM_WORDS_PER_CHANNEL / 2)
#define RX_SEC_RING  RX_SEC_RING_SYMBOLS
_Static_assert(RX_SEC_RING >= RX_SEC_CHUNK * (RX_EVENT_QUEUE_DEPTH + 1) + 2 * (SOMFY_RTS_MAX_PULSES / 2 + 1),
               "l'anneau d'une radio secondaire ne tient pas la file pleine et deux trames Somfy");
typedef struct { uint8_t radio; uint8_t is_last; uint16_t off, num; } rx_sec_ev_t;
static rmt_channel_handle_t s_lcap[CC1101_COUNT];                    /* [0] inutilise : radio 0 = s_cap */
static rmt_symbol_word_t s_lbuf[CC1101_COUNT][RX_SEC_CHUNK];         /* tampon du pilote */
static kq_sym_t s_lring[CC1101_COUNT][RX_SEC_RING];
static volatile uint16_t s_lw[CC1101_COUNT];                         /* ecriture dans l'anneau (ISR) */
static rx_stream_t s_lrs[CC1101_COUNT];
static QueueHandle_t s_lq = NULL;
static volatile uint32_t s_lq_drops = 0;
static uint32_t s_lq_drops_seen = 0;
static bool s_lcap_failed[CC1101_COUNT];   /* canal impossible a creer : la radio n'ecoute pas */
static esp_err_t s_lrx_err[CC1101_COUNT];   /* dernier code de rmt_receive (diagnostic) */
static uint32_t s_lpend[CC1101_COUNT];      /* symboles notes depuis le dernier decodage */
static uint32_t s_lrecv[CC1101_COUNT];      /* symboles de la reception en cours (diagnostic) */
#define RX_LREC_N 48
static uint32_t s_lrec_len[RX_LREC_N], s_lrec_ms[RX_LREC_N], s_lrec_n;   /* dernieres receptions de la radio 1 */
/* Decodage par paquets : dans le bruit, la radio 433 signale un evenement tous les RX_SEC_CHUNK
 * symboles ; decoder a chacun saturerait la tache. On decode tous les RX_SEC_DECODE symboles (et a
 * chaque fin de reception), sous la zone sure de l'anneau pour ne rien perdre. */
#define RX_SEC_DECODE (RX_SEC_DECODE_EVENTS * RX_SEC_CHUNK)
_Static_assert(RX_SEC_DECODE + RX_SEC_CHUNK * (RX_EVENT_QUEUE_DEPTH + 1) < RX_SEC_RING,
               "le decodage par paquets doit rester dans la zone sure de l'anneau");
#endif
/* Diagnostic de l'ecoute par radio (DIAG ECOUTE, switch DEBUG) : de quoi trancher entre une capture
 * muette (aucun evenement) et un decodage qui echoue (evenements, symboles, mais 0 trame). */
typedef struct { uint32_t events, syms, max_part, partials, overruns, arms, frames[RX_DEC_COUNT]; } rx_diag_radio_t;
static rx_diag_radio_t s_rxr[CC1101_COUNT];
static int64_t s_rxr_t0 = 0;
#endif
/* RX et auto-capture partagent l'unique canal RMT s_cap sur GDO0 (memoire RMT limitee). */
static cc1101_rx_cb_t     s_rx_cb = NULL;
static TaskHandle_t       s_rx_task = NULL;
static volatile bool      s_rx_running = false;

/* --- Registers CC1101 --- */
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

/* Strobes */
#define CC_SRES     0x30
#define CC_SIDLE    0x36
#define CC_STX      0x35
#define CC_SRX      0x34
#define CC_SFTX     0x3B
#define CC_SFRX     0x3A

/* AGCCTRL0 de la reception OOK : decision ASK/OOK a 8 dB, simple ou avec une grande hysteresis.
 * Mesures de Pascal le 2026-10-31 (portail CAME 433, voir cc1101_rx_capture_pulses) : en simple,
 * l'AGC remonte le gain dans les creux et le seuil bascule sur le bruit (parasites de 52 a 55 us) ;
 * l'hysteresis garde les fronts et tue ces re-bascules. Le catalogue dit quelle bande la veut
 * (rx.agc_hysteresis, rx_frames.h). */
#define CC_AGCCTRL0_OOK_8DB       0x91
#define CC_AGCCTRL0_OOK_8DB_HYST  0xD1

/* Config array: OOK 868.425 MHz ~1550 baud asynchronous mode */
static const struct { uint8_t reg, val; } s_regs[] = {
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

static void cs_low(void)  { gpio_set_level(CC1101_PIN_CS, 0); }
static void cs_high(void) { gpio_set_level(CC1101_PIN_CS, 1); }

static void spi_xfer(uint8_t *tx, uint8_t *rx, size_t n) {
    spi_transaction_t t = { .length = 8 * n, .tx_buffer = tx, .rx_buffer = rx };
    spi_device_polling_transmit(s_spi, &t);
}

/* Ecritures VERIFIEES. Mesure 2026-10-09 (D1 mini ESP32 + module CC1101) : apres une rafale
 * de ~5-10 acces SPI (lectures comprises), le CC1101 ignorait les ecritures pendant moins
 * d'1 ms. Il repondait bien en mode ecriture (octet d'etat 0x0F) mais ne gardait pas la
 * valeur ; lectures et strobes passaient. Ce defaut-la ne dependait ni de la frequence SPI ni
 * du DMA. Sans
 * verification, l'init perdait au hasard MCSM1/MCSM0/FREND0/TEST* et le PATABLE : puissance
 * d'emission et modulation fausses, sans aucun message. Le defaut a disparu apres une
 * coupure d'alimentation (puce en surconsommation, elle chauffait) : la verification sert a
 * le rendre VISIBLE (spi_retries/spi_fails dans /api/diag) et a s'en remettre.
 * On relit donc chaque registre de config et on reessaie apres 1 ms.
 *
 * LIMITE de cette verification, mesuree le 2026-11-29 (docs/MESURES-RF.md) : elle ne couvre que les
 * registres. Une ecriture EN RAFALE (file d'emission) ne se relit pas, et a 6 MHz elle sortait a
 * l'antenne avec des octets decales d'un bit, spi_retries et spi_fails restant a 0. D'ou le bus a
 * 1 MHz (tools/gen_board.py). Une emission par la file ne se valide qu'avec un recepteur independant. */
static uint32_t s_spi_retries, s_spi_fails;
void cc1101_spi_stats(uint32_t *retries, uint32_t *fails) {
    if (retries) *retries = s_spi_retries;
    if (fails)   *fails   = s_spi_fails;
}

static void write_raw(uint8_t addr, uint8_t val) {
    uint8_t tx[2] = {addr, val}, rx[2];
    cs_low(); spi_xfer(tx, rx, 2); cs_high();
}

void cc1101_write_reg(uint8_t addr, uint8_t val) {
    cc1101_rx_listen_stop();   /* une ecriture change l'etat de la puce : l'ecoute continue s'arrete */
    for (int i = 0; ; i++) {
        write_raw(addr, val);
        if (addr > 0x2E || cc1101_read_reg(addr) == val) return;   /* au-dela : pas relisible */
        if (i == 5) {
            s_spi_fails++;
            ESP_LOGE(TAG, "ecriture registre 0x%02X=0x%02X non prise apres %d essais", addr, val, i + 1);
            return;
        }
        s_spi_retries++;
        esp_rom_delay_us(1000);
    }
}

uint8_t cc1101_read_reg(uint8_t addr) {
    uint8_t tx[2] = {addr | 0x80, 0}, rx[2];
    cs_low(); spi_xfer(tx, rx, 2); cs_high();
    return rx[1];
}

static void strobe(uint8_t s) {
    uint8_t tx = s, rx;
    cs_low(); spi_xfer(&tx, &rx, 1); cs_high();
}

/* Arrete l'ecoute continue : puce en IDLE, GDO0 rendu au GPIO. Sans effet si elle ne tourne pas
 * (et toujours sans effet hors S3). Appelee en tete de chaque fonction qui pilote la puce, et par
 * radio.c avant toute operation qui n'est pas l'ecoute permanente. Le RMT n'est PAS desactive ici :
 * la puce en IDLE ne sort plus rien sur GDO0, et chaque operation qui reprend GDO0 (emission,
 * capture) desactive ou recree le canal elle-meme, comme avant l'ecoute continue. */
#if SOC_RMT_SUPPORT_DMA && RX_MULTI
static void listen_tune_restore(int r);
#endif
void cc1101_rx_listen_stop(void) {
#if SOC_RMT_SUPPORT_DMA
    if (!s_live) return;
    s_live = false;
#if RX_MULTI
    /* Toutes les radios ecoutaient : chacune repasse en IDLE, reprend son reglage, et son canal
     * s'arrete. Une seule operation radio, sur n'importe quelle puce, arrete donc l'ecoute des DEUX :
     * elles partagent le bus SPI, et l'operation attend la puce en IDLE comme avant. */
    if (s_live_all) {
        const int keep = s_active;
        for (int r = 1; r < CC1101_COUNT; r++) {
            if (s_lcap[r]) rmt_disable(s_lcap[r]);
            s_active = r;
            strobe(CC_SIDLE);
            listen_tune_restore(r);
            gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
        }
        s_active = keep;
    }
#endif
    s_live_all = false;
    strobe(CC_SIDLE);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
#endif
}

/* ── Acces mode PAQUET (FIFO + strobes), pour un backend FSK. Transferts burst bornes a 31 octets
 * utiles. Le chemin OOK n'en a pas besoin. ── */
void cc1101_strobe_cmd(uint8_t s) { cc1101_rx_listen_stop(); strobe(s); }

void cc1101_write_burst(uint8_t addr, const uint8_t *buf, size_t len) {
    cc1101_rx_listen_stop();
    if (!buf || len == 0 || len > 31) return;
    uint8_t tx[32], rx[32];
    tx[0] = addr | 0x40;   /* bit burst */
    for (size_t i = 0; i < len; i++) tx[i + 1] = buf[i];
    cs_low(); spi_xfer(tx, rx, len + 1); cs_high();
}

void cc1101_read_burst(uint8_t addr, uint8_t *buf, size_t len) {
    cc1101_rx_listen_stop();   /* une lecture de la FIFO change l'etat de la puce */
    if (!buf || len == 0 || len > 31) return;
    uint8_t tx[32] = {0}, rx[32];
    tx[0] = addr | 0xC0;   /* bits burst + lecture */
    cs_low(); spi_xfer(tx, rx, len + 1); cs_high();
    for (size_t i = 0; i < len; i++) buf[i] = rx[i + 1];
}

/* Reapplique la config OOK/Profalux (restaure la modulation apres un passage FSK). */
void cc1101_apply_config_ook(void) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    strobe(CC_SIDLE);
    for (size_t i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++)
        cc1101_write_reg(s_regs[i].reg, s_regs[i].val);
    /* PATABLE OOK (burst) : index0=eteint 0x00, index1=puissance 0xC0 (comme l'init) */
    uint8_t tx[3] = { CC_PATABLE | 0x40, 0x00, 0xC0 }, rx[3];
    cs_low(); spi_xfer(tx, rx, 3); cs_high();
}

/* Configure la radio ACTIVE : GPIO (CS/GDO0), reset, registres, PATABLE, porteuse.
 * Le bus SPI est partage et deja initialise par cc1101_init. Renvoie 0 si la puce
 * repond (PARTNUM 0x00), -1 sinon. */
static int cc1101_configure_active_chip(void) {
    gpio_config_t io_cs = { .pin_bit_mask = 1ULL << CC1101_PIN_CS,
                            .mode = GPIO_MODE_OUTPUT };
    gpio_config(&io_cs);
    cs_high();

    gpio_config_t io_gdo = { .pin_bit_mask = 1ULL << CC1101_PIN_GDO0,
                             .mode = GPIO_MODE_INPUT_OUTPUT };
    gpio_config(&io_gdo);

    /* Reset + configure */
    strobe(CC_SRES);
    vTaskDelay(pdMS_TO_TICKS(10));
    for (size_t i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++) {
        cc1101_write_reg(s_regs[i].reg, s_regs[i].val);
    }
    /* PATABLE (burst) pour OOK : index0=eteint (bit 0), index1=puissance (bit 1). */
    for (int i = 0; ; i++) {   /* ecriture verifiee (relue en burst), voir cc1101_write_reg */
        uint8_t tx[3] = { CC_PATABLE | 0x40, 0x00, 0xC0 }, rx[3];
        cs_low(); spi_xfer(tx, rx, 3); cs_high();
        uint8_t tr[3] = { CC_PATABLE | 0xC0, 0, 0 }, rr[3];
        cs_low(); spi_xfer(tr, rr, 3); cs_high();
        if (rr[1] == 0x00 && rr[2] == 0xC0) break;
        if (i == 5) {
            s_spi_fails++;
            ESP_LOGE(TAG, "PATABLE non pris (lu %02X,%02X) : puissance d'emission fausse", rr[1], rr[2]);
            break;
        }
        s_spi_retries++;
        esp_rom_delay_us(1000);
    }
    /* La radio primaire (index 0) garde la porteuse Profalux de s_regs (868,425 MHz) ; une
     * radio secondaire (p.ex. 433) pose la porteuse declaree par la carte. */
    if (s_active != 0 && s_radios[s_active].carrier_khz)
        cc1101_set_freq_khz(s_radios[s_active].carrier_khz);
    s_chip_khz[s_active] = s_freq_khz;   /* fige la porteuse de cette radio */

    uint8_t partnum = cc1101_read_reg(CC_PARTNUM | 0x40);
    uint8_t version = cc1101_read_reg(0x31 | 0x40);   /* VERSION : ~0x04/0x14 sur un vrai CC1101 */
    uint8_t marc    = cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F;
    s_part[s_active] = partnum; s_ver[s_active] = version;             /* presence par radio (/api/radios) */
    if (s_active == 0) { s_partnum = partnum; s_version = version; }   /* diag UI detaille = radio primaire */
    ESP_LOGI(TAG, "radio %d (CS=%d GDO0=%d) PARTNUM=0x%02X VERSION=0x%02X (attendu 0x00/0x04-0x14) MARCSTATE=0x%02X",
             s_active, s_radios[s_active].cs, s_radios[s_active].gdo0, partnum, version, marc);
    return (partnum == 0x00) ? 0 : -1;
}

int cc1101_init(void) {
#if BOARD_HAS_INIT_GPIO
    /* Broches menees a un niveau fixe AVANT le bus SPI, declarees par la carte (voir
     * board_pins.h / boards/<carte>.json, champ init_gpio) : alimentation de la radio,
     * selection de bande, CS des peripheriques d'un SPI partage tenus hauts. Une carte
     * qui n'en declare pas (BOARD_HAS_INIT_GPIO 0), comme la Super, ne compile rien ici :
     * les numeros de broches ne sont ecrits nulle part dans le C. Retour #112 (@mckbrmn),
     * carte LILYGO T-Embed CC1101 ou l'ecran et la carte SD partagent le bus du CC1101. */
    {
        static const struct { int pin; int level; } init_gpio[] = BOARD_INIT_GPIO;
        for (int i = 0; i < BOARD_INIT_GPIO_COUNT; i++) {
            gpio_set_direction(init_gpio[i].pin, GPIO_MODE_OUTPUT);
            gpio_set_level(init_gpio[i].pin, init_gpio[i].level);
        }
    }
#endif
    /* Defauts PAR RADIO (issue #95) : gain nominal, TE nominal, options off. main.c les
     * ecrase ensuite par les reglages NVS de chaque radio (apply_radio_config). */
    for (int i = 0; i < CC1101_COUNT; i++) {
        s_rx_gain[i] = 0x27; s_tx_te[i] = TX_TE_DEFAULT_US; s_tx_rpt[i] = false; s_tx_rmt[i] = false;
    }
    /* Bus SPI partage par toutes les radios, initialise une seule fois. SCK/MISO/MOSI
     * sont communs ; CS manuel (spics_io_num=-1) : cs_low/cs_high abaissent la broche CS
     * de la radio active. On configure ensuite CHAQUE radio declaree (issue #95). */
    spi_bus_config_t bus = {
        .miso_io_num = CC1101_PIN_MISO, .mosi_io_num = CC1101_PIN_MOSI,
        .sclk_io_num = CC1101_PIN_SCK, .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = 32,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(CC1101_SPI_HOST, &bus, SPI_DMA_CH_AUTO));

    spi_device_interface_config_t dev = {
        .clock_speed_hz = CC1101_SPI_FREQ_HZ, .mode = 0,
        .spics_io_num = -1, .queue_size = 4,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(CC1101_SPI_HOST, &dev, &s_spi));

    int rc0 = -1;
    for (int i = 0; i < CC1101_COUNT; i++) {
        s_active = i;
        int rc = cc1101_configure_active_chip();
        if (i == 0) rc0 = rc;   /* le code de retour est celui de la radio primaire */
    }
    s_active = 0;               /* on rend la main sur la radio primaire (868) */
    s_freq_khz = s_chip_khz[0];
    return rc0;
}

/* Synchronous bit-bang OOK on GDO0. Codage PWM HCS30x mesure le 2026-08-10 :
 *   Te=455us, periode de bit = 3*Te = 1365us.
 *   symbole H455 L910 (H<L)  et  symbole H910 L455 (H>L).
 * POLARITE (quel symbole = logique 1) NON etablie avec une seule telecommande :
 * on applique la convention "bit=1 si H<L" du decode, A CONFIRMER empiriquement
 * (si l'appairage echoue, inverser PFX_TX_INVERT). */
#ifndef PFX_TX_INVERT
#define PFX_TX_INVERT 0
#endif
static void ook_bit(bool one) {
    if (PFX_TX_INVERT) one = !one;
    if (one) {  /* symbole H455 L910 */
        gpio_set_level(CC1101_PIN_GDO0, 1); esp_rom_delay_us(455);
        gpio_set_level(CC1101_PIN_GDO0, 0); esp_rom_delay_us(910);
    } else {    /* symbole H910 L455 */
        gpio_set_level(CC1101_PIN_GDO0, 1); esp_rom_delay_us(910);
        gpio_set_level(CC1101_PIN_GDO0, 0); esp_rom_delay_us(455);
    }
}

/* Frequence porteuse (profil radio). Ecrite en IDLE ; le synthetiseur se recalibre au
 * prochain passage en RX/TX (MCSM0 FS_AUTOCAL). Relue pour verifier : sur certains montages
 * le CC1101 ignore une ecriture juste apres une rafale d'acces SPI, d'ou 3 essais espaces. */
uint32_t cc1101_get_freq_khz(void) { return s_freq_khz; }

/* Rend active la radio idx (0 = primaire 868). Rebranche la capture RMT sur son GDO0 si
 * l'ecoute etait armee, et restaure la porteuse figee de cette radio. 0=OK, -1=index hors
 * borne. A appeler sous le mutex radio (voir radio.c). */
int cc1101_select(int idx) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    if (idx < 0 || idx >= CC1101_COUNT) return -1;
    if (idx == s_active) return 0;
    bool had_cap = (s_cap != NULL);
    /* rmt_del_channel EXIGE un canal desactive (ESP-IDF rmt_rx.c : sinon ESP_ERR_INVALID_STATE,
     * le canal n'est PAS libere). En ecoute permanente s_cap est ENABLE : sans ce rmt_disable,
     * la suppression echoue en silence, le canal DMA fuit, et re-creer sur le nouveau GDO0 rend
     * "no free rx channels" -> s_cap NULL -> toute RX sur la radio secondaire (capture, reception,
     * calage 433) echoue instantanement. Le sweep y echappe : il lit le registre RSSI, pas le RMT. */
    if (s_cap) { rmt_disable(s_cap); rmt_del_channel(s_cap); s_cap = NULL; }   /* capture liee a l'ancien GDO0 */
    s_active = idx;
    s_freq_khz = s_chip_khz[idx];                          /* cache = porteuse de cette radio */
    if (had_cap && cc1101_capture_init() != 0)             /* re-cree la capture sur le nouveau GDO0 */
        ESP_LOGE(TAG, "cc1101_select(%d) : recreation de la capture RMT sur GDO0 KO", idx);
    return 0;
}

int cc1101_set_freq_khz(uint32_t khz) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    uint32_t w = radio_cc1101_freq_word(khz);
    uint8_t f2 = (w >> 16) & 0xFF, f1 = (w >> 8) & 0xFF, f0 = w & 0xFF;
    strobe(CC_SIDLE);
    for (int i = 0; i < 3; i++) {
        cc1101_write_reg(CC_FREQ2, f2); cc1101_write_reg(CC_FREQ1, f1); cc1101_write_reg(CC_FREQ0, f0);
        if (cc1101_read_reg(CC_FREQ2) == f2 && cc1101_read_reg(CC_FREQ1) == f1 && cc1101_read_reg(CC_FREQ0) == f0) {
            s_freq_khz = khz;
            s_chip_khz[s_active] = khz;   /* fige la porteuse de la radio active */
            ESP_LOGI(TAG, "frequence %u kHz (FREQ %02X %02X %02X)", (unsigned)khz, f2, f1, f0);
            return 0;
        }
        esp_rom_delay_us(1000);
    }
    ESP_LOGE(TAG, "frequence %u kHz NON prise (FREQ relu %02X %02X %02X)", (unsigned)khz,
             cc1101_read_reg(CC_FREQ2), cc1101_read_reg(CC_FREQ1), cc1101_read_reg(CC_FREQ0));
    return -1;
}

/* Auto-test d'emission : passe en TX, lit MARCSTATE (0x13 = porteuse ON),
 * module ~300 ms puis revient a IDLE. Prouve que la puce emet, sans recepteur. */
/* GDO0 est-il libre pour l'emission ? Sur une carte non standard, le fil peut rejoindre un autre
 * composant (Ebyte E07-900MBL : le STM8 de la carte, issue #59). Le CC1101 lache GDO0 (haute
 * impedance), l'ESP32 le lit en entree avec son tirage interne vers le haut puis vers le bas :
 * s'il suit les deux, rien ne le pilote ; s'il reste bloque, un autre composant le tient.
 * On ne force jamais le fil : forcer et relire sa propre broche ne voit pas une sortie plus
 * faible que celle de l'ESP32 (mesure, issue #60). Limite : ne voit ni un tampon a sens unique,
 * ni un fil coupe. */
static void gdo0_free_test(void) {
    strobe(CC_SIDLE);
    cc1101_write_reg(CC_IOCFG0, 0x2E);   /* GDO0 haute impedance cote CC1101 */
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT);
    gpio_set_pull_mode(CC1101_PIN_GDO0, GPIO_PULLUP_ONLY);   esp_rom_delay_us(200);
    int hi = gpio_get_level(CC1101_PIN_GDO0);
    gpio_set_pull_mode(CC1101_PIN_GDO0, GPIO_PULLDOWN_ONLY); esp_rom_delay_us(200);
    int lo = gpio_get_level(CC1101_PIN_GDO0);
    gpio_set_pull_mode(CC1101_PIN_GDO0, GPIO_FLOATING);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
    gpio_set_level(CC1101_PIN_GDO0, 0);
    cc1101_write_reg(CC_IOCFG0, 0x0D);   /* configuration normale */
    s_gdo0 = (hi == 1 && lo == 0) ? 1 : 0;
    s_gdo0_lvl = s_gdo0 ? -1 : hi;
    if (s_gdo0) ESP_LOGI(TAG, "GDO0 libre (suit les tirages haut et bas)");
    else ESP_LOGW(TAG, "GDO0 tenu a %d par un autre composant : l'emission n'atteindra pas le CC1101", hi);
}

int cc1101_tx_selftest(void) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    gdo0_free_test();
    strobe(CC_STX);
    esp_rom_delay_us(1000);
    uint8_t m1 = cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F;
    for (int i = 0; i < 300; i++) {   /* porteuse modulee 1kHz pendant ~300ms */
        gpio_set_level(CC1101_PIN_GDO0, 1); esp_rom_delay_us(500);
        gpio_set_level(CC1101_PIN_GDO0, 0); esp_rom_delay_us(500);
    }
    uint8_t m2 = cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F;
    strobe(CC_SIDLE);
    ESP_LOGI(TAG, "TX SELFTEST: MARCSTATE post-STX=0x%02X, pendant modulation=0x%02X "
                  "(0x13=TX porteuse ON, 0x01=IDLE=rien)", m1, m2);
    s_tx_ok = (m1 == 0x13 || m2 == 0x13) ? 1 : 0;   /* pour le diagnostic UI */
    return s_tx_ok ? 0 : -1;
}

int cc1101_tx_ook_frame(const uint8_t *frame, size_t bits) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    strobe(CC_STX);
    esp_rom_delay_us(800);   /* laisse le PLL se caler (FS_AUTOCAL) avant de moduler */

    /* Preuve d'emission : lit MARCSTATE une fois par boot. 0x13=TX (porteuse ON). */
    static bool s_marc_logged = false;
    if (!s_marc_logged) {
        s_marc_logged = true;
        uint8_t m = cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F;
        ESP_LOGI(TAG, "TX MARCSTATE=0x%02X (0x13=TX porteuse ON, 0x01=IDLE=rien emis)", m);
    }

    /* Preambule: 23 alternances de Te (mesure) */
    for (int i = 0; i < PROFALUX_PREAMBLE_ELEMENTS; i++) {
        gpio_set_level(CC1101_PIN_GDO0, (i & 1) == 0);  /* H,L,H,L... */
        esp_rom_delay_us(PROFALUX_TE_US);
    }
    /* Header: silence ~4450us low */
    gpio_set_level(CC1101_PIN_GDO0, 0); esp_rom_delay_us(PROFALUX_HEADER_US);

    /* Data bits MSB first */
    for (size_t i = 0; i < bits; i++) {
        bool b = (frame[i / 8] >> (7 - (i % 8))) & 1;
        ook_bit(b);
    }
    gpio_set_level(CC1101_PIN_GDO0, 0);
    esp_rom_delay_us(2000);  /* Inter-frame gap */
    strobe(CC_SIDLE);
    return 0;
}

/* ── Emission par le RMT ──
 * Meme forme d'onde que le bit-bang ci-dessous, mais chaque duree est tenue par le
 * materiel : une interruption (WiFi) ne peut plus allonger un TE et casser la trame.
 * Le silence entre deux trames est un symbole, lui aussi exact.
 *
 * Memoire RMT : sur ESP32, le canal de reception s_cap prend les 512 symboles, c'est-a-dire
 * les 8 blocs ; il ne reste rien pour un canal d'emission permanent. La reception est de
 * toute facon coupee pendant une emission : on la libere, on cree un canal d'emission de
 * SOC_RMT_MEM_WORDS_PER_CHANNEL symboles (l'encodeur le recharge au fil de l'eau), on emet,
 * puis on rend GDO0 au GPIO et on recree la reception a l'identique. */
#define TX_SYM_MAX (PROFALUX_PREAMBLE_ELEMENTS / 2 + 1 + 80)   /* preambule + entete + 80 bits */
_Static_assert(PROFALUX_PREAMBLE_ELEMENTS % 2 == 1, "le dernier element haut du preambule est suivi de l'entete");
static rmt_symbol_word_t s_txsym[2][TX_SYM_MAX];   /* 1re trame, et repetitions (sous le mutex radio) */

/* Une trame en symboles RMT (1 tic = 1 us). rpt65 = valeur forcee du bit 65, ou 0 pour le
 * laisser tel quel ; gap = silence apres la trame. Renvoie le nombre de symboles. */
static size_t tx_frame_syms(rmt_symbol_word_t *sy, const char *bits, int n, char rpt65,
                            uint32_t te, uint32_t te2, uint32_t hdr, uint32_t gap) {
    size_t k = 0;
    for (int i = 0; i + 1 < PROFALUX_PREAMBLE_ELEMENTS; i += 2)   /* H,L,H,L... (Te chacun) */
        sy[k++] = (rmt_symbol_word_t){ .duration0 = te, .level0 = 1, .duration1 = te, .level1 = 0 };
    sy[k++] = (rmt_symbol_word_t){ .duration0 = te, .level0 = 1, .duration1 = hdr, .level1 = 0 };
    for (int i = 0; i < n && k < TX_SYM_MAX; i++) {
        const char b = (rpt65 && i == 65) ? rpt65 : bits[i];
        sy[k++] = (b == '1')
            ? (rmt_symbol_word_t){ .duration0 = te,  .level0 = 1, .duration1 = te2, .level1 = 0 }
            : (rmt_symbol_word_t){ .duration0 = te2, .level0 = 1, .duration1 = te,  .level1 = 0 };
    }
    sy[k - 1].duration1 += gap;   /* bas du dernier bit + silence (< 32767 us : tient sur 15 bits) */
    return k;
}

/* Emet la rafale par le RMT. Appele en TX (STX fait), reception desactivee. Renvoie 0 si
 * la rafale est partie ; sinon -1, rien n'a ete emis et l'appelant passe au bit-bang.
 * Dans les deux cas, la reception est recreee et active en sortie. */
static int tx_rmt_burst(const char *bits, int n, int repeats, bool rpt,
                        uint32_t te, uint32_t te2, uint32_t hdr, uint32_t gap) {
    if (s_cap) { rmt_del_channel(s_cap); s_cap = NULL; }   /* deja desactive par l'appelant */
    rmt_channel_handle_t tx = NULL;
    rmt_encoder_handle_t enc = NULL;
    rmt_tx_channel_config_t tc = {
        .gpio_num = CC1101_PIN_GDO0, .clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 1000000,
        .mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL, .trans_queue_depth = 4,
    };
    rmt_copy_encoder_config_t ec = {};   /* structure vide */
    int rc = -1;
    if (rmt_new_tx_channel(&tc, &tx) != ESP_OK) { tx = NULL; ESP_LOGW(TAG, "TX RMT : canal KO, bit-bang"); goto out; }
    if (rmt_new_copy_encoder(&ec, &enc) != ESP_OK) { enc = NULL; ESP_LOGW(TAG, "TX RMT : encodeur KO, bit-bang"); goto out; }
    if (rmt_enable(tx) != ESP_OK) { ESP_LOGW(TAG, "TX RMT : activation KO, bit-bang"); goto out; }
    /* 1re trame (RPT force a 0 si l'option est active), puis les repetitions (RPT a 1). */
    size_t n0 = tx_frame_syms(s_txsym[0], bits, n, rpt ? '0' : 0, te, te2, hdr, gap);
    size_t n1 = tx_frame_syms(s_txsym[1], bits, n, rpt ? '1' : 0, te, te2, hdr, gap);
    rmt_transmit_config_t xc = { .loop_count = 0, .flags.eot_level = 0 };
    const int64_t t0 = esp_timer_get_time();
    rc = 0;
    for (int r = 0; r < repeats && rc == 0; r++) {   /* en file : les trames s'enchainent sans trou */
        if (rmt_transmit(tx, enc, r ? s_txsym[1] : s_txsym[0], (r ? n1 : n0) * sizeof(rmt_symbol_word_t), &xc) != ESP_OK)
            rc = r ? -2 : -1;   /* -2 : une partie est partie, on n'en remet pas une couche en bit-bang */
    }
    if (rmt_tx_wait_all_done(tx, 5000) != ESP_OK) ESP_LOGW(TAG, "TX RMT : fin de rafale non confirmee");
    /* Duree mesuree : la rafale dure repeats x (trame + silence), au tic pres. Un ecart
     * signale un probleme d'emission. */
    else ESP_LOGW(TAG, "TX RMT : %d trame(s) en %lld ms (attendu ~%lu ms)", repeats,
                  (long long)((esp_timer_get_time() - t0) / 1000),
                  (unsigned long)((uint64_t)repeats * (PROFALUX_PREAMBLE_ELEMENTS * te + hdr
                                  + (uint64_t)n * (te + te2) + gap) / 1000));
    rmt_disable(tx);
out:
    if (enc) rmt_del_encoder(enc);
    if (tx) rmt_del_channel(tx);
    /* GDO0 rendu au GPIO (sortie bas) pour le bit-bang et l'auto-test, puis reception recreee. */
    gpio_set_level(CC1101_PIN_GDO0, 0);
    esp_rom_gpio_connect_out_signal(CC1101_PIN_GDO0, SIG_GPIO_OUT_IDX, false, false);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
    if (cc1101_capture_init() != 0) ESP_LOGE(TAG, "TX RMT : reception non recreee");
    memprobe("tx-rmt-fin");
    return rc == -2 ? 0 : rc;
}

/* Rejoue une trame brute (chaine de bits '0'/'1' en ordre du fil) en OOK :
 * preambule + entete + symboles HCS30x. Sert au replay d'une trame captee. */
int cc1101_tx_raw_bits(const char *bits, int n, int repeats) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    memprobe("tx-debut");
    /* UNE seule session TX (un STX, FS_AUTOCAL calibre le PLL), puis `repeats` trames dos-a-dos
     * = une vraie rafale de telecommande. Evite un STX/calibration par trame et rend l'emission
     * plus fiable (le bit-bang reste sensible a la preemption, d'ou plusieurs trames). */
    if (repeats < 1) repeats = 1;
    /* CRITIQUE : couper la capture RMT pendant le bit-bang. Sinon la RMT ecoute GDO0
     * (l'ecoute permanente l'a armee), capte notre propre TX, deborde ("hw buffer too
     * small") et son ISR PREEMPTE le bit-bang -> timing 455/910 us deforme -> trame
     * invalide -> le moteur l'ignore. Critique en environnement bruite (RMT deborde en
     * continu -> TOUTES les repetitions corrompues). On re-arme apres le SIDLE. */
    if (s_cap) rmt_disable(s_cap);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
    strobe(CC_STX);
    esp_rom_delay_us(800);   /* laisse le PLL se caler + la PA monter avant de moduler */
    g_tx_marc = cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F;
    /* Preuve d'emission sur le serie : MARCSTATE 0x13 = la puce est bien en TX (elle module
     * l'antenne). Loggue avant le bit-bang, au point exact ou la trame part. */
    ESP_LOGW(TAG, "TX RAW: emission de %d trame(s) x%d bits, MARCSTATE=0x%02X (%s)",
             repeats, n, g_tx_marc, g_tx_marc == 0x13 ? "TX ACTIF" : "PAS EN TX !");
    /* Timing derive du TE reglable : bit '1'=TE haut/2TE bas, '0'=2TE haut/TE bas,
     * preambule=TE, entete = 10 TE comme la telecommande (l'ancien 4450 x TE / 455 = 9,78 TE
     * raccourcissait l'entete de ~100 us a TE 448). */
    const uint32_t te = s_tx_te[s_active], te2 = 2 * s_tx_te[s_active];
    const uint32_t hdr = PROFALUX_HEADER_TE * s_tx_te[s_active];
    const bool rpt = s_tx_rpt[s_active] && n >= 66;   /* bit 65 = RPT : 0 sur la 1re trame, 1 ensuite */
    if (s_tx_rmt[s_active]) {
        if (tx_rmt_burst(bits, n, repeats, rpt, te, te2, hdr, rpt ? TX_RPT_GAP_MS * 1000 : 2000) == 0) {
            strobe(CC_SIDLE);   /* reception deja recreee et active */
            return 0;
        }
        if (s_cap) rmt_disable(s_cap);   /* repli bit-bang : meme etat qu'avant */
    }
    for (int r = 0; r < repeats; r++) {
        for (int i = 0; i < PROFALUX_PREAMBLE_ELEMENTS; i++) {
            gpio_set_level(CC1101_PIN_GDO0, (i & 1) == 0);
            esp_rom_delay_us(te);
        }
        gpio_set_level(CC1101_PIN_GDO0, 0);
        esp_rom_delay_us(hdr);
        for (int i = 0; i < n; i++) {
            const char b = (rpt && i == 65) ? (r == 0 ? '0' : '1') : bits[i];
            if (b == '1') { gpio_set_level(CC1101_PIN_GDO0, 1); esp_rom_delay_us(te);
                                  gpio_set_level(CC1101_PIN_GDO0, 0); esp_rom_delay_us(te2); }
            else                { gpio_set_level(CC1101_PIN_GDO0, 1); esp_rom_delay_us(te2);
                                  gpio_set_level(CC1101_PIN_GDO0, 0); esp_rom_delay_us(te); }
        }
        gpio_set_level(CC1101_PIN_GDO0, 0);
        if (rpt) vTaskDelay(pdMS_TO_TICKS(TX_RPT_GAP_MS));   /* silence de la telecommande, porteuse coupee */
        else     esp_rom_delay_us(2000);   /* gap inter-trame */
    }
    strobe(CC_SIDLE);
    if (s_cap) rmt_enable(s_cap);   /* re-arme la capture RMT pour l'ecoute permanente suivante */
    return 0;
}

/* Train d'impulsions OOK brut (voir cc1101.h). Memes precautions que cc1101_tx_raw_bits :
 * capture RMT coupee pendant le bit-bang (sinon son ISR preempte le timing et le deforme),
 * GDO0 en sortie, un seul STX, capture re-armee au SIDLE. Le TX n'a pas besoin de la bande
 * RX : seule la frequence porteuse compte, et l'appelant l'a deja posee. */
int cc1101_tx_ook_pulses(const uint8_t *levels, const uint32_t *us, int n) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    if (!levels || !us || n <= 0) return -1;
    if (s_cap) rmt_disable(s_cap);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
    strobe(CC_STX);
    esp_rom_delay_us(800);   /* laisse le PLL se caler + la PA monter avant de moduler */
    for (int i = 0; i < n; i++) {
        gpio_set_level(CC1101_PIN_GDO0, levels[i] ? 1 : 0);
        esp_rom_delay_us(us[i]);
    }
    gpio_set_level(CC1101_PIN_GDO0, 0);
    strobe(CC_SIDLE);
    if (s_cap) rmt_enable(s_cap);
    return 0;
}

/* ── Auto-capture : le RMT lit GDO0 pendant qu'on bit-bang (verifie la trame). ── */
static bool IRAM_ATTR cc_cap_cb(rmt_channel_handle_t ch, const rmt_rx_done_event_data_t *e, void *ctx) {
    BaseType_t hp = pdFALSE;
    if (xQueueSendFromISR((QueueHandle_t)ctx, e, &hp) != pdTRUE) s_capq_drops++;   /* voir rx_stream_overrun */
#if SOC_RMT_SUPPORT_DMA
    if (s_rx_sig) xSemaphoreGiveFromISR(s_rx_sig, &hp);
#endif
    return hp == pdTRUE;
}

#if SOC_RMT_SUPPORT_DMA && RX_MULTI
/* Rappel du canal d'une radio secondaire : recopie ses symboles dans l'anneau de la radio (le pilote
 * reutilise son tampon des le retour), puis signale (radio, position, nombre, fin). */
static bool IRAM_ATTR sec_cap_cb(rmt_channel_handle_t ch, const rmt_rx_done_event_data_t *e, void *ctx) {
    (void)ch;
    const int r = (int)(intptr_t)ctx;
    BaseType_t hp = pdFALSE;
    uint16_t w = s_lw[r];
    const rx_sec_ev_t ev = { (uint8_t)r, (uint8_t)e->flags.is_last, w, (uint16_t)e->num_symbols };
    const uint32_t *src = (const uint32_t *)e->received_symbols;
    uint32_t *ring = (uint32_t *)s_lring[r];
    for (size_t i = 0; i < e->num_symbols; i++) { ring[w] = src[i]; w = (uint16_t)((w + 1) % RX_SEC_RING); }
    s_lw[r] = w;
    if (xQueueSendFromISR(s_lq, &ev, &hp) != pdTRUE) s_lq_drops++;
    if (s_rx_sig) xSemaphoreGiveFromISR(s_rx_sig, &hp);
    return hp == pdTRUE;
}
#endif


int cc1101_capture_init(void) {
    cc1101_rx_listen_stop();   /* un canal neuf : le flux d'avant n'existe plus (voir s_live) */
    if (s_cap) return 0;
    /* Une seule file (la reception est recreee apres chaque emission RMT). Sa profondeur borne
     * aussi l'avance du DMA sur l'ecoute continue : voir RX_EVENT_QUEUE_DEPTH (rx_stream.h). */
    if (!s_capq) s_capq = xQueueCreate(RX_EVENT_QUEUE_DEPTH, sizeof(rmt_rx_done_event_data_t));
    rmt_rx_channel_config_t c = {0};
    c.clk_src = RMT_CLK_SRC_DEFAULT; c.resolution_hz = 1000000;
    /* Une trame entiere (78 symboles, rx.frame_symbols de profiles.json) doit tenir dans UN buffer RX, sinon la
     * capture est hachee en pleine trame et le decode echoue (vu sur ISNO Super/S3).
     *
     * DEUX drapeaux decident, et ils ne vont pas ensemble (verifie dans l'ESP-IDF
     * v6.1). Le second a coute la regression v0.2.6, cf issue #12 : il manquait a
     * ce tableau.
     *
     *   cible    words/canal   SUPPORT_DMA   SUPPORT_RX_PINGPONG
     *   esp32         64        absent        absent
     *   esp32s3       48        1             1
     *   esp32c3       48        absent        1
     *   esp32c6       48        absent        1
     *
     * Donc le S3 est SEUL a avoir le DMA, mais le C3 et le C6 ont le ping-pong :
     * en_partial_rx leur convient, un grand buffer non.
     *
     * - ESP32 classic : pas de DMA, mais 512 symboles tiennent en multi-blocs.
     * - S3 : 48 words/canal seulement, donc 512 sans DMA echoue et 48 tronque la
     *   trame. with_dma=true donne un grand buffer -> trame complete.
     * - ⚠️ C3 et C6 : PAS de DMA RMT, donc ils tombent dans le #else a 48 words et
     *   RESTENT TRONQUES. Ce n'est pas corrige pour eux, et aucune de nos cartes
     *   n'est concernee (boards/ ne declare que esp32 et esp32s3). Les corriger
     *   demanderait un autre mecanisme, par exemple une capture par GPIO+timer. */
#if defined(CONFIG_IDF_TARGET_ESP32)
    c.mem_block_symbols = 512;    /* ESP32 : pas de DMA mais 512 en multi-blocs */
#elif SOC_RMT_SUPPORT_DMA
    c.flags.with_dma    = true;   /* S3 seul (le C3 n'a pas le DMA, il ne passe jamais
                                   * ici) : seulement 48 words/canal -> ping-pong bogue
                                   * (#13419) sur une trame >48 symb. Le DMA stream vers un
                                   * grand buffer et evite ce chemin. */
    /* Avec le DMA, mem_block_symbols ne fait que compter les descripteurs DMA, et le pilote ne
     * previent qu'a chaque descripteur plein : il doit donc etre deduit de la plus courte trame
     * declaree, sinon l'ecoute ne recoit rien (defaut de la 0.2.22 sur la Super). Voir rx_dma.h ;
     * le banc firmware/test/rx-dma verifie que cette ligne est bien celle-ci. */
    c.mem_block_symbols = RX_DMA_MEM_BLOCK_SYMBOLS;
#else
    /* C3, C6 : 48 words, la trame longue sera tronquee (voir ci-dessus). */
    c.mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL;
#endif
    c.gpio_num = CC1101_PIN_GDO0;
    if (rmt_new_rx_channel(&c, &s_cap) != ESP_OK) { ESP_LOGW(TAG, "RMT capture init KO"); s_cap = NULL; return -1; }
    /* Buffer RX aligne + DMA-capable (voir note sur s_capbuf). */
    if (!s_capbuf) {
        s_capbuf_sz = CAP_SYMBOLS * sizeof(rmt_symbol_word_t);
        s_capbuf = heap_caps_aligned_alloc(CAPBUF_ALIGN, s_capbuf_sz, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_capbuf) { ESP_LOGW(TAG, "RMT capture: alloc buffer DMA KO"); rmt_del_channel(s_cap); s_cap = NULL; return -1; }
    }
    rmt_rx_event_callbacks_t cb = { .on_recv_done = cc_cap_cb };
    rmt_rx_register_event_callbacks(s_cap, &cb, s_capq);
    rmt_enable(s_cap);
    /* RMT met GDO0 en input : on re-active la sortie pour pouvoir bit-banger */
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
    return 0;
}

/* Emet la trame ET capture GDO0, decode la forme d'onde en bits (ordre du fil).
 * Retourne le nombre de bits decodes (<0 = erreur). bit=1 si HAUT court (H<680us). */
/* decode_rmt : fin wrapper autour du decodeur PUR keeloq_decode() (unite keeloq_decode.c,
 * testee sur hote dans firmware/test/keeloq). On caste le buffer RMT en kq_sym_t (meme
 * disposition binaire, cf _Static_assert plus haut) et on met a jour le TE mesure
 * (diagnostic). Tout le decodage (de-glitch, scan entetes, vote) vit dans l'unite. */
static int decode_rmt(const rmt_symbol_word_t *raw, size_t n, char *out, int max_bits) {
    int te = 0;
    int r = keeloq_decode((const kq_sym_t *)raw, n, out, max_bits, &te);
    if (te) s_last_te = te;
    return r;
}

int cc1101_tx_and_capture_bits(const uint8_t *frame, size_t bits, char *out_bits, int max_bits) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    if (!s_cap && cc1101_capture_init() != 0) return -1;
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);   /* on pilote GDO0 (TX) */
    rmt_receive_config_t rc = { .signal_range_min_ns = 2000, .signal_range_max_ns = 6000000 };
    if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) return -2;
    cc1101_tx_ook_frame(frame, bits);         /* bit-bang GDO0, RMT capture en parallele */
    rmt_rx_done_event_data_t ev;
    if (xQueueReceive(s_capq, &ev, pdMS_TO_TICKS(500)) != pdTRUE) return -3;
    return decode_rmt(ev.received_symbols, ev.num_symbols, out_bits, max_bits);
}

/* Ecoute (RX) pendant timeout_ms : bascule la puce en RX, capture GDO0 (donnee
 * demodulee) et decode la 1re trame recue. Retourne nbits (<0 = rien / erreur). */
/* Sonde de bruit RX : arme la reception a vide ~800 ms, compte les evenements RMT
 * (= activite bruit OOK) et suit le RSSI. Sert a comparer objectivement un module/antenne :
 * MOINS d'evenements = moins de bruit qui inonde le buffer = meilleur pour l'ecoute continue. */
int cc1101_rx_probe(void) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    if (!s_cap && cc1101_capture_init() != 0) return -1;
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT);
    cc1101_write_reg(0x02, 0x0D); cc1101_write_reg(0x0B, 0x06); cc1101_write_reg(0x19, 0x14);
    cc1101_write_reg(0x1B, s_rx_gain[s_active]); cc1101_write_reg(0x1C, 0x00); cc1101_write_reg(0x1D, CC_AGCCTRL0_OOK_8DB);   /* AGC : meme reglage que l'ecoute (rx_listen_bits) */
    strobe(CC_SIDLE); esp_rom_delay_us(200);
    strobe(0x33); vTaskDelay(pdMS_TO_TICKS(3));
    strobe(0x3A); strobe(0x34);
    for (int i = 0; i < 50; i++) { if ((cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F) == 0x0D) break; vTaskDelay(pdMS_TO_TICKS(1)); }
    rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq);
    rmt_receive_config_t rc = { .signal_range_min_ns = 3000, .signal_range_max_ns = 8000000 };
    int64_t t_end = esp_timer_get_time() + 800 * 1000;
    int nev = 0; int8_t rssi_max = -128, rssi_min = 0;
    rmt_rx_done_event_data_t ev;
    if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) == ESP_OK) {
        while (esp_timer_get_time() < t_end) {
            int8_t r = cc1101_get_rssi(); if (r > rssi_max) rssi_max = r; if (r < rssi_min) rssi_min = r;
            if (xQueueReceive(s_capq, &ev, pdMS_TO_TICKS(40)) != pdTRUE) continue;
            nev++;
            if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) break;
        }
    }
    strobe(CC_SIDLE);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
    ESP_LOGI(TAG, "RX PROBE bruit: RSSI %d..%d dBm, %d evt RMT en 800ms (moins d'evt = moins de bruit/flood)",
             rssi_min, rssi_max, nev);
    return nev;
}

/* Log DIAG d'une capture (commun aux deux chemins S3/ESP32). sym/nsym = symboles bruts
 * a dumper, nbits/out = resultat du decode. Ne logge que si le switch DEBUG est ON et la
 * capture est "interessante" (entete trouvee ou grosse rafale). */
static void diag_log_capture(const rmt_symbol_word_t *sym, size_t nsym, int nbits, const char *out) {
    if (!(s_rx_debug && (nbits >= 1 || nsym >= 50))) return;
    int8_t drssi = cc1101_get_rssi();
    if (nbits >= 64)
        ESP_LOGW(TAG, "DIAG RX: %u symb, RSSI %d dBm, %d bits => TRAME PROFALUX/KEELOQ complete: %s",
                 (unsigned)nsym, drssi, nbits, out);
    else if (nbits >= 1)
        ESP_LOGW(TAG, "DIAG RX: %u symb, RSSI %d dBm, entete HCS OK mais %d bits (partiel): %s",
                 (unsigned)nsym, drssi, nbits, out);
    else
        ESP_LOGW(TAG, "DIAG RX: %u symb, RSSI %d dBm, PAS d'entete HCS (ou bruit)", (unsigned)nsym, drssi);
    if (drssi > -70) {   /* signal fort : dump des durees brutes des 1res impulsions (us) */
        int8_t fq = (int8_t)cc1101_read_reg(CC_FREQEST | 0x40);
        int fq_khz = (int)fq * 1587 / 1000;
        char dbuf[320]; int p = 0;
        int lim = nsym < 20 ? (int)nsym : 20;
        for (int k = 0; k < lim && p < 300; k++)
            p += snprintf(dbuf + p, sizeof(dbuf) - p, "%c%u %c%u ",
                          sym[k].level0 ? 'H' : 'L', (unsigned)sym[k].duration0,
                          sym[k].level1 ? 'H' : 'L', (unsigned)sym[k].duration1);
        ESP_LOGW(TAG, "DIAG RAW (RSSI %d, FREQEST %d ~%d kHz, %d/%u symb, us): %s",
                 drssi, fq, fq_khz, lim, (unsigned)nsym, dbuf);
    }
}

/* ── Niveau recu publie pour l'ecran du mikroBUS ──────────────────────────────
 * L'ecran montre une courbe de RSSI par radio. Il ne lit JAMAIS la puce lui-meme : le bus SPI des
 * radios est a la tache qui tient le mutex radio (radio.c), une lecture depuis la tache de l'ecran
 * pourrait tomber au milieu d'une emission bit-bang ou d'un changement de radio active, et
 * cc1101_select ne se fait que sous ce mutex. Le niveau est donc releve ICI, pendant l'ecoute
 * (cc1101_rx_listen_bits, cc1101_rx_listen_frame), par l'appelant qui a DEJA le bus et les puces en
 * RX : une lecture du registre d'etat RSSI, comme le fait deja cc1101_rx_probe. Elle ne touche ni
 * GDO0 ni le RMT, qui captent la trame en parallele, et aucune emission n'est decalee (il n'y en a
 * pas pendant une ecoute, le mutex l'interdit).
 *
 * Sa PLACE compte : jamais entre l'arrivee d'un evenement et son traitement, ni avant le rmt_receive
 * qui rearme la capture sur une fin de reception ; la lecture SPI retarderait le rearmement et le
 * debut de la rafale suivante pourrait se perdre (relecture de la PR #201). On lit donc quand aucun
 * evenement n'est arrive (attente ecoulee), a la fin d'un tour deja traite (ecoute multi-radio), et
 * une fois en fin de fenetre, juste avant de publier.
 *
 * Le maximum de la fenetre part dans un seul mot de 32 bits par radio, ecrit d'un coup (numero de
 * l'echantillon sur 24 bits, dBm sur 8) : l'ecran le lit sans verrou et ne voit jamais une moitie.
 * Sans ecran (option coupee, carte sans mikroBUS), rien n'est lu : s_level_on reste faux. */
static volatile bool s_level_on = false;
static uint32_t s_level[CC1101_COUNT];   /* (numero << 8) | dBm, 0 = jamais ; ecrit sous le mutex radio */
#define LEVEL_NONE INT16_MIN

void cc1101_rx_level_enable(bool on) { s_level_on = on; }

uint32_t cc1101_rx_level(int idx, int8_t *dbm) {
    if (idx < 0 || idx >= CC1101_COUNT) return 0;
    uint32_t w = __atomic_load_n(&s_level[idx], __ATOMIC_RELAXED);
    if (dbm) *dbm = (int8_t)(w & 0xFF);
    return w >> 8;
}

/* Pendant l'ecoute : garde le plus fort niveau vu dans la fenetre. */
static void level_track(int16_t *peak) {
    if (!s_level_on) return;
    int8_t r = cc1101_get_rssi();
    if (r > *peak) *peak = r;
}

/* Ecoute de toutes les radios : le niveau de chacune (lecture d'etat, sans changer la radio active). */
static void level_track_all(int16_t *peaks) {
    if (!s_level_on) return;
    for (int k = 0; k < CC1101_COUNT; k++) { int8_t v = cc1101_get_rssi_radio(k); if (v > peaks[k]) peaks[k] = v; }
}

/* Fin de fenetre, puces encore en RX : publie le maximum de la radio r. */
static void level_publish_radio(int r, int16_t peak) {
    if (peak == LEVEL_NONE || r < 0 || r >= CC1101_COUNT) return;
    uint32_t seq = (__atomic_load_n(&s_level[r], __ATOMIC_RELAXED) >> 8) + 1;
    if (seq > 0xFFFFFF) seq = 1;   /* 0 veut dire « jamais » */
    __atomic_store_n(&s_level[r], (seq << 8) | (uint8_t)(int8_t)peak, __ATOMIC_RELAXED);
}

/* Fin de fenetre de l'ecoute d'une radio : le maximum de la radio active. */
static void level_publish(int16_t peak) { level_publish_radio(s_active, peak); }

/* ── Bilan de l'ecoute, dans le journal WEB (switch DEBUG) ──────────────────────
 * Le journal serie de la Super n'est pas lisible de facon fiable (USB-Serial-JTAG) : ce bilan
 * passe par ESP_LOGW, donc par log_ring, donc par la page Journal. Toutes les
 * RX_DIAG_PERIOD_US, il dit ce qu'il faut pour trancher sur la carte, sans materiel de mesure :
 *  - la radio ecoutee, la broche GDO0 sur laquelle le RMT capture, et les registres relus
 *    (IOCFG0 = 0x0D attendu, MARCSTATE = 0x0D en RX, AGCCTRL2 = le gain, FREQ) ;
 *  - le nombre de fenetres, combien n'ont recu AUCUN evenement RMT, le total d'evenements et
 *    de symboles, et la plus grande partie (non finale) recue : elle vaut la taille d'un
 *    descripteur DMA, RX_DMA_NODE_SYMBOLS attendu sur le S3 (rx_dma.h). 512 voudrait dire que
 *    le decoupage n'a pas pris.
 *  - les decodages partiels (une entete trouvee, moins de 64 bits), les armements (S3 : un au
 *    depart de l'ecoute continue, puis un par fin de reception ; ailleurs, un par fenetre) et les
 *    debordements (evenements perdus, file pleine).
 * Lecture : evenements a 0 pendant les appuis = GDO0 muet (puce, broche, IOCFG0) ; evenements
 * presents mais 0 trame = demodulation ou decodage ; armements nombreux sur le S3 = l'ecoute est
 * souvent interrompue (emissions, changements de radio).
 * Hors DEBUG, le cout est celui de trois compteurs locaux et d'un test par fenetre de 250 ms : ni
 * lecture SPI, ni journal. */
#define RX_DIAG_PERIOD_US (5 * 1000 * 1000)
static struct { int64_t t0; uint32_t windows, empty, events, syms, frames, max_part, partials, arms, overruns; } s_rxd;

static void rx_diag_window(uint32_t nev, uint32_t nsym, uint32_t max_part, bool frame,
                           uint32_t partials, uint32_t arms, uint32_t overruns) {
    if (!s_rx_debug) { s_rxd.t0 = 0; return; }
    int64_t now = esp_timer_get_time();
    if (!s_rxd.t0) { memset(&s_rxd, 0, sizeof s_rxd); s_rxd.t0 = now; }
    s_rxd.windows++; s_rxd.events += nev; s_rxd.syms += nsym;
    if (!nev) s_rxd.empty++;
    if (frame) s_rxd.frames++;
    s_rxd.partials += partials; s_rxd.arms += arms; s_rxd.overruns += overruns;
    if (max_part > s_rxd.max_part) s_rxd.max_part = max_part;
    if (now - s_rxd.t0 < RX_DIAG_PERIOD_US) return;
    /* Puce encore en RX : les registres relus sont ceux de l'ecoute. */
    uint8_t iocfg0 = cc1101_read_reg(CC_IOCFG0), agc2 = cc1101_read_reg(0x1B);
    uint8_t marc = cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F;
    ESP_LOGW(TAG, "DIAG ECOUTE: radio %d (%s) GDO0=GPIO%d, IOCFG0=0x%02X MARCSTATE=0x%02X AGCCTRL2=0x%02X, "
             "%u kHz, RSSI %d dBm | %u fenetres dont %u sans evenement RMT, %u evenements, %u symboles, "
             "plus grande partie %u symb, %u trame(s) >= 64 bits, %u partielle(s), %u armement(s), "
             "%u debordement(s)",
             s_active, s_radios[s_active].band, s_radios[s_active].gdo0, iocfg0, marc, agc2,
             (unsigned)s_freq_khz, cc1101_get_rssi(), (unsigned)s_rxd.windows, (unsigned)s_rxd.empty,
             (unsigned)s_rxd.events, (unsigned)s_rxd.syms, (unsigned)s_rxd.max_part, (unsigned)s_rxd.frames,
             (unsigned)s_rxd.partials, (unsigned)s_rxd.arms, (unsigned)s_rxd.overruns);
    memset(&s_rxd, 0, sizeof s_rxd); s_rxd.t0 = now;
}

/* AGCCTRL0 que pose le prochain listen_arm_chip : 8 dB simple, sauf pour une radio dont la bande
 * demande l'hysteresis (listen_arm_all, d'apres rx_frames.h). */
static uint8_t s_arm_agc0 = CC_AGCCTRL0_OOK_8DB;

/* Regle la puce pour l'ecoute OOK et la passe en RX (commun a tous les chemins d'ecoute). */
static void listen_arm_chip(void) {
    /* D'abord l'arret : un re-armement pendant l'ecoute continue (gain change, s_live_stale) passe
     * ici, et l'arret rend GDO0 au GPIO en entree-sortie. Fait AVANT, il ne defait rien de ce qui suit
     * (revue Codex de la PR #197). */
    cc1101_rx_listen_stop();
    cc1101_write_reg(0x02, 0x0D);   /* IOCFG0 = donnee serie demodulee sur GDO0 */
    cc1101_write_reg(0x0B, 0x06);   /* FSCTRL1 */
    cc1101_write_reg(0x19, 0x14);   /* FOCCFG  */
    cc1101_write_reg(0x1B, s_rx_gain[s_active]);   /* AGCCTRL2 : plafond de gain RX REGLABLE via l'UI (defaut 0x27)
                                     * et resultat de la calibration. Le 0x04 fige "TI DN022" introduit en
                                     * v0.2.6 degradait la reception en terrain : l'ancienne valeur recoit
                                     * mieux (retours issues #1 eleroy et #59 joha38, rollback = RX revient).
                                     * On restaure donc le reglage. Voir cc1101_set_rx_gain(). */
    cc1101_write_reg(0x1C, 0x00);   /* AGCCTRL1 */
    cc1101_write_reg(0x1D, s_arm_agc0);   /* AGCCTRL0 : frontiere de decision ASK/OOK a 8 dB. Le passage a 12 dB
                                     * (0x92) en v0.2.6 ratait des trames faibles a l'enrolement, on revient a 8. */
    /* GDO0 en INPUT APRES la derniere ecriture de registre (chacune peut arreter l'ecoute, qui remet
     * GDO0 en sortie) : la CC1101 (RX, IOCFG0=0x0D) sort la donnee demodulee, l'ESP ne la pilote pas. */
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT);
    strobe(CC_SIDLE); esp_rom_delay_us(200);
    strobe(0x33);     /* SCAL */
    vTaskDelay(pdMS_TO_TICKS(3));
    strobe(0x3A);     /* SFRX */
    strobe(0x34);     /* SRX */
    for (int i = 0; i < 50; i++) {
        if ((cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F) == 0x0D) break;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    ESP_LOGI(TAG, "RX(GDO0): MARCSTATE=0x%02X (0x0D=RX attendu)", cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F);
}

#if SOC_RMT_SUPPORT_DMA
static void cc1101_ook_rx_regs(uint32_t drate_baud, uint32_t bw_khz, uint8_t *mdmcfg4, uint8_t *mdmcfg3);
static void cc1101_ook_rx_values(uint8_t mdmcfg4, uint8_t mdmcfg3, uint32_t *bw_khz, uint32_t *drate_baud);

/* Valeur d'origine d'un registre (s_regs, la configuration posee a l'init). */
static uint8_t reg_default(uint8_t reg) {
    for (size_t i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++) if (s_regs[i].reg == reg) return s_regs[i].val;
    return 0;
}

/* Decodeurs actifs par radio, tires du plan engendre (sans doublon). */
static void listen_decs_build(void) {
    for (int r = 0; r < CC1101_COUNT; r++) s_listen_decs[r].n = 0;
    for (int i = 0; i < RX_LISTEN_DECL_COUNT; i++) {
        const rx_listen_decl_t *d = &s_listen_decl[i];
        if (d->radio < 0 || d->radio >= CC1101_COUNT) continue;
        rx_stream_decoders_t *ds = &s_listen_decs[d->radio];
        const rx_decoder_desc_t *dec = rx_decoder(d->dec);
        bool dup = false;
        for (int k = 0; k < ds->n; k++) if (ds->dec[k] == dec) dup = true;
        if (dec && !dup && ds->n < RX_DEC_COUNT) ds->dec[ds->n++] = dec;
    }
}

#if RX_MULTI
/* Reglage d'ecoute de la radio r (active) : elle ecoute en BANDE ETROITE sur SA porteuse reglee
 * (s_chip_khz[r], comme la 868). La demodulation suit le profil du catalogue dont la porteuse tombe
 * dans sa bande passante (rx.bandwidth_khz, sinon celle d'origine de la puce) : debit, bande passante,
 * hysteresis AGC. Sans profil correspondant, le reglage d'origine reste. Mesure du 2026-12-21 : une
 * ecoute large couvrant Somfy et CAME a la fois (650 kHz) confirmait 2 ordres Somfy sur 10 ; en bande
 * etroite sur la porteuse Somfy, 9 sur 10. */
static void listen_tune_apply(int r) {
    s_listen_tuned[r] = false;
    uint32_t bw0 = 0, dr0 = 0;
    cc1101_ook_rx_values(reg_default(CC_MDMCFG4), reg_default(CC_MDMCFG3), &bw0, &dr0);
    const uint32_t f = s_chip_khz[r];
    const rx_listen_decl_t *best = NULL;
    uint32_t best_d = UINT32_MAX;
    for (int i = 0; i < RX_LISTEN_DECL_COUNT; i++) {
        const rx_listen_decl_t *d = &s_listen_decl[i];
        if (d->radio != r) continue;
        const uint32_t dist = d->khz > f ? d->khz - f : f - d->khz;
        const uint32_t half = (d->bw_khz ? d->bw_khz : bw0) / 2;
        if (dist <= half && dist < best_d) { best = d; best_d = dist; }
    }
    if (!best) return;
    if (best->bw_khz) {
        uint8_t m4 = 0, m3 = 0;
        cc1101_ook_rx_regs(best->drate_baud ? best->drate_baud : dr0, best->bw_khz, &m4, &m3);
        strobe(CC_SIDLE);
        cc1101_write_reg(CC_MDMCFG4, m4); cc1101_write_reg(CC_MDMCFG3, m3);
        s_listen_tuned[r] = true;
    }
    if (best->agc_hyst) { s_arm_agc0 = CC_AGCCTRL0_OOK_8DB_HYST; s_listen_tuned[r] = true; }
}

/* Rend a la radio r (active) sa demodulation d'origine (la porteuse, elle, n'a pas bouge). */
static void listen_tune_restore(int r) {
    if (!s_listen_tuned[r]) return;
    s_listen_tuned[r] = false;
    cc1101_write_reg(CC_MDMCFG4, reg_default(CC_MDMCFG4)); cc1101_write_reg(CC_MDMCFG3, reg_default(CC_MDMCFG3));
    cc1101_write_reg(0x1D, CC_AGCCTRL0_OOK_8DB);   /* AGCCTRL0 : celui des autres chemins de reception */
}

/* Canal sans DMA de la radio secondaire r, sur SA broche GDO0 (boards/<carte>.json). */
static int sec_capture_init(int r) {
    if (s_lcap[r]) return 0;
    if (s_lcap_failed[r]) return -1;
    rmt_rx_channel_config_t c = {0};
    c.clk_src = RMT_CLK_SRC_DEFAULT; c.resolution_hz = 1000000;
    c.mem_block_symbols = RX_SEC_MEM_BLOCKS * SOC_RMT_MEM_WORDS_PER_CHANNEL;
    c.gpio_num = s_radios[r].gdo0;
    if (rmt_new_rx_channel(&c, &s_lcap[r]) != ESP_OK) {
        s_lcap[r] = NULL; s_lcap_failed[r] = true;
        ESP_LOGE(TAG, "radio %d : canal RMT d'ecoute impossible, cette radio n'ecoutera pas", r);
        return -1;
    }
    rmt_rx_event_callbacks_t cb = { .on_recv_done = sec_cap_cb };
    rmt_rx_register_event_callbacks(s_lcap[r], &cb, (void *)(intptr_t)r);
    return 0;
}

/* Demarre (ou redemarre) la reception de la radio secondaire r : anneau vide. */
static esp_err_t sec_receive(int r) {
    const rmt_receive_config_t rc = { .signal_range_min_ns = 3000, .signal_range_max_ns = RX_IDLE_END_NS,
                                      .flags.en_partial_rx = true };
    s_lw[r] = 0; s_lpend[r] = 0;
    rx_stream_reset(&s_lrs[r], RX_SEC_RING, RX_SEC_CHUNK, RX_EVENT_QUEUE_DEPTH);
    rx_stream_set_continuous(&s_lrs[r], true);
    s_lrx_err[r] = rmt_receive(s_lcap[r], s_lbuf[r], sizeof s_lbuf[r], &rc);
    return s_lrx_err[r];
}

/* Re-arme la reception de la radio r apres une fin de reception, SANS vider son anneau : le rappel
 * continue d'ecrire a la suite. Appele des que la fin est vue, avant tout decodage ou journal : une
 * trame qui suit de pres (repetition Somfy, 27 ms) n'est pas perdue. */
static esp_err_t sec_rearm(int r) {
    const rmt_receive_config_t rc = { .signal_range_min_ns = 3000, .signal_range_max_ns = RX_IDLE_END_NS,
                                      .flags.en_partial_rx = true };
    s_lrx_err[r] = rmt_receive(s_lcap[r], s_lbuf[r], sizeof s_lbuf[r], &rc);
    return s_lrx_err[r];
}
#endif

/* Arme l'ecoute de TOUTES les radios : chaque puce reglee et en RX, chaque capture demarree. s_live
 * n'est pose qu'a la fin : pendant l'armement, les ecritures de registre (qui arretent l'ecoute) ne
 * defont rien. */
static int listen_arm_all(void) {
    cc1101_rx_listen_stop();
    if (s_active != 0) cc1101_select(0);   /* la capture DMA suit la radio active : celle de la radio 0 */
    if (!s_cap && cc1101_capture_init() != 0) return -1;
    if (!s_rx_sig) s_rx_sig = xSemaphoreCreateCounting(RX_SIG_MAX, 0);
    listen_decs_build();
    s_live_stale = false;
    listen_arm_chip();   /* radio 0 */
#if RX_MULTI
    if (!s_lq) s_lq = xQueueCreate(RX_EVENT_QUEUE_DEPTH, sizeof(rx_sec_ev_t));
    for (int r = 1; r < CC1101_COUNT; r++) {
        if (!s_listen_decs[r].n || sec_capture_init(r) != 0) continue;
        s_active = r;
        listen_tune_apply(r);   /* peut poser s_arm_agc0 (hysteresis du profil) */
        listen_arm_chip();
        s_arm_agc0 = CC_AGCCTRL0_OOK_8DB;
        s_active = 0;
    }
#endif
    const rmt_receive_config_t rc = { .signal_range_min_ns = 3000, .signal_range_max_ns = RX_IDLE_END_NS,
                                      .flags.en_partial_rx = true };
    rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq);
    s_drops_seen = s_capq_drops;
    rx_stream_reset(&s_rs, CAP_SYMBOLS, RX_DMA_NODE_SYMBOLS, RX_EVENT_QUEUE_DEPTH);
    if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) return -2;
#if RX_MULTI
    if (s_lq) xQueueReset(s_lq);
    s_lq_drops_seen = s_lq_drops;
    for (int r = 1; r < CC1101_COUNT; r++) {
        if (!s_lcap[r] || !s_listen_decs[r].n) continue;
        rmt_disable(s_lcap[r]); rmt_enable(s_lcap[r]);
        if (sec_receive(r) != ESP_OK) ESP_LOGE(TAG, "radio %d : reception d'ecoute non demarree", r);
    }
#endif
    s_live = true; s_live_all = true;
    return 0;
}
#endif


#if SOC_RMT_SUPPORT_DMA
static void cc1101_ook_rx_values(uint8_t mdmcfg4, uint8_t mdmcfg3, uint32_t *bw_khz, uint32_t *drate_baud);
/* DIAG ECOUTE par radio, toutes les RX_DIAG_PERIOD_US, sous DEBUG (journal web). Deux lignes par
 * radio, chacune sous la taille d'une ligne du journal (log_ring) :
 *  - « reglage » : registres RELUS sur cette puce (IOCFG0, MARCSTATE, porteuse, bande passante et
 *    debit de MDMCFG4/MDMCFG3, AGCCTRL2), RSSI, broche GDO0 et etat de son canal RMT ;
 *  - « capture » : evenements et symboles recus, plus grande partie (taille d'un evenement partiel :
 *    RX_DMA_NODE_SYMBOLS sur la radio 0, RX_SEC_CHUNK sur les suivantes), trames par protocole,
 *    partielles, debordements, armements.
 * Lecture : 0 evenement pendant une emission = capture RMT muette ; evenements mais 0 trame =
 * decodage (les lignes DIAG RX/RAW de la meme radio donnent alors les durees brutes). */
static void rx_diag_radios(void) {
    if (!s_rx_debug) { s_rxr_t0 = 0; return; }
    const int64_t now = esp_timer_get_time();
    if (!s_rxr_t0) { memset(s_rxr, 0, sizeof s_rxr); s_rxr_t0 = now; return; }
    if (now - s_rxr_t0 < RX_DIAG_PERIOD_US) return;
    const int keep = s_active;
    for (int r = 0; r < CC1101_COUNT; r++) {
        s_active = r;   /* lectures d'etat sur CETTE puce (permises pendant l'ecoute) */
        const uint8_t iocfg0 = cc1101_read_reg(CC_IOCFG0), marc = cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F;
        const uint32_t word = ((uint32_t)cc1101_read_reg(CC_FREQ2) << 16) | ((uint32_t)cc1101_read_reg(CC_FREQ1) << 8) | cc1101_read_reg(CC_FREQ0);
        const uint8_t m4 = cc1101_read_reg(CC_MDMCFG4), m3 = cc1101_read_reg(CC_MDMCFG3), agc2 = cc1101_read_reg(0x1B);
        uint32_t bw = 0, dr = 0;
        cc1101_ook_rx_values(m4, m3, &bw, &dr);
        const char *chan = r == 0 ? (s_cap ? "DMA" : "absent")
#if RX_MULTI
                         : s_lcap[r] ? (s_lrx_err[r] == ESP_OK ? "ok" : esp_err_to_name(s_lrx_err[r])) : (s_lcap_failed[r] ? "KO" : "absent");
#else
                         : "absent";
#endif
        ESP_LOGW(TAG, "DIAG ECOUTE radio %d (%s) reglage : GDO0=GPIO%d canal %s, IOCFG0=0x%02X MARCSTATE=0x%02X, "
                 "%u kHz, bande %u kHz, debit %u baud, AGCCTRL2=0x%02X, RSSI %d dBm",
                 r, s_radios[r].band, s_radios[r].gdo0, chan, iocfg0, marc,
                 (unsigned)radio_cc1101_word_khz(word), (unsigned)bw, (unsigned)dr, agc2, cc1101_get_rssi());
        const rx_diag_radio_t *g = &s_rxr[r];
        char fr[96]; int p = 0; fr[0] = 0;
        for (int d = 0; d < s_listen_decs[r].n && p < (int)sizeof fr - 24; d++)
            for (int k = 0; k < RX_DEC_COUNT; k++)
                if (rx_decoder(k) == s_listen_decs[r].dec[d])
                    p += snprintf(fr + p, sizeof fr - (size_t)p, "%s%s=%u", p ? " " : "", rx_decoder(k)->name, (unsigned)g->frames[k]);
        ESP_LOGW(TAG, "DIAG ECOUTE radio %d capture : %u evenements, %u symboles, plus grande partie %u symb, "
                 "trames %s, %u partielle(s), %u debordement(s), %u armement(s)",
                 r, (unsigned)g->events, (unsigned)g->syms, (unsigned)g->max_part, fr[0] ? fr : "(aucun decodeur)",
                 (unsigned)g->partials, (unsigned)g->overruns, (unsigned)g->arms);
    }
    s_active = keep;
#if RX_MULTI
    {   /* les dernieres receptions des radios secondaires : symboles@ms de fin */
        char b[200]; int p = 0;
        const uint32_t n0 = s_lrec_n > RX_LREC_N ? s_lrec_n - RX_LREC_N : 0;
        uint32_t small = 0;
        for (uint32_t q = n0; q < s_lrec_n && p < (int)sizeof b - 28; q++) {
            const uint32_t len = s_lrec_len[q % RX_LREC_N], ms = s_lrec_ms[q % RX_LREC_N];
            const uint32_t gap = q ? ms - s_lrec_ms[(q - 1) % RX_LREC_N] : 0;
            if (len < 20) { small++; continue; }
            p += snprintf(b + p, sizeof b - (size_t)p, "%u@%u(+%u) ", (unsigned)len, (unsigned)ms, (unsigned)gap);
        }
        ESP_LOGW(TAG, "DIAG ECOUTE receptions 433 >= 20 symboles (symboles@ms(+ecart)) : %s ; %u petites", p ? b : "(aucune)", (unsigned)small);
    }
#endif
    memset(s_rxr, 0, sizeof s_rxr); s_rxr_t0 = now;
}
#endif

int cc1101_rx_listen_frame(uint32_t timeout_ms, char *out_bits, int max_bits, int *radio, int *decoder) {
    *radio = s_active; *decoder = RX_DEC_KEELOQ;
#if SOC_RMT_SUPPORT_DMA
    if (!s_work) {
        s_work = heap_caps_malloc(CAP_SYMBOLS * sizeof(kq_sym_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_work) return -1;
    }
    if (!s_live || !s_live_all || s_live_stale) {
        if (listen_arm_all() != 0) { cc1101_rx_listen_stop(); return -2; }
        for (int k = 0; k < CC1101_COUNT; k++) s_rxr[k].arms++;
    }
    const rmt_receive_config_t rc = { .signal_range_min_ns = 3000, .signal_range_max_ns = RX_IDLE_END_NS,
                                      .flags.en_partial_rx = true };
    int r = -3;
    int16_t peaks[CC1101_COUNT];   /* niveau le plus fort de chaque radio dans la fenetre, pour l'ecran */
    for (int k = 0; k < CC1101_COUNT; k++) peaks[k] = LEVEL_NONE;
    const int64_t t_end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < t_end && r < 0) {
        /* Pertes : comme cc1101_rx_listen_bits, on re-arme, et pour chaque file (une fin de reception
         * perdue arreterait la capture). */
        if (s_capq_drops != s_drops_seen) {
            rx_stream_overrun(&s_rs); s_rxr[0].overruns++;
            rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq);
            s_drops_seen = s_capq_drops;
            rx_stream_reset(&s_rs, CAP_SYMBOLS, RX_DMA_NODE_SYMBOLS, RX_EVENT_QUEUE_DEPTH);
            if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) { cc1101_rx_listen_stop(); r = -2; break; }
            s_rxr[0].arms++;
        }
#if RX_MULTI
        if (s_lq && s_lq_drops != s_lq_drops_seen) {
            xQueueReset(s_lq);
            s_lq_drops_seen = s_lq_drops;
            for (int k = 1; k < CC1101_COUNT; k++) {
                if (!s_lcap[k] || !s_listen_decs[k].n) continue;
                rx_stream_overrun(&s_lrs[k]); s_rxr[k].overruns++;
                rmt_disable(s_lcap[k]); rmt_enable(s_lcap[k]);
                if (sec_receive(k) == ESP_OK) s_rxr[k].arms++;
            }
        }
#endif
        xSemaphoreTake(s_rx_sig, pdMS_TO_TICKS(100));
        /* Vidanges BORNEES a la profondeur de la file : la boucle repasse par le controle des pertes
         * et de la fin de fenetre, meme quand le bruit remplit la file sans arret. */
        rmt_rx_done_event_data_t ev;
        for (int budget = RX_EVENT_QUEUE_DEPTH; r < 0 && budget > 0 && xQueueReceive(s_capq, &ev, 0) == pdTRUE; budget--) {
            rx_diag_radio_t *g = &s_rxr[0];
            g->events++; g->syms += ev.num_symbols;
            if (!ev.flags.is_last && ev.num_symbols > g->max_part) g->max_part = ev.num_symbols;
            int te = 0, which = 0;
            uint32_t p0 = s_rs.partials;
            int n = rx_stream_event_decs(&s_rs, (const kq_sym_t *)s_capbuf, s_work,
                                         (size_t)(ev.received_symbols - s_capbuf), ev.num_symbols,
                                         ev.flags.is_last, &s_listen_decs[0], &which, out_bits, max_bits, &te);
            g->partials += s_rs.partials - p0;
            if (te) s_last_te = te;
            diag_log_capture((const rmt_symbol_word_t *)s_work, s_rs.last_len, n, out_bits);
            if (ev.flags.is_last) {
                if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) { cc1101_rx_listen_stop(); r = -2; }
                else g->arms++;
            }
            if (s_listen_decs[0].n && n >= s_listen_decs[0].dec[which]->cmp_bits) {
                r = n; *radio = 0;
                for (int k = 0; k < RX_DEC_COUNT; k++) if (rx_decoder(k) == s_listen_decs[0].dec[which]) *decoder = k;
                g->frames[*decoder]++;
            }
        }
#if RX_MULTI
        /* D'abord le reliquat deja recu apres une trame rendue (la repetition Somfy, juste derriere) :
         * il se decode sans attendre d'evenement ni le paquet suivant. */
        for (int k = 1; r < 0 && k < CC1101_COUNT; k++) {
            if (!s_lrs[k].final_pending || !s_listen_decs[k].n) continue;
            int which = -1;
            int n = rx_stream_decode_pending(&s_lrs[k], s_lring[k], s_work, &s_listen_decs[k], &which, out_bits, max_bits, NULL);
            if (which >= 0 && n >= s_listen_decs[k].dec[which]->cmp_bits) {
                r = n; *radio = k;
                for (int j = 0; j < RX_DEC_COUNT; j++) if (rx_decoder(j) == s_listen_decs[k].dec[which]) *decoder = j;
                s_rxr[k].frames[*decoder]++;
            }
        }
        rx_sec_ev_t sev;
        for (int budget = RX_EVENT_QUEUE_DEPTH; r < 0 && s_lq && budget > 0 && xQueueReceive(s_lq, &sev, 0) == pdTRUE; budget--) {
            const int k = sev.radio;
            if (k < 1 || k >= CC1101_COUNT || !s_listen_decs[k].n) continue;
            rx_diag_radio_t *g = &s_rxr[k];
            if (sev.is_last && sec_rearm(k) == ESP_OK) g->arms++;   /* d'abord : la trame suivante peut suivre de pres */
            g->events++; g->syms += sev.num;
            if (!sev.is_last && sev.num > g->max_part) g->max_part = sev.num;
            uint32_t o0 = s_lrs[k].overruns;
            rx_stream_note(&s_lrs[k], sev.off, sev.num);
            g->overruns += s_lrs[k].overruns - o0;
            s_lpend[k] += sev.num;
            s_lrecv[k] += sev.num;
            if (sev.is_last) {   /* relevé des receptions (diagnostic, sans journal : rien ne ralentit) */
                const int q = s_lrec_n % RX_LREC_N;
                s_lrec_len[q] = s_lrecv[k]; s_lrec_ms[q] = (uint32_t)(esp_timer_get_time() / 1000); s_lrec_n++;
            }
            if (s_rx_debug && sev.is_last && s_lrecv[k] >= 60) {   /* DEBUG : la reception entiere, en lignes de 14 */
                const uint32_t end = (uint32_t)sev.off + sev.num, len = s_lrecv[k] < 140 ? s_lrecv[k] : 140;
                for (uint32_t q0 = end - len; q0 < end; q0 += 14) {
                    char b[220]; int p = 0;
                    for (uint32_t q = q0; q < end && q < q0 + 14; q++) {
                        const kq_sym_t *y = &s_lring[k][q % RX_SEC_RING];
                        p += snprintf(b + p, sizeof b - (size_t)p, "%c%u %c%u ", y->level0 ? 'H' : 'L', (unsigned)y->duration0,
                                      y->level1 ? 'H' : 'L', (unsigned)y->duration1);
                    }
                    ESP_LOGW(TAG, "DIAG REC radio %d [%u] %s", k, (unsigned)(q0 - (end - len)), b);
                }
            }
            if (sev.is_last) s_lrecv[k] = 0;
            if (sev.is_last || s_lpend[k] >= RX_SEC_DECODE) {
                s_lpend[k] = 0;
                int which = 0;
                uint32_t p0 = s_lrs[k].partials;
                int n = rx_stream_decode(&s_lrs[k], s_lring[k], s_work, sev.is_last, &s_listen_decs[k], &which,
                                         out_bits, max_bits, NULL);
                g->partials += s_lrs[k].partials - p0;
                if (s_rx_debug && s_lrs[k].last_len && n >= 1) {   /* DIAG RX/RAW de CETTE radio, seulement si une trame se lit */
                    const int keep = s_active; s_active = k;
                    diag_log_capture((const rmt_symbol_word_t *)s_work, s_lrs[k].last_len, n, out_bits);
                    s_active = keep;
                }
                if (n >= s_listen_decs[k].dec[which]->cmp_bits) {
                    r = n; *radio = k;
                    for (int j = 0; j < RX_DEC_COUNT; j++) if (rx_decoder(j) == s_listen_decs[k].dec[which]) *decoder = j;
                    g->frames[*decoder]++;
                }
            }
        }
#endif
        level_track_all(peaks);   /* fin du tour : evenements traites, captures rearmees (s_level) */
    }
    if (s_live) for (int k = 0; k < CC1101_COUNT; k++) level_publish_radio(k, peaks[k]);
    rx_diag_radios();
    return r;
#else
    return cc1101_rx_listen_bits(timeout_ms, out_bits, max_bits);   /* une seule radio, KeeLoq */
#endif
}

uint32_t cc1101_listen_default_khz(int idx) {
#if SOC_RMT_SUPPORT_DMA
    return (idx >= 0 && idx < CC1101_COUNT) ? s_listen_default[idx] : 0;
#else
    (void)idx; return 0;
#endif
}

/* RSSI de la radio idx, sans la selectionner (lecture d'un registre d'etat, permise pendant l'ecoute). */
int8_t cc1101_get_rssi_radio(int idx) {
    if (idx < 0 || idx >= CC1101_COUNT) return 0;
    const int keep = s_active;
    s_active = idx;
    int8_t v = cc1101_get_rssi();
    s_active = keep;
    return v;
}

int cc1101_rx_listen_bits(uint32_t timeout_ms, char *out_bits, int max_bits) {
    /* RX sur GDO0 comme le sniffer. On REUTILISE l'unique canal RMT s_cap :
     * l'ESP32 n'a pas assez de memoire RMT pour un 2e canal de 512 symboles
     * ("no free rx channels"). GDO0 est prouve OK par le SELFVERIFY au boot. */
    if (!s_cap && cc1101_capture_init() != 0) return -1;
    /* OOK sans squelch => bruit continu sur GDO0. Une rafale Profalux (preambule + entete
     * + 66 bits) est repetee tant que le bouton est tenu. TROIS chemins selon la puce (cf #12) :
     *  - S3 (DMA) : ecoute CONTINUE sur l'anneau DMA (rx_stream.h). La puce reste en RX d'une
     *    fenetre a l'autre, rien n'est re-arme ni jete entre deux fenetres ; seule une fin de
     *    reception (32 ms de silence) re-arme le RMT.
     *  - C3/C6 (ping-pong sans DMA) : en_partial_rx sur un buffer contigu, re-arme a chaque fenetre.
     *  - ESP32 classique : PAS de ping-pong RX -> ESP-IDF v6.1 REFUSE en_partial_rx
     *    (rmt_rx.c: ESP_ERR_NOT_SUPPORTED). Une reception = un evenement delimite par l'idle,
     *    on decode l'evenement, on re-arme. */
    int64_t t_end;   /* pose APRES l'armement : la fenetre ecoute timeout_ms pleins */
    int r = -3;
    int16_t peak = LEVEL_NONE;   /* niveau le plus fort de la fenetre, pour l'ecran */
    rmt_rx_done_event_data_t ev;
    uint32_t d_nev = 0, d_nsym = 0, d_part = 0, d_arms = 0;   /* bilan de la fenetre (rx_diag_window) */
#if SOC_RMT_SUPPORT_DMA
    /* signal_range_max_ns plafonne a 32767000 ns (compteur 15 bits). 32 ms > la garde HCS
     * (~16-23 ms) : une rafale reste une seule reception. en_partial_rx : un evenement par
     * descripteur DMA plein (rx_dma.h). */
    rmt_receive_config_t rc = { .signal_range_min_ns = 3000, .signal_range_max_ns = RX_IDLE_END_NS,
                                .flags.en_partial_rx = true };
    if (!s_work) {
        s_work = heap_caps_malloc(CAP_SYMBOLS * sizeof(kq_sym_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s_work) return -1;
    }
    uint32_t partials0 = s_rs.partials, overruns0 = s_rs.overruns;
    if (!s_live || s_live_all || s_live_stale) {
        /* Armement : puce reglee et en RX, anneau vide. Ensuite, les fenetres CONTINUENT. L'ecoute de
         * toutes les radios (cc1101_rx_listen_frame) s'arrete d'abord : listen_arm_chip l'arrete. */
        s_live_stale = false;
        listen_arm_chip();
        rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq);
        s_drops_seen = s_capq_drops;
        rx_stream_reset(&s_rs, CAP_SYMBOLS, RX_DMA_NODE_SYMBOLS, RX_EVENT_QUEUE_DEPTH);
        partials0 = s_rs.partials; overruns0 = s_rs.overruns;
        if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) {
            strobe(CC_SIDLE);
            gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
            return -2;
        }
        s_live = true; d_arms++;
    }
    t_end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < t_end) {
        /* Evenements perdus (file pleine) : parmi eux, peut-etre la FIN de reception, apres laquelle
         * le RMT est arrete et ne produit plus rien. On ne peut pas le savoir : on re-arme donc le
         * RMT a chaque perte, et l'anneau repart de zero. Teste a chaque tour, evenement ou non, sans
         * quoi une fin perdue laisserait l'ecoute muette jusqu'a la prochaine operation radio. */
        if (s_capq_drops != s_drops_seen) {
            rx_stream_overrun(&s_rs);
            rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq);
            s_drops_seen = s_capq_drops;
            rx_stream_reset(&s_rs, CAP_SYMBOLS, RX_DMA_NODE_SYMBOLS, RX_EVENT_QUEUE_DEPTH);
            if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) { cc1101_rx_listen_stop(); r = -2; break; }
            d_arms++;
        }
        bool got = xQueueReceive(s_capq, &ev, pdMS_TO_TICKS(100)) == pdTRUE;
        if (!got) { level_track(&peak); continue; }   /* rien recu : le niveau, sans retarder un rearmement (s_level) */
        d_nev++; d_nsym += ev.num_symbols;
        if (!ev.flags.is_last && ev.num_symbols > d_part) d_part = ev.num_symbols;
        int te = 0;
        int n = rx_stream_event(&s_rs, (const kq_sym_t *)s_capbuf, s_work,
                                (size_t)(ev.received_symbols - s_capbuf), ev.num_symbols,
                                ev.flags.is_last, out_bits, max_bits, &te);
        if (te) s_last_te = te;
        diag_log_capture((const rmt_symbol_word_t *)s_work, s_rs.last_len, n, out_bits);
        if (ev.flags.is_last) {   /* fin de reception (silence) : le RMT s'est arrete, on re-arme */
            if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) {
                cc1101_rx_listen_stop();
                r = n >= 64 ? n : -2;
                break;
            }
            d_arms++;
        }
        if (n >= 64) { r = n; break; }   /* vraie trame ; la suite du flux reste dans l'anneau */
    }
    if (s_live) { level_track(&peak); level_publish(peak); }   /* fin de fenetre, puce encore en RX */
    rx_diag_window(d_nev, d_nsym, d_part, r >= 64, s_rs.partials - partials0, d_arms, s_rs.overruns - overruns0);
    /* Pas de SIDLE : la puce reste en RX, la fenetre suivante continue le meme flux. */
    return r;
#elif SOC_RMT_SUPPORT_RX_PINGPONG
    listen_arm_chip();
    rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq); d_arms++;
    uint32_t d_partials = 0;
    t_end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    /* signal_range_max_ns plafonne a 32767000 ns (compteur 15 bits). 32 ms > la garde HCS
     * (~16-23 ms) -> toute la rafale s'accumule dans UNE reception. en_partial_rx requis. */
    rmt_receive_config_t rc = { .signal_range_min_ns = 3000, .signal_range_max_ns = 32000000,
                                .flags.en_partial_rx = true };
    const size_t cap = CAP_SYMBOLS;   /* capacite du buffer, en symboles */
    size_t prev_end = 0;              /* fin (offset) du fragment precedent, pour detecter le wrap */
    if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) == ESP_OK) {
        while (esp_timer_get_time() < t_end) {
            bool got = xQueueReceive(s_capq, &ev, pdMS_TO_TICKS(100)) == pdTRUE;
            if (!got) { level_track(&peak); continue; }   /* rien recu : le niveau, sans retarder un rearmement (s_level) */
            d_nev++; d_nsym += ev.num_symbols;
            if (!ev.flags.is_last && ev.num_symbols > d_part) d_part = ev.num_symbols;
            /* en_partial_rx : fin reelle calculee a partir du POINTEUR (robuste a un
             * callback manque : les symboles intermediaires sont bien dans s_capbuf). */
            size_t off = (size_t)(ev.received_symbols - s_capbuf);
            if (off < prev_end) {   /* le buffer a reboucle : on repart sur une capture neuve */
                rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq); prev_end = 0;
                if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) break;
                continue;
            }
            size_t end = off + ev.num_symbols;
            if (end > cap) end = cap;
            prev_end = end;
            int n = decode_rmt(s_capbuf, end, out_bits, max_bits);
            diag_log_capture(s_capbuf, end, n, out_bits);
            if (n >= 1 && n < 64) d_partials++;
            if (n >= 64) { r = n; break; }                                  /* vraie trame */
            if (ev.flags.is_last || end >= cap - 160) {   /* fin de reception / wrap imminent */
                rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq); prev_end = 0;
                if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) break;
                d_arms++;
            }
        }
    } else r = -2;
#else
    listen_arm_chip();
    rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq); d_arms++;
    uint32_t d_partials = 0;
    t_end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    /* ESP32 classique (pas de ping-pong RX) : en_partial_rx INTERDIT. Une reception =
     * un evenement (idle a 8 ms), on decode, on re-arme. decode_rmt (de-glitch + vote)
     * reste commun et tolere le bruit meme sur un seul evenement. */
    rmt_receive_config_t rc = { .signal_range_min_ns = 3000, .signal_range_max_ns = 8000000 };
    if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) == ESP_OK) {
        while (esp_timer_get_time() < t_end) {
            bool got = xQueueReceive(s_capq, &ev, pdMS_TO_TICKS(100)) == pdTRUE;
            if (!got) { level_track(&peak); continue; }   /* rien recu : le niveau, sans retarder un rearmement (s_level) */
            d_nev++; d_nsym += ev.num_symbols;
            int n = decode_rmt(ev.received_symbols, ev.num_symbols, out_bits, max_bits);
            diag_log_capture(ev.received_symbols, ev.num_symbols, n, out_bits);
            if (n >= 1 && n < 64) d_partials++;
            if (n >= 64) { r = n; break; }                                  /* vraie trame */
            if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) break;  /* re-arme */
        }
    } else r = -2;
#endif
#if !SOC_RMT_SUPPORT_DMA
    level_track(&peak); level_publish(peak);   /* avant le SIDLE : la mesure est celle de la fenetre en RX */
    rx_diag_window(d_nev, d_nsym, d_part, r >= 64, d_partials, d_arms, 0);   /* avant le SIDLE : registres de l'ecoute */
    strobe(CC_SIDLE);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);   /* restaure pour le TX bit-bang */
    return r;
#endif
}

/* Profil RX de capture (one-shot) : le PROFIL (profiles.json) declare un debit et une bande
 * passante en unites humaines ; on les pose ici juste avant la prochaine capture, qui les
 * mappe en MDMCFG4/MDMCFG3 puis restaure. 0/0 = garder la config courante (cas agnostique).
 * Aucun octet de registre fige dans le code : la valeur vit dans le profil. */
static uint32_t s_cap_drate_baud = 0, s_cap_bw_khz = 0;
void cc1101_set_capture_rx(uint32_t drate_baud, uint32_t bw_khz) {
    s_cap_drate_baud = drate_baud; s_cap_bw_khz = bw_khz;
}
/* Mappe (debit baud, bande passante kHz) vers MDMCFG4/MDMCFG3, fosc 26 MHz (verifie : l'actuel
 * 0xC6 rend 101,6 kHz). MDMCFG4 = CHANBW_E<<6 | CHANBW_M<<4 | DRATE_E ; MDMCFG3 = DRATE_M.
 * BW = fosc/(8*(4+M)*2^E) ; DRATE = (256+M)*2^E/2^28*fosc. On cherche les (E,M) les plus proches. */
/* Quartz du CC1101 : la seule definition des calculs de demodulation (voir radio_profile.c pour FREQ). */
#define CC1101_FOSC_HZ 26000000.0
/* Bande passante (kHz) et debit (baud) que donnent MDMCFG4/MDMCFG3 : l'inverse de cc1101_ook_rx_regs,
 * pour le diagnostic. */
static void cc1101_ook_rx_values(uint8_t mdmcfg4, uint8_t mdmcfg3, uint32_t *bw_khz, uint32_t *drate_baud) {
    const int bw_e = (mdmcfg4 >> 6) & 3, bw_m = (mdmcfg4 >> 4) & 3, dr_e = mdmcfg4 & 0x0F;
    *bw_khz = (uint32_t)lround(CC1101_FOSC_HZ / (8.0 * (4 + bw_m) * (double)(1u << bw_e)) / 1000.0);
    *drate_baud = (uint32_t)lround((256.0 + mdmcfg3) * (double)(1u << dr_e) / 268435456.0 * CC1101_FOSC_HZ);
}
static void cc1101_ook_rx_regs(uint32_t drate_baud, uint32_t bw_khz, uint8_t *mdmcfg4, uint8_t *mdmcfg3) {
    const double fosc = CC1101_FOSC_HZ;
    int bw_e = 0, bw_m = 0; double bw_best = 1e18, bw_tgt = (double)bw_khz * 1000.0;
    for (int e = 0; e < 4; e++) for (int m = 0; m < 4; m++) {
        double bw = fosc / (8.0 * (4 + m) * (double)(1u << e));
        if (fabs(bw - bw_tgt) < bw_best) { bw_best = fabs(bw - bw_tgt); bw_e = e; bw_m = m; }
    }
    int dr_e = 0, dr_m = 0; double dr_best = 1e18, dr_tgt = (double)drate_baud;
    for (int e = 0; e < 16; e++) {
        long mm = lround(dr_tgt * 268435456.0 / ((double)(1u << e) * fosc)) - 256;
        if (mm < 0 || mm > 255) continue;
        double rr = (256.0 + (double)mm) * (double)(1u << e) / 268435456.0 * fosc;
        if (fabs(rr - dr_tgt) < dr_best) { dr_best = fabs(rr - dr_tgt); dr_e = e; dr_m = (int)mm; }
    }
    *mdmcfg4 = (uint8_t)(((bw_e & 3) << 6) | ((bw_m & 3) << 4) | (dr_e & 0x0F));
    *mdmcfg3 = (uint8_t)dr_m;
}

/* Capture BRUTE OOK (issue #95) : ecoute idle-delimitee et rend les impulsions brutes
 * (niveau + duree us) SANS decoder - pour rejouer n'importe quelle telecommande OOK a CODE FIXE
 * (portail CAME, capteurs...) que le decodeur Profalux ne connait pas. L'appelant tient le radio
 * (ecoute permanente en pause) et a selectionne la bonne puce (voir radio_capture_raw_on).
 * levels[i]=0|1, us[i]=duree us (resolution RMT = 1 MHz). Rend le nb d'impulsions (>0), <0 si
 * rien/erreur. Code FIXE uniquement : rejouer une trame a code tournant est rejete (il change a
 * chaque appui), ca reste l'affaire des decodeurs dedies (Profalux, io). */
int cc1101_rx_capture_pulses(uint32_t timeout_ms, uint8_t *levels, uint16_t *us, int max, int8_t *rssi_out) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    if (!levels || !us || max < 2) return -1;
    if (!s_cap && cc1101_capture_init() != 0) return -1;
    /* Profil RX du protocole (depuis profiles.json, via cc1101_set_capture_rx) : regle le debit
     * et la bande passante de demodulation pour CE protocole (CAME : 3800 baud / 135 kHz, contre
     * ~2400 / 102 kHz herites du 868 qui lisaient une sequence fausse). 0/0 = garder la config
     * courante (agnostique). PERSISTANT jusqu'au prochain cc1101_set_capture_rx (pose une fois
     * par l'API, re-utilise a chaque capture suivante) ; restaure les registres a la sortie pour
     * ne pas fuir sur le chemin Profalux. Commodite de TEST : le vrai chemin production passe le
     * profil par capture (UI pyramide -> /api/rejeu/capture), pas par un reglage global. */
    uint8_t mdm4_save = 0, mdm3_save = 0;
    bool mdm_over = (s_cap_drate_baud != 0 && s_cap_bw_khz != 0);
    if (mdm_over) {
        mdm4_save = cc1101_read_reg(CC_MDMCFG4); mdm3_save = cc1101_read_reg(CC_MDMCFG3);
        uint8_t m4 = 0, m3 = 0; cc1101_ook_rx_regs(s_cap_drate_baud, s_cap_bw_khz, &m4, &m3);
        cc1101_write_reg(CC_MDMCFG4, m4); cc1101_write_reg(CC_MDMCFG3, m3);
        ESP_LOGW(TAG, "capture : profil RX %u baud / %u kHz -> MDMCFG4=0x%02X MDMCFG3=0x%02X",
                 (unsigned)s_cap_drate_baud, (unsigned)s_cap_bw_khz, m4, m3);
    }
    /* ⚠️ Armement RX OOK async, calque sur cc1101_rx_listen_bits (meme mode, meme gain
     * s_rx_gain) SAUF AGCCTRL0 : la capture brute se rejoue A L'IDENTIQUE, son enveloppe doit
     * donc etre PROPRE, la ou l'ecoute Profalux passe par un decodeur KeeLoq qui tolere le bave.
     * A factoriser (arm_ook_rx) une fois valide sur une vraie Super. */
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT);
    cc1101_write_reg(0x02, 0x0D); cc1101_write_reg(0x0B, 0x06); cc1101_write_reg(0x19, 0x14);
    cc1101_write_reg(0x1B, s_rx_gain[s_active]); cc1101_write_reg(0x1C, 0x00);
    /* AGCCTRL0 : decision ASK/OOK a 8 dB + hysteresis LARGE (0xD1), pas 8 dB simple (0x91)
     * du chemin Profalux. Mesures Pascal 2026-10-31 (portail CAME 433, rfdecode) :
     *  - 8 dB simple (0x91) : l'AGC remonte le gain dans les creux, le slicer bascule sur le
     *    bruit -> parasites 52/55 us, trame illisible (0xc) ;
     *  - 12 dB (0x92) : bruit tue (plus rien <120 us) MAIS le seuil haut RONGE les fronts
     *    (640->555, 320->230, creux gonfles), la separation court/long s'ecrase -> 0xc930 ;
     *  - 8 dB + grande hysteresis (0xD1) : garde les fronts du 8 dB, et la bande morte autour
     *    du seuil tue les re-bascules de bruit dans les creux SANS deplacer le point de decision.
     * But : restaurer le 320/640 propre (le registre n'offre que 8/12/16 dB, pas de 10). #102. */
    cc1101_write_reg(0x1D, CC_AGCCTRL0_OOK_8DB_HYST);
    strobe(CC_SIDLE); esp_rom_delay_us(200);
    strobe(0x33); vTaskDelay(pdMS_TO_TICKS(3));
    strobe(0x3A); strobe(0x34);
    for (int i = 0; i < 50; i++) { if ((cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F) == 0x0D) break; vTaskDelay(pdMS_TO_TICKS(1)); }
    rmt_disable(s_cap); rmt_enable(s_cap); xQueueReset(s_capq);
    /* Idle a 8 ms = fin de rafale (une trame, repetitions comprises si le gap inter-trame < 8 ms).
     * min 3 us de-glitche le bruit. Un seul evenement a la fois (pas de partial_rx) : prouve OK
     * sur le S3 par cc1101_rx_probe. */
    rmt_receive_config_t rc = { .signal_range_min_ns = 3000, .signal_range_max_ns = 8000000 };
    int64_t t_end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    int n = -3;
    rmt_rx_done_event_data_t ev;
    if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) == ESP_OK) {
        while (esp_timer_get_time() < t_end) {
            if (xQueueReceive(s_capq, &ev, pdMS_TO_TICKS(100)) != pdTRUE) continue;   /* tjrs en RX */
            if (ev.num_symbols >= 8) {   /* rafale substantielle : filtre les blips de bruit */
                int k = 0;
                for (size_t i = 0; i < ev.num_symbols && k < max - 1; i++) {
                    const rmt_symbol_word_t *s = &ev.received_symbols[i];
                    if (s->duration0) { levels[k] = (uint8_t)s->level0; us[k] = (uint16_t)s->duration0; k++; }
                    if (k >= max - 1) break;
                    if (s->duration1) { levels[k] = (uint8_t)s->level1; us[k] = (uint16_t)s->duration1; k++; }
                }
                n = k;
                { int8_t rssi = cc1101_get_rssi(); if (rssi_out) *rssi_out = rssi;
                  ESP_LOGW(TAG, "CAPTURE brute : %u symboles -> %d impulsions, RSSI %d dBm",
                           (unsigned)ev.num_symbols, n, rssi); }
                break;
            }
            if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) break;   /* re-arme */
        }
    } else n = -2;
    if (mdm_over) { cc1101_write_reg(CC_MDMCFG4, mdm4_save); cc1101_write_reg(CC_MDMCFG3, mdm3_save); }
    strobe(CC_SIDLE);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);   /* restaure pour le TX bit-bang */
    return n;
}

/* --- RX --- */
static void rx_task(void *pv) {
    ESP_LOGI(TAG, "RX task started");
    strobe(CC_SRX);
    while (s_rx_running) {
        /* TODO: Sample GDO0 with hardware timer + detect preamble + decode bits.
         * This skeleton just polls RSSI and provides infrastructure.
         * Full implementation: use RMT peripheral or GPIO ISR + circular buffer.
         */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    strobe(CC_SIDLE);
    ESP_LOGI(TAG, "RX task stopped");
    s_rx_task = NULL;
    vTaskDelete(NULL);
}

int cc1101_rx_start(cc1101_rx_cb_t cb) {
    cc1101_rx_listen_stop();   /* sa tache passe la puce en RX */
    if (s_rx_running) return -1;
    s_rx_cb = cb;
    s_rx_running = true;
    xTaskCreate(rx_task, "cc1101_rx", 4096, NULL, 5, &s_rx_task);
    return 0;
}

int cc1101_rx_stop(void) {
    s_rx_running = false;
    return 0;
}

/* Balayage RSSI (issue #51) : pour chaque frequence, IDLE -> FREQ -> RX (calibration auto du PLL,
 * MCSM0 FS_AUTOCAL) puis RSSI max sur dwell_ms, soit au moins une trame entiere de la
 * telecommande. Filtre RX resserre a 58 kHz pendant le balayage (sommet plus net), frequence et
 * filtre restaures a la fin. RSSI en demi-dB (dBm = valeur / 2). L'appelant tient le radio
 * (ecoute permanente en pause). Rend 0, ou -1 si la puce ne passe pas en RX. */
int cc1101_rssi_scan(const uint32_t *khz, int n, int dwell_ms, int16_t *peak_hdb) {
    cc1101_rx_listen_stop();   /* la puce n'ecoute plus : voir s_live */
    const uint32_t f0 = s_freq_khz;
    const uint8_t mdm4 = cc1101_read_reg(CC_MDMCFG4);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT);
    cc1101_write_reg(CC_IOCFG0, 0x0D);
    cc1101_write_reg(0x1B, s_rx_gain[s_active]);   /* AGCCTRL2, AGCCTRL1, AGCCTRL0 : comme l'ecoute (rx_listen_bits) */
    cc1101_write_reg(0x1C, 0x00);
    cc1101_write_reg(0x1D, CC_AGCCTRL0_OOK_8DB);
    cc1101_write_reg(CC_MDMCFG4, (uint8_t)(0xF0 | (mdm4 & 0x0F)));   /* CHANBW 58 kHz, debit inchange */
    int rc = 0;
    for (int i = 0; i < n; i++) {
        uint32_t w = radio_cc1101_freq_word(khz[i]);
        strobe(CC_SIDLE);
        cc1101_write_reg(CC_FREQ2, (w >> 16) & 0xFF);
        cc1101_write_reg(CC_FREQ1, (w >> 8) & 0xFF);
        cc1101_write_reg(CC_FREQ0, w & 0xFF);
        strobe(0x34);   /* SRX (calibre le PLL au passage IDLE -> RX) */
        int k = 0;
        while ((cc1101_read_reg(CC_MARCSTATE | 0x40) & 0x1F) != 0x0D && k++ < 20) esp_rom_delay_us(100);
        if (k >= 20) { rc = -1; peak_hdb[i] = -256; continue; }
        esp_rom_delay_us(500);   /* RSSI valide apres quelques echantillons */
        int16_t best = -256;
        int64_t t_end = esp_timer_get_time() + (int64_t)dwell_ms * 1000;
        while (esp_timer_get_time() < t_end) {
            int8_t raw = (int8_t)cc1101_read_reg(CC_RSSI | 0x40);
            int16_t hdb = (int16_t)(raw - 148);   /* (raw/2 - 74) dBm, en demi-dB */
            if (hdb > best) best = hdb;
            esp_rom_delay_us(300);
        }
        peak_hdb[i] = best;
        if ((i & 3) == 3) vTaskDelay(1);   /* nourrit le watchdog sur un long balayage */
    }
    strobe(CC_SIDLE);
    cc1101_write_reg(CC_MDMCFG4, mdm4);
    cc1101_set_freq_khz(f0);
    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);
    return rc;
}

int8_t cc1101_get_rssi(void) {
    uint8_t r = cc1101_read_reg(CC_RSSI | 0x40);
    return (r >= 128) ? (int8_t)((r - 256) / 2 - 74) : (int8_t)(r / 2 - 74);
}
