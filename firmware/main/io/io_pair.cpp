/* io_pair : voir io_pair.h. Orchestration de l'appairage io, d'apres iown-home (classes
 * mode2w) et la capture 1W de samr037/iohc-flipper. UN SEUL mode : 1W.
 * La carte POUSSE sa cle vers un moteur mis en appairage par parrainage. CC1101 seul, ni
 * reception ni saut de frequence. Le 2W (decouverte + defi-reponse) a ete RETIRE le 2026-10-28 :
 * il n'a jamais ete valide sur du materiel, et le porter en parallele du 1W brouillait le
 * diagnostic (#87). */
#include "io_pair.h"
#include <cstdio>
#include <cstring>
#include "iohome_crypto.h"
#include "iohome_frame.h"
#include "iohome_constants.h"
#include "io_radio.h"
#include "io_send.h"
extern "C" {
}
#include "esp_mac.h"
#include "esp_timer.h"
#include "io_trace.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <sys/time.h>

using namespace iohome;
using namespace iohome::frame;

static uint32_t pool_lcg(uint32_t x) { return 0x41C64E6Du * x + 0x3039u; }

static bool io_make_x4(uint8_t idx, uint64_t seed_us, uint8_t x4[4]) {
    if (!seed_us) {
        struct timeval tv;
        if (gettimeofday(&tv, NULL) != 0) return false;
        seed_us = (uint64_t)tv.tv_sec * 1000000ULL + (uint32_t)tv.tv_usec;
    }
    uint32_t r1 = pool_lcg((uint32_t)seed_us), r2 = pool_lcg(r1), r3 = pool_lcg(r2);
    uint32_t upper = ((r1 >> 6) & 0x1FFC00u) | ((r2 >> 16) & 0x3FFu);
    uint32_t random30 = (upper << 10) | ((r3 >> 16) & 0x3FFu);
    uint64_t quotient = (((uint64_t)(random30 >> 1) * 0x80000101ULL) >> 54);
    uint32_t mixed = random30 + 2u * (uint32_t)quotient;
    uint32_t source = (mixed << 8) + idx + 0x100u;
    x4[0] = (uint8_t)(source >> 24); x4[1] = (uint8_t)(source >> 16);
    x4[2] = (uint8_t)(source >> 8);  x4[3] = (uint8_t)source;
    return true;
}

/* Identite tiree au hasard a chaque appairage. rnd vient de l'alea materiel
 * (esp_fill_random) ; le passer en argument rend le calcul testable.
 * - adresse : 1er octet dans la plage controleur (jamais 00 ni FF, donc jamais une diffusion
 *   00003F/0000BF/... ni FFFFFE/FFFFFF), 2 octets suivants tires ;
 * - cle = R ^ AES(TRANSFER_KEY, IV de l'adresse) ^ X4, notre recette sans table T : R (16 octets tires)
 *   porte les 128 bits d'alea. Sans R, le 0x30 porterait X4 seul et la cle se retrouverait en ~2^30 essais.
 * X4 garde son format (index 0). Le controle d'adresse deja enrolee reste chez l'appelant (io_store). */
extern "C" bool io_make_random_identity(const uint8_t rnd[IO_RANDOM_IDENTITY_BYTES], uint64_t seed_us,
                                        uint8_t src[3], uint8_t key[16], uint8_t out_x4[4]) {
    if (!rnd || !src || !key) return false;
    uint8_t x4[4];
    if (!io_make_x4(0, seed_us, x4)) return false;
    src[0] = (uint8_t)(IO_CONTROLLER_TYPE_MIN + rnd[0] % IO_CONTROLLER_TYPE_COUNT);
    src[1] = rnd[1];
    src[2] = rnd[2];
    uint8_t iv[16], aes[16];
    for (int i = 0; i < 16; i++) iv[i] = src[i % 3];
    if (!crypto::aes128_encrypt(iv, TRANSFER_KEY, aes)) return false;
    for (int i = 0; i < 16; i++) key[i] = rnd[3 + i] ^ aes[i] ^ x4[i & 3];
    if (out_x4) memcpy(out_x4, x4, 4);
    return true;
}

