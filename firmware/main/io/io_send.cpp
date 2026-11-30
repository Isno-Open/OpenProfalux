/* io_send : voir io_send.h. Emission 1W = protocole iown-home -> framer UART -> io_radio. */
#include "io_send.h"
#include "io_radio.h"
#include "io_framer.h"
#include "io_store.h"
#include "iohome_frame.h"
#include "iohome_crypto.h"
#include "iohome_constants.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstring>

using namespace iohome;
using namespace iohome::frame;

/* Construit une trame 1W signee (cmd + charge utile + code roulant + HMAC) depuis la source src,
 * vers la destination dst, et l'emet. Le code roulant vient du compteur par-source de io_store
 * (croissant, anti-rejeu). Rend true si emise. */
/* Pose (ou retire) le bit basse conso de ctrl1 et recalcule le CRC qui le couvre. */
static void set_lpm(uint8_t *io_bytes, size_t nb, bool on) {
    if (on) io_bytes[1] |= CTRL1_LOW_POWER;
    else    io_bytes[1] &= (uint8_t)~CTRL1_LOW_POWER;
    const uint16_t crc = crypto::compute_crc16(io_bytes, nb - CRC_SIZE);
    io_bytes[nb - 2] = (uint8_t)crc;
    io_bytes[nb - 1] = (uint8_t)(crc >> 8);
}

/* Emet io_bytes (trame io complete) en `copies` copies, gap_ms d'ecart : la 1re avec le bit basse
 * conso, les suivantes sans, meme code roulant (motif d'une vraie telecommande, iohc-flipper).
 * io_bytes est modifie (ctrl1 et CRC). Rend 0 si au moins une copie est partie. */
extern "C" int io_hc_send_frame_lpm_burst(uint8_t *io_bytes, size_t nb, uint8_t copies, uint16_t gap_ms) {
    if (!io_bytes || nb < 2 + CRC_SIZE || nb > FRAME_MAX_SIZE || copies == 0) return -1;
    bool ok = false;
    for (uint8_t i = 0; i < copies; i++) {
        set_lpm(io_bytes, nb, i == 0);
        if (io_radio_tx_frame(io_bytes, (uint8_t)nb) == 0) ok = true;
        if (i + 1 < copies) vTaskDelay(pdMS_TO_TICKS(gap_ms));
    }
    return ok ? 0 : -1;
}

/* Construit une trame 1W signee (un code roulant pour toute la rafale) et l'emet en rafale
 * basse conso puis normale. Sert a la ceremonie d'ajout (0x39 signe). */
extern "C" int io_hc_send_signed_1w(const uint8_t src[3], const uint8_t key[16], const uint8_t dst[3],
                                    uint8_t cmd, const uint8_t *payload, size_t n,
                                    uint8_t copies, uint16_t gap_ms) {
    if (!src || !key || !dst) return -1;
    IoFrame f;
    init_frame(&f);
    f.ctrl_byte_1 = 0x00;
    set_source(&f, src);
    set_destination(&f, dst);
    if (!set_command(&f, cmd, payload, n)) return -1;
    uint16_t seq;
    if (!io_store_next_rolling(src, &seq)) return -1;
    set_rolling_code(&f, seq);
    if (!finalize_frame(&f, key)) return -1;
    uint8_t io_bytes[32];
    size_t nb = serialize_frame(&f, io_bytes, sizeof io_bytes);
    if (nb == 0 || nb > sizeof io_bytes) return -1;
    return io_hc_send_frame_lpm_burst(io_bytes, nb, copies, gap_ms);
}

static bool send_signed_1w(const uint8_t src[3], const uint8_t key[16], const uint8_t dst[3],
                           uint8_t cmd, const uint8_t *payload, size_t n, uint8_t low_power) {
    IoFrame f;
    init_frame(&f);
    f.ctrl_byte_1 = low_power;   /* CAPTE : la vraie telecommande met (ou non) le bit basse conso selon la destination */
    set_source(&f, src);
    set_destination(&f, dst);
    if (!set_command(&f, cmd, payload, n)) return false;
    uint16_t seq;
    if (!io_store_next_rolling(src, &seq)) return false;
    set_rolling_code(&f, seq);
    if (!finalize_frame(&f, key)) return false;   /* ajoute HMAC + CRC */

    uint8_t io_bytes[32];
    size_t nb = serialize_frame(&f, io_bytes, sizeof io_bytes);
    if (nb == 0 || nb > sizeof io_bytes) return false;

    /* Un appui = meme compteur sur toutes les copies. Rythme de la passerelle de reference (voir
     * IO_CMD_* dans iohome_constants.h) : une copie avec le bit basse conso, la meme sans le bit
     * IO_CMD_CTRL1_GAP_MS plus tard, et la paire reprise IO_CMD_BURST_PERIOD_MS apres. Le CRC couvre
     * ctrl1, il est recalcule pour chaque variante ; la signature ne le couvre pas. */
    uint8_t with_lpm[32], without_lpm[32];
    memcpy(with_lpm, io_bytes, nb);
    memcpy(without_lpm, io_bytes, nb);
    with_lpm[1]    |= CTRL1_LOW_POWER;
    without_lpm[1] &= (uint8_t)~CTRL1_LOW_POWER;
    uint8_t *variants[2] = { with_lpm, without_lpm };
    for (uint8_t *v : variants) {
        const uint16_t crc = crypto::compute_crc16(v, nb - CRC_SIZE);
        v[nb - 2] = (uint8_t)crc;
        v[nb - 1] = (uint8_t)(crc >> 8);
    }
    bool ok = true;
    int64_t first_start = 0;
    for (uint8_t b = 0; b < IO_CMD_BURSTS; b++) {
        const int64_t burst_at = b == 0 ? 0 : first_start + (int64_t)b * IO_CMD_BURST_PERIOD_MS * 1000;
        int64_t start = 0;
        if (io_radio_tx_frame_at(with_lpm, (uint8_t)nb, burst_at, &start) != 0) ok = false;
        if (b == 0) first_start = start;
        if (io_radio_tx_frame_at(without_lpm, (uint8_t)nb, start + (int64_t)IO_CMD_CTRL1_GAP_MS * 1000, NULL) != 0) ok = false;
    }
    return ok;
}

/* Emet UNE action de volet io en 1W (monter/stop/descendre), rejouee VERBATIM depuis la trame 0x00
 * REELLE de cette action, captee de la vraie telecommande (profil appris a l'appairage). On ne reecrit
 * RIEN : ni le bouton, ni le reste. La destination (cmd_target), la charge utile (payload[action]) et
 * la basse conso (low_power) viennent toutes du profil capte ; source, code roulant et HMAC sont les
 * notres. Repete comme une vraie telecommande (repeat = 4). Rend 0 si au moins une trame est emise,
 * -1 si l'action n'est pas captee ou en cas d'echec radio. */
extern "C" int io_hc_send_shutter_1w(const uint8_t src[3], const uint8_t key[16], io_action_t action) {
    if (!src || !key || action < 0 || action >= IO_ACTION_COUNT) return -1;

    io_profile_t p;
    if (!io_store_get_profile(src, &p)) return -1;   /* ce volet n'a pas de profil appris */
    uint8_t n = p.payload_len[action];
    if (n < 3 || n > FRAME_MAX_DATA_SIZE) return -1;  /* action non captee ou profil invalide */

    return send_signed_1w(src, key, p.cmd_target, CMD_EXECUTE, p.payload[action], n, p.low_power) ? 0 : -1;
}