/* Apprend UNE action depuis une trame 0x00 captee de la VRAIE telecommande. Disposition 1W :
 *   ctrl0 ctrl1 | dest[3] | src[3] | cmd | charge utile | code roulant[2] | HMAC[6] | CRC[2]
 * La charge utile reelle = n - 9 - 2 - 6 - 2, capturee a sa VRAIE longueur et rejouee VERBATIM : on ne
 * reecrit RIEN, pas meme l'octet du bouton, puisque chaque action a sa propre capture. On remplit UNE
 * action de *out (cmd_target, payload[action], low_power) ; l'appelant a mis *out a zero et appelle
 * cette fonction une fois par action, plus io_enroll_from_capture. Longueur et CRC verifies : une
 * capture tronquee ou bruitee est refusee. Rend 0 si exploitable. */
extern "C" int io_profile_from_capture(const uint8_t *frame, int n, io_profile_t *out, io_action_t action) {
    if (!frame || !out || action < 0 || action >= IO_ACTION_COUNT) return -1;
    const int overhead = OFFSET_DATA + ROLLING_CODE_SIZE + HMAC_SIZE + CRC_SIZE;   /* 9 + 2 + 6 + 2 = 19 */
    int data_len = n - overhead;
    if (data_len < 3 || data_len > IO_PROFILE_PAYLOAD_MAX) return -1;     /* au moins origin/fabricant/bouton */
    if (n > FRAME_MAX_SIZE || get_frame_length(frame[OFFSET_CTRL_BYTE_0]) != n ||
        (frame[OFFSET_CTRL_BYTE_0] & (CTRL0_ORDER_MASK | CTRL0_PROTOCOL_MASK)) != (CTRL0_ORDER_MASK | CTRL0_PROTOCOL_MASK) ||
        !crypto::verify_crc16(frame, n) || frame[OFFSET_COMMAND_ID] != CMD_EXECUTE) return -1;   /* on n'apprend que sur un 0x00 */
    memcpy(out->cmd_target, &frame[OFFSET_DEST_NODE], NODE_ID_SIZE);     /* dest commande, captee */
    memcpy(out->payload[action], &frame[OFFSET_DATA], data_len);         /* charge reelle, rejouee verbatim */
    out->payload_len[action] = (uint8_t)data_len;
    out->low_power = frame[OFFSET_CTRL_BYTE_1];                          /* basse conso captee (sert aussi a l'enrolement) */
    return 0;
}

/* Commande 0x00 valide (meme controle que l'apprentissage), sans rien retenir. */
static bool is_valid_command(const uint8_t *frame, int n) {
    io_profile_t probe;
    memset(&probe, 0, sizeof probe);
    return io_profile_from_capture(frame, n, &probe, IO_ACTION_UP) == 0;
}

/* Octet du bouton dans la charge utile, apres l'origine et l'ACEI (profiles.json, cmd : [[2, ...]]). */
static constexpr int IO_PAYLOAD_BUTTON = 2;

extern "C" int io_command_action(const uint8_t *frame, int n, const io_profile_t *p) {
    if (!p || !is_valid_command(frame, n)) return -1;
    const uint8_t button = frame[OFFSET_DATA + IO_PAYLOAD_BUTTON];
    int found = -1;
    for (int a = 0; a < IO_ACTION_COUNT; a++) {
        if (p->payload_len[a] <= IO_PAYLOAD_BUTTON || p->payload[a][IO_PAYLOAD_BUTTON] != button) continue;
        if (found >= 0) return -1;   /* deux actions au meme code : on ne devine pas */
        found = a;
    }
    return found;
}

/* Le code roulant d'une commande 0x00 precede HMAC et CRC. */
static int rolling_offset(int n) { return n - (int)(HMAC_SIZE + CRC_SIZE + ROLLING_CODE_SIZE); }

static bool targets_broadcast(const uint8_t *frame) {
    return memcmp(&frame[OFFSET_DEST_NODE], IO_PAIR_BROADCAST, NODE_ID_SIZE) == 0;
}

extern "C" bool io_command_capture_prefer(const uint8_t *cur, int ncur, const uint8_t *cand, int ncand) {
    if (!cur || !cand || !is_valid_command(cur, ncur) || !is_valid_command(cand, ncand)) return false;
    if (targets_broadcast(cur) || !targets_broadcast(cand)) return false;
    if (memcmp(&cur[OFFSET_SRC_NODE], &cand[OFFSET_SRC_NODE], NODE_ID_SIZE) != 0) return false;
    return memcmp(&cur[rolling_offset(ncur)], &cand[rolling_offset(ncand)], ROLLING_CODE_SIZE) == 0;
}

/* Releve du 15/12 chez lecanard38 : le geste 1 a retenu la forme longue (F8 .. 0001BF .. 0143C80080D30000),
 * premiere emise sur une descente, et les commandes sont parties vers 00 01 BF ; le moteur n'a pas bouge.
 * La passerelle de reference ne pilote ce moteur qu'en forme courte vers 00 00 3F. */
extern "C" int io_capture_command(uint8_t *buf, int max, uint32_t timeout_ms,
                                  io_rx_packet_fn rx, io_clock_us_fn now_us,
                                  io_carrier_khz_fn carrier_khz, uint32_t *out_khz) {
    if (!buf || max <= 0 || !rx || !now_us || !carrier_khz || !out_khz) return -1;
    uint8_t cand[FRAME_MAX_SIZE];
    int n = 0;
    int64_t until = now_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
        const int64_t left_us = until - now_us();
        if (left_us <= 0) break;
        const int k = rx(cand, sizeof cand, (uint32_t)(left_us / 1000));
        if (k <= 0 || k > max || !is_valid_command(cand, k)) continue;   /* balise, CRC KO, autre commande */
        if (n == 0) {
            memcpy(buf, cand, (size_t)k);
            n = k;
            *out_khz = carrier_khz();
            if (targets_broadcast(buf)) break;                            /* deja la forme courte */
            until = now_us() + (int64_t)IO_CMD_COMPANION_WAIT_MS * 1000; /* attendre la courte du meme appui */
        } else if (io_command_capture_prefer(buf, n, cand, k)) {
            memcpy(buf, cand, (size_t)k);
            n = k;
            *out_khz = carrier_khz();
            break;
        }
    }
    return n;
}

/* Apprend l'enrolement depuis le 0x30 de la VRAIE telecommande, capte pendant sa fenetre PROG : sa
 * destination d'enrolement, son fabricant et son statut. Rien
 * n'est suppose, tout est lu. Remplit les champs d'enrolement de *out (deja mis a zero par l'appelant).
 * Rend 0 si c'est un 0x30 valide, -1 sinon.
 * NOTE (option 2 « Somfy d'abord », 2026-11-05) : l'enrolement EXIGE un 0x30 capte, sans repli. Valide
 * sur Somfy (le remote de lecanard38 emet un 0x30 captable). Velux A RE-VALIDER avec vodhash : si un Velux
 * n'emet pas de 0x30 captable au PROG, on ajoutera a ce moment-la un repli enroll_target <- cmd_target. */
extern "C" int io_enroll_from_capture(const uint8_t *frame, int n, io_profile_t *out) {
    if (!frame || !out) return -1;
    if (n > FRAME_MAX_SIZE || get_frame_length(frame[OFFSET_CTRL_BYTE_0]) != n ||
        (frame[OFFSET_CTRL_BYTE_0] & (CTRL0_ORDER_MASK | CTRL0_PROTOCOL_MASK)) != (CTRL0_ORDER_MASK | CTRL0_PROTOCOL_MASK) ||
        !crypto::verify_crc16(frame, n) || frame[OFFSET_COMMAND_ID] != CMD_KEY_TRANSFER_1W) return -1;  /* dest apprise seulement sur un 0x30 */
    memcpy(out->enroll_target, &frame[OFFSET_DEST_NODE], NODE_ID_SIZE);  /* dest d'enrolement, captee */
    /* Ne pas recopier ctrl1 ici : la capture peut etre FC20 ou FC00 selon la copie retenue. Le bit
     * de commande reste celui appris sur les 0x00 ; la paire d'enrolement force elle-meme 20 -> 00. */
    out->man_id      = frame[OFFSET_PAIR_MAN_ID];                        /* man_id du REMOTE, capte pour INFO (panneau avance) ; notre emission utilise IO_ENROLL_MAN_ID, pas celui-ci */
    out->pair_status = frame[OFFSET_PAIR_STATUS];                        /* statut capte */
    return 0;
}

/* Enrolement SANS 0x30 entendu : l'utilisateur a vu le volet faire son va-et-vient, donc le moteur est en
 * PROG. Journal de joe288 (22/12, #87) : 12 PROG sur 15 non entendus alors que le volet bougeait, et le
 * 0x30 capte ne nous apprend que la destination et le statut, les memes sur toutes les captures. */
extern "C" void io_enroll_defaults(io_profile_t *out) {
    if (!out) return;
    memcpy(out->enroll_target, IO_PAIR_BROADCAST, NODE_ID_SIZE);
    out->man_id      = IO_ENROLL_MAN_ID;
    out->pair_status = IO_PAIR_STATUS_DEFAULT;
}

extern "C" bool io_frame_crc_ok(const uint8_t *frame, int n) {
    return frame && n > OFFSET_COMMAND_ID && n <= FRAME_MAX_SIZE && get_frame_length(frame[OFFSET_CTRL_BYTE_0]) == n
        && crypto::verify_crc16(frame, n);
}

extern "C" bool io_frame_src(const uint8_t *frame, int n, uint8_t out[3]) {
    if (!out || !io_frame_crc_ok(frame, n)) return false;
    memcpy(out, &frame[OFFSET_SRC_NODE], NODE_ID_SIZE);
    return true;
}

/* Preuve que la telecommande a mis le moteur en PROG. Journal de joe288 (23/12, #87) : sur sept RESET d'une
 * Velux (3ZR B01), un seul a emis le 0x30, les six autres UNIQUEMENT le 0x2e, quatre copies recues a -33 dBm.
 * Le compteur de la telecommande n'a pas de trou : il n'y avait pas de 0x30 a entendre. Le 0x2e ne porte ni
 * marque ni statut, on prend les valeurs habituelles, validees sur ses trois moteurs. */
extern "C" int io_prog_from_capture(const uint8_t *frame, int n, const uint8_t *src, io_profile_t *out) {
    uint8_t from[NODE_ID_SIZE];
    if (!out || !io_frame_src(frame, n, from)) return -1;
    if (src && memcmp(from, src, NODE_ID_SIZE) != 0) return -1;      /* une autre telecommande, celle d'un voisin */
    if (io_enroll_from_capture(frame, n, out) == 0) return 0;
    const uint8_t mode = CTRL0_ORDER_MASK | CTRL0_PROTOCOL_MASK;
    if ((frame[OFFSET_CTRL_BYTE_0] & mode) != mode || !io_cmd_is_pair_confirm(io_frame_cmd(frame, n))) return -1;
    io_enroll_defaults(out);
    memcpy(out->enroll_target, &frame[OFFSET_DEST_NODE], NODE_ID_SIZE);
    return 0;
}

/* La cle d'un 0x30 n'est chiffree que par une cle de transfert publique : un journal partage la donnerait. */
extern "C" void io_frame_hex_public(const uint8_t *frame, int n, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!frame || n <= 0) return;
    const bool key = io_frame_cmd(frame, n) == CMD_KEY_TRANSFER_1W;
    size_t w = 0;
    for (int i = 0; i < n && w + 3 <= cap; i++) {
        const bool hidden = key && i >= OFFSET_DATA && i < OFFSET_DATA + AES_KEY_SIZE;
        if (hidden) { out[w++] = '*'; out[w++] = '*'; out[w] = 0; }
        else w += (size_t)snprintf(out + w, cap - w, "%02X", frame[i]);
    }
}

/* Nom de marque depuis le man_id capte (octet 25 du 0x30), pour l'affichage du panneau avance.
 * Le marqueur de marque est la seule valeur de marque qui reste declaree (enum). */
extern "C" const char *io_man_name(uint8_t man_id) {
    if (man_id == MANUFACTURER_SOMFY_PAIR) return "Somfy";   /* 0x02 */
    if (man_id == MANUFACTURER_VELUX_PAIR) return "Velux";   /* 0x01 */
    return nullptr;
}

extern "C" bool io_man_is_somfy(uint8_t man_id) { return man_id == MANUFACTURER_SOMFY_PAIR; }

/* Octet de commande d'une trame io a l'offset fixe, ou 0xFF si trop courte (voir io_pair.h). */
extern "C" uint8_t io_frame_cmd(const uint8_t *frame, int n) {
    if (!frame || n <= OFFSET_COMMAND_ID) return 0xFF;
    return frame[OFFSET_COMMAND_ID];
}

/* Libelle d'un octet de commande io pour le journal (voir io_pair.h). Les octets sont ceux declares
 * dans iohome_constants.h : aucune valeur de protocole en dur ici. */
extern "C" const char *io_cmd_label(uint8_t cmd) {
    switch (cmd) {
        case CMD_EXECUTE:        return "0x00 commande";
        case CMD_PRIVATE_WRITE:  return "0x20 private-write";
        case CMD_PAIR_CONFIRM:   return "0x2e confirmation (fin ceremonie)";
        case CMD_KEY_TRANSFER_1W:return "0x30 cle d'enrolement";
        case CMD_REMOVE_1W:      return "0x39 depairage";
        default:                 return nullptr;
    }
}

/* Vrai si l'octet est la confirmation de fin de ceremonie (0x2e) (voir io_pair.h). */
extern "C" bool io_cmd_is_pair_confirm(uint8_t cmd) { return cmd == CMD_PAIR_CONFIRM; }

/* Notre 0x30 : cle enveloppee, marque, statut, code roulant, sans MAC. Consomme un code roulant. */
static bool build_key_transfer(const io_profile_t *profile, const uint8_t src[3], const uint8_t key[16],
                               uint8_t man_id, uint8_t f[31]) {
    memset(f, 0, 31);
    f[OFFSET_CTRL_BYTE_0] = 28 | CTRL0_ORDER_MASK | CTRL0_PROTOCOL_MASK;   /* longueur 31 + debut/fin + protocole 1W */
    /* La capture peut tomber sur la premiere copie FC20. La copie de fermeture doit pourtant etre
     * FC00 : on conserve les autres bits captures, mais on force explicitement le bit LPM a zero. */
    f[OFFSET_CTRL_BYTE_1] = (uint8_t)(profile->low_power & ~CTRL1_LOW_POWER);
    memcpy(&f[OFFSET_DEST_NODE], profile->enroll_target, NODE_ID_SIZE);    /* CAPTE : dest d'enrolement (00 00 3F observe) */
    memcpy(&f[OFFSET_SRC_NODE], src, NODE_ID_SIZE);
    f[OFFSET_COMMAND_ID] = CMD_KEY_TRANSFER_1W;
    if (!crypto::encrypt_1w_key(key, src, &f[OFFSET_DATA])) return false;
    f[OFFSET_PAIR_MAN_ID] = man_id;
    f[OFFSET_PAIR_STATUS] = profile->pair_status;                         /* CAPTE : statut */
    uint16_t seq;
    if (!io_store_next_rolling(src, &seq)) return false;
    f[27] = (uint8_t)(seq >> 8);   /* code roulant (octets 27-28 du 0x30) */
    f[28] = (uint8_t)seq;
    uint16_t crc = crypto::compute_crc16(f, 29);
    f[29] = (uint8_t)crc;          /* CRC16 (octets 29-30), calcule sur NOTRE trame */
    f[30] = (uint8_t)(crc >> 8);
    return true;
}

/* Suite d'appairage d'une telecommande Somfy io, en NOTRE nom (IO_SOMFY_PAIR_STEPS). Tout est construit avant la
 * premiere emission : chaque code roulant s'ecrit en flash, ce qui casserait le rythme. */
extern "C" int io_hc_pair_1w_somfy(const io_profile_t *profile, const uint8_t src[3], const uint8_t key[16],
                                   uint8_t *out_frame, int *out_len) {
    if (!profile || !src || !key) return -1;
    constexpr size_t steps = sizeof IO_SOMFY_PAIR_STEPS / sizeof IO_SOMFY_PAIR_STEPS[0];
    struct { uint8_t b[32]; uint8_t n; uint8_t sent; int64_t at; } m[1 + steps] = {};
    if (!build_key_transfer(profile, src, key, MANUFACTURER_SOMFY_PAIR, m[0].b)) return -1;
    m[0].n = 31;
    if (out_frame) memcpy(out_frame, m[0].b, 31);
    if (out_len) *out_len = 31;
    for (size_t i = 0; i < steps; i++) {
        const IoPairStep &s = IO_SOMFY_PAIR_STEPS[i];
        m[1 + i].n = (uint8_t)io_hc_build_signed_1w(src, key, profile->enroll_target, s.cmd, s.data, s.len, m[1 + i].b, sizeof m[1 + i].b);
        if (m[1 + i].n == 0) return -1;
    }
    const int64_t t0 = esp_timer_get_time() + 60000;   /* place pour la relecture de la puce avant la premiere copie */
    for (size_t i = 0; i <= steps; i++) {
        const int64_t burst = t0 + (i ? (int64_t)IO_SOMFY_PAIR_STEPS[i - 1].at_ms * 1000 : 0);
        for (uint8_t c = 0; c < IO_SOMFY_PAIR_COPIES; c++) {
            int64_t at = 0;
            if (io_radio_tx_frame_quiet(m[i].b, m[i].n, burst + (int64_t)c * IO_SOMFY_PAIR_COPY_MS * 1000, &at) != 0) continue;
            if (m[i].sent++ == 0) m[i].at = at;
        }
    }
    bool ok = true;
    for (size_t i = 0; i <= steps; i++) {
        char hex[2 * 32 + 1];
        io_frame_hex_public(m[i].b, m[i].n, hex, sizeof hex);
        io_trace_event("TX suite Somfy %u/%u : %u copies sur %u, a +%d ms : %s", (unsigned)(i + 1), (unsigned)(steps + 1),
                       (unsigned)m[i].sent, (unsigned)IO_SOMFY_PAIR_COPIES, m[i].sent ? (int)((m[i].at - m[0].at) / 1000) : -1, hex);
        ok = ok && m[i].sent > 0;
    }
    return ok ? 0 : -1;   /* une suite a trou n'est pas un succes */
}

extern "C" int io_hc_pair_1w(const io_profile_t *profile, const uint8_t src[3],
                             const uint8_t key[16], uint8_t *out_frame, int *out_len) {
    if (!profile || !src || !key) return -1;
    uint8_t f[31];
    /* marque de l'ENROLEUR (0x01, passerelle de reference + vodhash), PAS celle captee sur la telecommande */
    if (!build_key_transfer(profile, src, key, IO_ENROLL_MAN_ID, f)) return -1;
    if (out_frame) memcpy(out_frame, f, sizeof f);   /* trame exacte, pour le journal de diagnostic */
    if (out_len) *out_len = (int)sizeof f;
    /* Enrolement « nouvelle telecommande » : UN SEUL transfert de cle 0x30, rien d'autre. L'ajout
     * d'une telecommande io se fait PAR PARRAINAGE (doc io « Copy Remote Controller (1W) », #87) :
     * la telecommande deja appairee ouvre l'apprentissage du moteur, nous sommes la nouvelle.
     * La suite complete d'une telecommande Somfy est dans io_hc_pair_1w_somfy.
     * ⚠️ Les deux copies gardent la MEME seq (seuls ctrl1 et son CRC changent) : repasser par le
     *    constructeur incrementerait le code roulant. */
    /* Rafale d'enrolement, ecole passerelle de reference (capture Somfy de lecanard38, 2026-11-08) : DEUX copies a seq
     * CONSTANTE, la 1re avec le bit 0x20 de ctrl1 (FC20, debut de rafale), la 2e sans (FC00),
     * ~143 ms d'ecart. Le CRC couvre ctrl1, recalcule pour la variante FC20. io12k emettait 4x
     * FC00 (ni la reference ni vodhash) -> refus du Somfy. L'ecole vodhash/Velux (4x FC20 identiques)
     * reste un autre motif prouve, non retenu ici car la cible est un Somfy. */
    uint8_t f20[31];
    memcpy(f20, f, sizeof f);
    f20[OFFSET_CTRL_BYTE_1] = (uint8_t)(f[OFFSET_CTRL_BYTE_1] | CTRL1_LOW_POWER); /* bit 0x20 -> FC20 */
    uint16_t crc20 = crypto::compute_crc16(f20, 29);
    f20[29] = (uint8_t)crc20;          /* CRC propre a la variante FC20 */
    f20[30] = (uint8_t)(crc20 >> 8);

    int64_t start20 = 0;
    const int rc20 = io_radio_tx_frame_at(f20, sizeof f20, 0, &start20); /* copie 1 : FC20 */
    const int64_t start00 = start20 + (int64_t)IO_ENROLL_CTRL1_GAP_MS * 1000;
    const int rc00 = io_radio_tx_frame_at(f, sizeof f, start00, NULL);   /* FC00 exactement +143 ms */
    return (rc20 == 0 && rc00 == 0) ? 0 : -1;                     /* une paire partielle n'est pas un succes */
}

/* Ceremonie d'ajout d'un emetteur 1W, recette iohc-flipper (voir IO_PAIR_* dans iohome_constants.h) :
 *   0x39 signe a NOTRE adresse -> 0x30 vers les 4 destinations (meme code roulant).
 * man_id du 0x30 = IO_ENROLL_MAN_ID (0x01, la marque de l'enroleur) ; le man_id capte sur la
 * telecommande d'origine ne sert plus qu'a savoir qu'un PROG a bien ete capte. STOP et DESCENTE, qui
 * suivaient, sont desactives (essai du 2026-11-29, voir plus bas). La
 * telecommande d'origine doit avoir ouvert le mode ajout (PROG) juste avant : l'appelant (clic Appairer)
 * garantit ce moment. L'identite est deja rangee dans io_store. out_frame/out_len recoivent le 0x30
 * vers la 1re destination, pour le journal. */
extern "C" int io_hc_pair_1w_ceremony(const io_profile_t *profile, const uint8_t src[3],
                                      const uint8_t key[16], uint8_t *out_frame, int *out_len) {
    if (!profile || !src || !key) return -1;
    if (profile->man_id == 0) return -1;   /* pas de 0x30 capte : on ne devine pas la marque */

    /* 1. 0x39 signe : n'efface que notre propre entree eventuelle (essai precedent). */
    if (io_hc_send_signed_1w(src, key, IO_PAIR_BROADCAST, CMD_REMOVE_1W, IO_PAIR_REMOVE_DATA,
                             sizeof IO_PAIR_REMOVE_DATA, IO_PAIR_COPIES, IO_PAIR_COPY_GAP_MS) != 0)
        return -1;
    vTaskDelay(pdMS_TO_TICKS(IO_PAIR_STEP_GAP_MS));

    /* 2. 0x30 : cle enveloppee + man_id capte + statut capte + code roulant, sans MAC. */
    uint16_t seq;
    if (!io_store_next_rolling(src, &seq)) return -1;
    uint8_t enc[16];
    if (!crypto::encrypt_1w_key(key, src, enc)) return -1;
    const size_t ndest = sizeof IO_PAIR_DESTS / sizeof IO_PAIR_DESTS[0];
    for (size_t d = 0; d < ndest; d++) {
        uint8_t f[31] = {0};
        f[OFFSET_CTRL_BYTE_0] = 28 | CTRL0_ORDER_MASK | CTRL0_PROTOCOL_MASK;
        memcpy(&f[OFFSET_DEST_NODE], IO_PAIR_DESTS[d], NODE_ID_SIZE);
        memcpy(&f[OFFSET_SRC_NODE], src, NODE_ID_SIZE);
        f[OFFSET_COMMAND_ID] = CMD_KEY_TRANSFER_1W;
        memcpy(&f[OFFSET_DATA], enc, sizeof enc);
        /* man_id de l'ENROLEUR (0x01), pas celui capte sur la telecommande : c'est ce que porte le
         * 0x30 de l'enroleur accepte par ce moteur (capture du 2026-11-08). Essai du 2026-11-29. */
        f[OFFSET_PAIR_MAN_ID] = IO_ENROLL_MAN_ID;
        f[OFFSET_PAIR_STATUS] = profile->pair_status;
        f[27] = (uint8_t)(seq >> 8);
        f[28] = (uint8_t)seq;
        if (io_hc_send_frame_lpm_burst(f, sizeof f, IO_PAIR_COPIES, IO_PAIR_COPY_GAP_MS) != 0) return -1;
        if (d == 0) {
            if (out_frame) memcpy(out_frame, f, sizeof f);
            if (out_len) *out_len = (int)sizeof f;
        }
        if (d + 1 < ndest) vTaskDelay(pdMS_TO_TICKS(IO_PAIR_DEST_GAP_MS));
    }

    /* 3. STOP puis DESCENTE, signes avec la nouvelle cle (fin d'enregistrement Velux).
     * DESACTIVE pour l'essai du 2026-11-29 : l'enroleur accepte par le moteur Somfy n'emet rien apres
     * son 0x30, et on veut voir ce que le moteur fait de la cle seule. A retablir si le Velux en a besoin.
    vTaskDelay(pdMS_TO_TICKS(IO_PAIR_STEP_GAP_MS));
    if (io_hc_send_shutter_1w(src, key, IO_ACTION_STOP) != 0) return -1;
    vTaskDelay(pdMS_TO_TICKS(IO_PAIR_STEP_GAP_MS));
    return io_hc_send_shutter_1w(src, key, IO_ACTION_DOWN);
     */
    return 0;
}
