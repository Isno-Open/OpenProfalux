#include <algorithm>
/* Banc hote : vrai code frame/send/pair/store, radio/NVS/AES simules. */
#include "iohome_frame.h"
#include "iohome_crypto.h"
#include "iohome_constants.h"
#include "io_pair.h"
#include "io_send.h"
#include "io_radio.h"
#include "io_backup.h"
#include "mqtt_uri.h"
#include "nvs.h"
#include <cassert>
#include <cstring>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace iohome;
static std::map<std::string, std::vector<uint8_t>> saved, pending;
static bool commit_ok = true, radio_ok = true, read_ok = true;
static std::vector<std::vector<uint8_t>> sent;
static std::vector<int64_t> sent_at;

extern "C" {
int nvs_open(const char *, int, nvs_handle_t *h) { *h = 1; pending = saved; return ESP_OK; }
void nvs_close(nvs_handle_t) {}
int nvs_commit(nvs_handle_t) { if (!commit_ok) return ESP_ERR_INVALID_STATE; saved = pending; return ESP_OK; }
int nvs_get_blob(nvs_handle_t, const char *key, void *out, size_t *n) {
    if (!read_ok) return ESP_ERR_NO_MEM;
    auto it = pending.find(key);
    if (it == pending.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (*n < it->second.size()) return ESP_ERR_INVALID_STATE;
    *n = it->second.size(); memcpy(out, it->second.data(), *n); return ESP_OK;
}
int nvs_set_blob(nvs_handle_t, const char *key, const void *data, size_t n) {
    const auto *p = static_cast<const uint8_t *>(data);
    pending[key] = std::vector<uint8_t>(p, p + n); return ESP_OK;
}
int nvs_get_u32(nvs_handle_t h, const char *key, uint32_t *out) { size_t n = 4; return nvs_get_blob(h, key, out, &n); }
int nvs_set_u32(nvs_handle_t h, const char *key, uint32_t n) { return nvs_set_blob(h, key, &n, 4); }
int nvs_get_used_entry_count(nvs_handle_t, size_t *n) { *n = saved.size(); return ESP_OK; }
int nvs_erase_all(nvs_handle_t) { pending.clear(); return ESP_OK; }
int nvs_erase_key(nvs_handle_t, const char *key) { return pending.erase(key) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND; }
int io_radio_tx_frame(const uint8_t *p, uint8_t n) {
    return io_radio_tx_frame_at(p, n, 0, NULL);
}
int io_radio_tx_frame_at(const uint8_t *p, uint8_t n, int64_t at, int64_t *actual) {
    const int64_t start = at ? at : (sent_at.empty() ? 1000000 : sent_at.back() + 10000);
    sent.emplace_back(p, p + n); sent_at.push_back(start);
    if (actual) *actual = start;
    return radio_ok ? 0 : -1;
}
}

static int quiet_fail_from = -1;   // rang de la premiere copie muette refusee par la radio, -1 : aucune
extern "C" int io_radio_tx_frame_quiet(const uint8_t *p, uint8_t n, int64_t at, int64_t *actual) {
    if (quiet_fail_from >= 0 && (int)sent.size() >= quiet_fail_from) return -1;
    return io_radio_tx_frame_at(p, n, at, actual);
}
extern "C" int64_t esp_timer_get_time(void) { return 5000000; }
extern "C" void io_trace_event(const char *, ...) {}

/* CRC de reference ; le double AES expose le compteur donne au MAC, sans tester AES. */
namespace iohome { namespace crypto {
bool aes128_encrypt(const uint8_t input[16], const uint8_t key[16], uint8_t output[16]) {
    const uint8_t expected_tk[] = {0x34,0xc3,0x46,0x6e,0xd8,0x8f,0x4e,0x8e,0x16,0xaa,0x47,0x39,0x49,0x88,0x43,0x73};
    if (memcmp(key, expected_tk, 16)) return false;
    for (int i = 0; i < 16; i++) output[i] = input[i] ^ key[i];
    return true;
}
uint16_t compute_crc16(const uint8_t *data, size_t n, uint16_t crc) {
    for (size_t i = 0; i < n; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ ((crc & 1) ? 0x8408 : 0);
    }
    return crc;
}
bool verify_crc16(const uint8_t *p, size_t n) {
    return n >= 2 && compute_crc16(p, n - 2) == (p[n - 2] | p[n - 1] << 8);
}
bool create_1w_hmac(const uint8_t *, size_t, const uint8_t seq[2], const uint8_t[16], uint8_t out[6]) {
    memset(out, 0, 6); memcpy(out, seq, 2); return true;
}
bool encrypt_1w_key(const uint8_t key[16], const uint8_t[3], uint8_t out[16]) {
    memcpy(out, key, 16); return true;
}
}}

// Rafale de COMMANDE = 4 trames meme compteur. first_ctrl1 = octet de controle 1 de la 1re copie : celui
// capte AVEC le bit basse conso, pose d'office (passerelle de reference, 24/10) ; clear_after : la
// commande retire le bit LPM apres la 1re trame. (L'enrolement 0x30 utilise la paire
// de reference FC20->FC00, verifiee separement plus bas, pas cette fonction.)
static void check_burst(uint16_t rolling, size_t counter_at, uint8_t first_ctrl1, bool clear_after) {
    assert(sent.size() == 4);
    for (size_t i = 0; i < sent.size(); i++) {
        const auto &f = sent[i];
        assert(f.size() == sent.front().size());
        assert(std::equal(f.begin() + 2, f.end() - 2, sent.front().begin() + 2));
        assert(f[0] == sent.front()[0]);
        uint8_t expect1 = (i == 0 || !clear_after) ? first_ctrl1 : (uint8_t)(first_ctrl1 & ~0x20);
        assert(f[1] == expect1);
        assert(f[counter_at] == (rolling >> 8) && f[counter_at + 1] == (rolling & 255));
        assert(crypto::verify_crc16(f.data(), f.size()));
    }
    sent.clear();
    sent_at.clear();
}

// Fabrique une trame io valide pour le banc (CRC = celui du stub). hmac=6 pour une commande, 0 pour un 0x30.
static std::vector<uint8_t> mkframe(uint8_t ctrl1, const uint8_t dest[3], uint8_t cmd,
                                    std::vector<uint8_t> body, int hmac) {
    size_t total = 9 + body.size() + 2 /*rolling*/ + hmac + 2 /*crc*/;
    std::vector<uint8_t> f;
    f.push_back((uint8_t)(0xC0 | 0x20 | (total - 3)));   // ordre (debut+fin) + protocole 1W + longueur
    f.push_back(ctrl1);
    f.insert(f.end(), dest, dest + 3);
    const uint8_t remote[3] = {0x6D, 0x18, 0x46};        // la vraie telecommande (indifferent a l'extraction)
    f.insert(f.end(), remote, remote + 3);
    f.push_back(cmd);
    f.insert(f.end(), body.begin(), body.end());
    f.resize(total - 2, 0x00);                           // code roulant + HMAC a zero (le banc ne teste pas l'AES)
    uint16_t c = crypto::compute_crc16(f.data(), f.size());
    f.push_back((uint8_t)c); f.push_back((uint8_t)(c >> 8));
    return f;
}

// Commande 0x00 de la telecommande 6D1846 avec son code roulant, pour les essais de capture du geste 1.
static std::vector<uint8_t> mkcmd(const uint8_t dest[3], std::vector<uint8_t> body, uint16_t rolling) {
    auto f = mkframe(0x00, dest, CMD_EXECUTE, body, 6);
    const size_t r = f.size() - 2 - 6 - 2;
    f[r] = (uint8_t)(rolling >> 8); f[r + 1] = (uint8_t)rolling;
    uint16_t c = crypto::compute_crc16(f.data(), f.size() - 2);
    f[f.size() - 2] = (uint8_t)c; f[f.size() - 1] = (uint8_t)(c >> 8);
    return f;
}

// Recepteur et horloge simules : chaque trame arrive 30 ms apres la precedente (ecart releve le 24/10
// entre la forme longue et la courte) ; file vide = le delai demande s'ecoule sans rien.
static std::vector<std::vector<uint8_t>> air;
static size_t air_pos = 0, rx_calls = 0;
static int64_t fake_now = 0;
static int64_t fake_clock() { return fake_now; }
static uint32_t fake_khz = 0;                       // porteuse mesuree de la derniere trame entendue
static uint32_t fake_carrier() { return fake_khz; }
static int fake_rx(uint8_t *buf, size_t max, uint32_t timeout_ms) {
    rx_calls++;
    if (air_pos >= air.size()) { fake_now += (int64_t)(timeout_ms ? timeout_ms : 1) * 1000; return 0; }
    fake_now += 30000;
    fake_khz = 868900 + (uint32_t)air_pos;           // chaque trame entendue a sa propre mesure
    const auto &f = air[air_pos++];
    if (f.size() > max) return -1;
    memcpy(buf, f.data(), f.size());
    return (int)f.size();
}
static uint32_t captured_khz = 0;
static int capture_from(std::vector<std::vector<uint8_t>> frames, uint8_t *out) {
    air = std::move(frames); air_pos = 0; rx_calls = 0; fake_now = 1000000; captured_khz = 0;
    return io_capture_command(out, 32, 8000, fake_rx, fake_clock, fake_carrier, &captured_khz);
}

static void test_command_capture() {
    const uint8_t longdst[3] = {0x00, 0x01, 0xBF};
    // Releve du 15/12 chez lecanard38 : une descente = forme longue vers 00 01 BF puis courte vers 00 00 3F.
    auto lng  = mkcmd(longdst, {0x01,0x43,0xC8,0x00,0x80,0xD3,0x00,0x00}, 0x1C5F);
    auto shrt = mkcmd(IO_PAIR_BROADCAST, {0x01,0x43,0xC8,0x00,0x00,0x00}, 0x1C5F);
    auto next = mkcmd(IO_PAIR_BROADCAST, {0x01,0x43,0xD2,0x00,0x00,0x00}, 0x1C60);   // appui suivant
    // Choix entre deux trames d'un meme appui.
    assert(io_command_capture_prefer(lng.data(), (int)lng.size(), shrt.data(), (int)shrt.size()));
    assert(!io_command_capture_prefer(shrt.data(), (int)shrt.size(), lng.data(), (int)lng.size()));
    assert(!io_command_capture_prefer(lng.data(), (int)lng.size(), next.data(), (int)next.size()));
    auto other = shrt; other[5] ^= 0x01;                                       // autre source
    { uint16_t c = crypto::compute_crc16(other.data(), other.size() - 2);
      other[other.size() - 2] = (uint8_t)c; other[other.size() - 1] = (uint8_t)(c >> 8); }
    assert(!io_command_capture_prefer(lng.data(), (int)lng.size(), other.data(), (int)other.size()));
    auto broken = shrt; broken[9] ^= 0x01;                                     // CRC faux
    assert(!io_command_capture_prefer(lng.data(), (int)lng.size(), broken.data(), (int)broken.size()));

    uint8_t out[32];
    // La longue arrive d'abord, en quatre copies, puis la courte : c'est la courte qui est retenue.
    int n = capture_from({lng, lng, lng, lng, shrt}, out);
    assert(n == (int)shrt.size() && memcmp(out, shrt.data(), shrt.size()) == 0);
    assert(captured_khz == 868900 + 4);                                        // la mesure de la courte
    io_profile_t p; memset(&p, 0, sizeof p);
    assert(io_profile_from_capture(out, n, &p, IO_ACTION_UP) == 0);
    assert(memcmp(p.cmd_target, IO_PAIR_BROADCAST, 3) == 0 && p.payload_len[IO_ACTION_UP] == 6);
    // Un stop n'a que la courte : retenue d'emblee, sans attendre.
    n = capture_from({next, lng}, out);
    assert(n == (int)next.size() && memcmp(out, next.data(), next.size()) == 0 && rx_calls == 1);
    // Trames invalides (CRC faux, rien) avant la bonne : ignorees.
    n = capture_from({broken, shrt}, out);
    assert(n == (int)shrt.size() && memcmp(out, shrt.data(), shrt.size()) == 0);
    // Pas de forme courte du meme appui dans la fenetre : la longue reste (repli d'avant).
    n = capture_from({lng, next, broken}, out);
    assert(n == (int)lng.size() && memcmp(out, lng.data(), lng.size()) == 0);
    assert(captured_khz == 868900);                     // celle de la longue, pas des trames ignorees ensuite
    n = capture_from({lng}, out);
    assert(n == (int)lng.size() && memcmp(out, lng.data(), lng.size()) == 0);
    assert(fake_now - 1000000 < (int64_t)8000 * 1000);                         // la fenetre courte, pas les 8 s
    // Rien de valide : 0 ; arguments invalides : -1.
    assert(capture_from({broken}, out) == 0);
    assert(io_capture_command(nullptr, 32, 10, fake_rx, fake_clock, fake_carrier, &captured_khz) == -1);
    assert(io_capture_command(out, 32, 10, nullptr, fake_clock, fake_carrier, &captured_khz) == -1);
    assert(io_capture_command(out, 32, 10, fake_rx, fake_clock, fake_carrier, nullptr) == -1);
}

/* PROG non entendu mais volet qui a bouge (journal de joe288, 22/12, #87), et cle masquee des journaux. */
static void test_missed_prog() {
    const uint8_t velux[31] = {0xFC,0x20,0x00,0x00,0x3F,0x0E,0xC2,0xC3,0x30,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,0x01,0x01,0x22,0xEC,0,0};
    uint8_t f[31]; memcpy(f, velux, sizeof f);
    uint16_t c = crypto::compute_crc16(f, 29); f[29] = (uint8_t)c; f[30] = (uint8_t)(c >> 8);
    // Les valeurs habituelles valent celles qu'un vrai PROG Velux aurait apprises.
    io_profile_t heard, blind; memset(&heard, 0, sizeof heard); memset(&blind, 0, sizeof blind);
    assert(io_enroll_from_capture(f, sizeof f, &heard) == 0);
    io_enroll_defaults(&blind);
    assert(memcmp(heard.enroll_target, blind.enroll_target, 3) == 0);
    assert(heard.pair_status == blind.pair_status && heard.man_id == blind.man_id);
    // Le journal garde tout sauf la cle.
    char hex[2 * 32 + 1];
    io_frame_hex_public(f, sizeof f, hex, sizeof hex);
    assert(strncmp(hex, "FC2000003F0EC2C330********************************010122EC", 58) == 0 && strlen(hex) == 62);
    // Une commande n'a pas de cle : montree entiere. Tampon trop court : jamais depasse.
    auto cmd = mkcmd(IO_PAIR_BROADCAST, {0x01,0x61,0xD2,0x00,0x00,0x00}, 0x22E4);
    io_frame_hex_public(cmd.data(), (int)cmd.size(), hex, sizeof hex);
    assert(strchr(hex, '*') == nullptr && strlen(hex) == 2 * cmd.size());
    char tiny[6]; io_frame_hex_public(f, sizeof f, tiny, sizeof tiny); assert(strcmp(tiny, "FC20") == 0);
    // CRC : juste, faux, tronquee.
    assert(io_frame_crc_ok(f, sizeof f));
    assert(!io_frame_crc_ok(f, 30));
    f[12] ^= 1; assert(!io_frame_crc_ok(f, sizeof f));
}

/* Releve du 23/12 (joe288, #87) : le RESET d'une Velux n'emet souvent que le 0x2e. */
static void test_velux_prog() {
    // Trames reelles de son journal : une commande STOP et le 0x2e du RESET, meme telecommande 0E C2 C3.
    const uint8_t stop[25] = {0xF6,0x00,0x00,0x00,0x3F,0x0E,0xC2,0xC3,0x00,0x01,0x61,0xD2,0x00,0x00,0x00,0x22,0xF4,0x02,0x1E,0x50,0x85,0xF3,0xBC,0xAA,0xA5};
    const uint8_t prog[20] = {0xF1,0x20,0x00,0x00,0x3F,0x0E,0xC2,0xC3,0x2E,0x00,0x22,0xF6,0xE1,0xE9,0x9F,0x6B,0xEC,0x78,0xC5,0x5E};
    uint8_t src[3];
    assert(io_frame_src(stop, sizeof stop, src) && src[0] == 0x0E && src[1] == 0xC2 && src[2] == 0xC3);
    io_profile_t p; memset(&p, 0, sizeof p);
    assert(io_prog_from_capture(prog, sizeof prog, src, &p) == 0);
    assert(memcmp(p.enroll_target, IO_PAIR_BROADCAST, 3) == 0 && p.pair_status == IO_PAIR_STATUS_DEFAULT && p.man_id == IO_ENROLL_MAN_ID);
    // Une autre telecommande, un CRC faux, une commande ordinaire : pas un PROG.
    const uint8_t neighbour[3] = {0xA0, 0xD4, 0xAE};
    assert(io_prog_from_capture(prog, sizeof prog, neighbour, &p) == -1);
    assert(io_prog_from_capture(prog, sizeof prog, nullptr, &p) == 0);
    uint8_t bad[20]; memcpy(bad, prog, sizeof bad); bad[12] ^= 1;
    assert(io_prog_from_capture(bad, sizeof bad, src, &p) == -1);
    assert(io_prog_from_capture(stop, sizeof stop, src, &p) == -1);
    assert(io_prog_from_capture(prog, 19, src, &p) == -1);
}

/* Un masque que personne n'appelle ne protege rien : les journaux n'ecrivent aucune trame io par eux-memes. */
static std::string source_of(const char *path) {
    FILE *in = fopen(path, "r"); assert(in);
    std::string src; char chunk[4096]; size_t k;
    while ((k = fread(chunk, 1, sizeof chunk, in)) > 0) src.append(chunk, k);
    fclose(in);
    return src;
}
static int count_of(const std::string &src, const char *needle) {
    int n = 0;
    for (size_t at = src.find(needle); at != std::string::npos; at = src.find(needle, at + 1)) n++;
    return n;
}
static void test_logs_use_mask() {
    const std::string radio = source_of("../../main/radio.c"), io = source_of("../../main/io/io_radio.c"), web = source_of("../../main/web_ui.c");
    assert(count_of(radio, "io_frame_hex_public(") == 4);   // entendu au PROG, notre 0x30, apres emission, ecoute permanente
    assert(count_of(io, "io_frame_hex_public(io_bytes, m, hex, sizeof hex);") == 1);
    assert(count_of(web, "io_frame_hex_public(") == 2);      // capture d'un geste, 0x30 de l'ancien flux
    assert(count_of(web, "io_radio_last_carrier_khz(), hex);") == 0);
    assert(count_of(web, "io_radio_last_carrier_khz(), shown);") == 2);
    for (const char *raw : {"ourframe[i]", "iob[i]", "\"%02X\", buf[i]"}) assert(count_of(radio, raw) == 0);
    assert(count_of(web, "io_enroll_defaults(&profile);") == 1);
    // PROG non entendu : la marque declaree par le profil decide de la forme, et jamais contre une marque captee.
    const size_t defaults = web.find("io_enroll_defaults(&profile);"), declared = web.find("if (profok && !key_heard && declared_man) profile.man_id = declared_man;");
    assert(declared != std::string::npos && defaults < declared && declared < web.find("radio_io_enroll(&profile"));
    assert(count_of(web, "key_heard = profok && !io_cmd_is_pair_confirm(io_frame_cmd(frame, n));") == 1);
    assert(count_of(radio, "r = somfy ? io_hc_pair_1w_somfy(profile, src, key, ourframe, &ourlen) : io_hc_pair_1w(profile, src, key, ourframe, &ourlen);") == 1);
    const std::string profiles = source_of("../../main/web/profiles.json");
    assert(count_of(profiles, "\"io\": { \"man_id\": 2, \"learn\": \"Sur une Somfy io") == 1 && count_of(profiles, "\"io\": { \"man_id\": 1, \"learn\": \"Sur une Velux io") == 1);
    assert(count_of(source_of("../../../ui/src/views/devices/IoFlow.vue"), "man_id: profile.value?.io?.man_id }") == 1);
    // Aucune place : refus AVANT d'emettre. Appairage rate ou volet supprime : identite oubliee.
    assert(web.find("if (!shutters_has_room())") < web.find("radio_io_enroll(&profile"));
    assert(count_of(radio, "    }\n    /* Un nouvel essai tire une autre identite") == 1 && count_of(radio, "\n    if (r != 0) io_store_erase(src);") == 1);
    assert(count_of(web, "radio_io_forget(src);") == 1);   // emis mais volet non cree
    const std::string shutters = source_of("../../main/shutters.c"), trace = source_of("../../main/io/io_trace.c");
    assert(count_of(shutters, "radio_io_forget(src3)") == 1);
    // Releves edites : sous le mutex des compteurs, jamais par io_store directement.
    assert(count_of(shutters, "radio_io_set_profile(src3, p)") == 1 && count_of(shutters, "io_store_set") == 0);
    // GDO0 : l'ESP32 lache la broche avant que la puce la pilote, et la reprend au retour en OOK.
    const size_t release = io.find("cc1101_gdo0_to_chip(true);"), phy = io.find("cc1101_apply_phy(RADIO_PHY_IO_FSK);");
    assert(release != std::string::npos && release < phy && count_of(io, "cc1101_gdo0_to_chip(false);") == 1);
    // Un boitier sans io ne trace pas ses emissions OOK ; l'ecriture differee attend le silence et la radio.
    assert(count_of(radio, "if (!io_trace_active()) return;") == 1);
    assert(count_of(trace, ">= IO_TRACE_QUIET_US") == 1 && trace.find("if (s_radio_lock) s_radio_lock();") < trace.find("        io_trace_flush();\n        if (s_radio_unlock)"));
    assert(count_of(radio, "io_trace_set_radio_lock(trace_radio_lock, trace_radio_unlock);") == 1);
    // Le 0x2e n'est accepte que de la telecommande du geste 1, a l'ecoute comme a l'appairage.
    assert(count_of(radio, "io_prog_from_capture(buf, k, src, &probe) == 0") == 1);
    assert(count_of(web, "has_src ? src : NULL") == 1 && count_of(web, "io_prog_from_capture(frame, n, remote, &profile) == 0") == 1);
}

// Sauvegarde puis restauration sur un AUTRE boitier (memoire vide) : sans la cle et le compteur, le volet restaure
// n'emettait rien (issue #87).
static void test_backup(const uint8_t src[3], const uint8_t key[16], const io_profile_t &profile) {
    const auto before = saved;
    assert(io_store_set(src, key, &profile, 0x0200));
    io_identity_t id, back;
    char line[IO_IDENTITY_TEXT_MAX];
    assert(io_store_export(src, &id) == IO_STORE_FOUND && id.rolling == 0x0200);
    assert(io_identity_format(&id, line, sizeof line) && io_identity_parse(line, &back));
    { char again[IO_IDENTITY_TEXT_MAX]; assert(io_identity_format(&back, again, sizeof again) && std::string(again) == line); }
    // L'autre boitier : rien en memoire, l'ordre est refuse ; apres restauration il part, compteur en avance.
    saved.clear(); pending.clear();
    sent.clear(); sent_at.clear();
    assert(io_hc_send_shutter_1w(src, key, IO_ACTION_UP) == -1 && sent.empty());
    assert(io_store_restored_rolling(src, back.rolling, &back.rolling));
    assert(back.rolling == 0x0200 + IO_RESTORE_ROLLING_JUMP);
    const uint8_t other[3] = {0x05, 0x66, 0x66};
    assert(io_store_set(other, key, &profile, 1) && io_store_replace(&back, 1));
    uint8_t k2[16]; io_profile_t p2;
    assert(!io_store_get_key(other, k2) && saved.size() == 3);   // les anciennes identites ne s'accumulent pas
    assert(io_store_get_key(src, k2) && memcmp(k2, key, 16) == 0 && io_store_get_profile(src, &p2) && memcmp(&p2, &profile, sizeof p2) == 0);
    assert(io_hc_send_shutter_1w(src, k2, IO_ACTION_UP) == 0 && !sent.empty());
    uint16_t seq; uint32_t roll;
    assert(io_store_next_rolling(src, &seq) && seq == 0x0200 + IO_RESTORE_ROLLING_JUMP + 1);
    // NVS sans memoire : ERREUR, jamais « absente » (une cle absente est effacee par la restauration).
    read_ok = false;
    assert(io_store_export(src, &back) == IO_STORE_ERROR && io_store_export(other, &back) == IO_STORE_ERROR && !io_store_restored_rolling(src, 1, &roll));
    read_ok = true;
    assert(io_store_export(other, &back) == IO_STORE_ABSENT);
    // Une vieille sauvegarde ne fait jamais reculer le compteur ; en fin de course il plafonne, et l'identite
    // epuisee ne bloque pas la sauvegarde des autres.
    assert(io_store_set(src, key, &profile, 0x4000) && io_store_restored_rolling(src, 0x0200, &roll) && roll == 0x4000);
    assert(io_store_restored_rolling(other, 65530, &roll) && roll == 65535);
    assert(io_store_set(src, key, &profile, 65535) && io_store_next_rolling(src, &seq) && io_store_export(src, &back) == IO_STORE_ABSENT);
    commit_ok = false; assert(!io_store_replace(&id, 1)); commit_ok = true;
    assert(io_store_replace(nullptr, 0) && saved.empty());
    // Le plus long profil tient dans la ligne ; une identite incomplete ne s'exporte pas.
    io_identity_t big = id; big.rolling = 65535;
    for (int a = 0; a < IO_ACTION_COUNT; a++) { memset(big.profile.payload[a], 0xAB, IO_PAYLOAD_SEND_MAX); big.profile.payload_len[a] = IO_PAYLOAD_SEND_MAX; }
    assert(io_identity_format(&big, line, sizeof line) && io_identity_parse(line, &back) && back.rolling == 65535);
    const uint8_t unknown[3] = {0x05, 0x55, 0x55};
    assert(io_store_export(unknown, &back) == IO_STORE_ABSENT && !io_identity_format(&id, line, 20));
    // Tout ou rien : chaque alteration est refusee.
    assert(io_identity_format(&id, line, sizeof line));
    const std::string good = line;
    for (size_t i = 0; i < good.size(); i++) assert(!io_identity_parse(good.substr(0, i).c_str(), &back));
    for (const std::string &bad : {good + ",00", good + "0", "2" + good.substr(1), good + " ", std::string("1,"), std::string("")}) assert(!io_identity_parse(bad.c_str(), &back));
    { std::string z = good; z[good.find(',') + 1] = 'G'; assert(!io_identity_parse(z.c_str(), &back)); }
    { std::string z = good; const size_t c = z.find(",512,"); assert(c != std::string::npos); z.replace(c, 5, ",65536,"); assert(!io_identity_parse(z.c_str(), &back)); }
    assert(!io_identity_parse(nullptr, &back));
    // Le broker sans ses identifiants.
    char uri[64];
    for (const auto &c : {std::pair<const char *, const char *>{"mqtt://192.168.1.2:1883", "mqtt://192.168.1.2:1883"}, {"mqtts://u:p@ss@h.fr:8883", "mqtts://h.fr:8883"}, {"u:p@h", "h"}})
        assert(mqtt_uri_public(c.first, uri, sizeof uri) && std::string(uri) == c.second);
    assert(!mqtt_uri_public("", uri, sizeof uri) && !mqtt_uri_public(nullptr, uri, sizeof uri) && !mqtt_uri_public("mqtt://u:p@", uri, sizeof uri) && !mqtt_uri_public("mqtt://192.168.1.2", uri, 8));
    // Cablage : la sauvegarde les ecrit, la restauration lit tout avant de ranger, et avant de toucher aux volets.
    const std::string sh = source_of("../../main/shutters.c");
    assert(count_of(sh, "const bool io_ok = backup_add_io_locked(root);") == 1 && count_of(sh, "root && backup_add_io_locked(root) ?") == 1);
    const size_t read = sh.find("!backup_read_io(root, io_next, &n_next)"), copy = sh.find("!save_prev_copy_locked(PREV_CFG_FILE)");
    const size_t swap = sh.find("= radio_io_replace(io_next, n_next, io_now, n_now)"), model = sh.find("    reset_state();\n    cfg_model_import(&s_model, root);");
    assert(read < copy && copy < swap && swap < model && model != std::string::npos);
    assert(count_of(sh, "mqtt_pass") == 0);
    saved = before; pending = before;
}

// Suivi de la telecommande d'origine : l'action se lit dans le profil du volet, quelle que soit la forme de la trame.
static void test_command_action() {
    const uint8_t broadcast[3] = {0x00, 0x00, 0x3F}, somfy_long[3] = {0x00, 0x01, 0xBF};
    /* Charge Velux relevee chez joe288 (3ZR B01, 23/12) : 01 61 D2 00 00 00 ; monter et descendre : profiles.json. */
    auto velux = [&](uint8_t button) { return mkframe(0x00, broadcast, CMD_EXECUTE, {0x01, 0x61, button, 0x00, 0x00, 0x00}, 6); };
    auto action = [](const std::vector<uint8_t> &f, const io_profile_t *p) { return io_command_action(f.data(), (int)f.size(), p); };
    io_profile_t p; memset(&p, 0, sizeof p);
    const uint8_t buttons[IO_ACTION_COUNT] = {0x00, 0xD2, 0xC8};
    for (int a = 0; a < IO_ACTION_COUNT; a++) {
        auto f = velux(buttons[a]);
        assert(io_profile_from_capture(f.data(), (int)f.size(), &p, (io_action_t)a) == 0);
    }
    for (int a = 0; a < IO_ACTION_COUNT; a++) assert(action(velux(buttons[a]), &p) == a);
    /* Forme longue d'une Somfy io, meme octet de bouton : meme action. */
    assert(action(mkframe(0x00, somfy_long, CMD_EXECUTE, {0x01, 0x43, 0xC8, 0x00, 0x80, 0xD3, 0x00, 0x00}, 6), &p) == IO_ACTION_DOWN);
    assert(action(velux(0x64), &p) == -1);                                  // position intermediaire : inconnue
    assert(action(mkframe(0x20, broadcast, 0x20, {0x01, 0x61, 0xC8, 0x00, 0x00, 0x00}, 6), &p) == -1);   // pas un 0x00
    auto broken = velux(0xC8); broken[11] ^= 0x01;
    assert(action(broken, &p) == -1);                                       // CRC faux
    io_profile_t empty; memset(&empty, 0, sizeof empty);
    assert(action(velux(0x00), &empty) == -1);                              // un profil vide n'est pas « monter »
    io_profile_t no_up = p; no_up.payload_len[IO_ACTION_UP] = 0; memset(no_up.payload[IO_ACTION_UP], 0, sizeof no_up.payload[0]);
    assert(action(velux(0x00), &no_up) == -1);                              // montee non apprise : ses zeros ne comptent pas
    io_profile_t twin = p; memcpy(twin.payload[IO_ACTION_STOP], twin.payload[IO_ACTION_UP], sizeof twin.payload[0]);
    assert(action(velux(0x00), &twin) == -1);                               // deux actions au meme code
    assert(io_command_action(nullptr, 25, &p) == -1 && action(velux(0x00), nullptr) == -1);
}

int main() {
    test_command_action();
    test_command_capture();
    test_missed_prog();
    test_velux_prog();
    test_logs_use_mask();
    const uint8_t cmd_dst[3]    = {0x00, 0x01, 0xBF};    // dest des commandes (Somfy)
    const uint8_t enroll_dst[3] = {0x00, 0x00, 0x3F};    // dest d'enrolement (capte du 0x30)
    // Trois commandes 0x00 reelles d'un Somfy secteur (ctrl1 = 0x00) : seules [2] (bouton) et [5] different.
    auto up   = mkframe(0x00, cmd_dst, CMD_EXECUTE, {0x01,0x43,0x00,0x00,0x80,0xD3,0x00,0x00}, 6);
    auto stop = mkframe(0x00, cmd_dst, CMD_EXECUTE, {0x01,0x43,0xD2,0x00,0x80,0xD2,0x00,0x00}, 6);
    auto down = mkframe(0x00, cmd_dst, CMD_EXECUTE, {0x01,0x43,0xC8,0x00,0x80,0xD3,0x00,0x00}, 6);
    // Le 0x30 d'enrolement : cle(16) + man_id(0x02 Somfy) + statut(0x01), pas de HMAC.
    std::vector<uint8_t> key30(16); for (int i = 0; i < 16; i++) key30[i] = (uint8_t)(0x40 + i);
    std::vector<uint8_t> body30 = key30; body30.push_back(0x02); body30.push_back(0x01);
    /* La capture retient la PREMIERE copie du couple reel, donc FC20. L'emetteur doit tout de meme
     * reconstruire FC20 -> FC00 ; ce cas attrape la regression FC20 -> FC20. */
    auto enr = mkframe(0x20, enroll_dst, CMD_KEY_TRANSFER_1W, body30, 0);

    // --- Extraction : rien n'est suppose, tout vient des trames. L'appelant met le profil a zero. ---
    io_profile_t profile; memset(&profile, 0, sizeof profile);
    assert(io_profile_from_capture(up.data(),   (int)up.size(),   &profile, IO_ACTION_UP)   == 0);
    assert(io_profile_from_capture(stop.data(), (int)stop.size(), &profile, IO_ACTION_STOP) == 0);
    assert(io_profile_from_capture(down.data(), (int)down.size(), &profile, IO_ACTION_DOWN) == 0);
    assert(io_enroll_from_capture(enr.data(),   (int)enr.size(),  &profile) == 0);
    assert(memcmp(profile.cmd_target, cmd_dst, 3) == 0 && memcmp(profile.enroll_target, enroll_dst, 3) == 0);
    assert(profile.man_id == 0x02 && profile.pair_status == 0x01 && profile.low_power == 0x00);
    assert(profile.payload_len[IO_ACTION_UP] == 8 && profile.payload_len[IO_ACTION_STOP] == 8);
    assert(profile.payload[IO_ACTION_UP][2]   == 0x00 && profile.payload[IO_ACTION_UP][5]   == 0xD3);
    assert(profile.payload[IO_ACTION_DOWN][2] == 0xC8 && profile.payload[IO_ACTION_DOWN][5] == 0xD3);
    assert(profile.payload[IO_ACTION_STOP][2] == 0xD2 && profile.payload[IO_ACTION_STOP][5] == 0xD2);
    // Captures invalides : tronquee, CRC casse, mauvaise commande.
    assert(io_profile_from_capture(up.data(), (int)up.size() - 1, &profile, IO_ACTION_UP) == -1);
    up[9] ^= 1; assert(io_profile_from_capture(up.data(), (int)up.size(), &profile, IO_ACTION_UP) == -1); up[9] ^= 1;
    assert(io_enroll_from_capture(up.data(), (int)up.size(), &profile) == -1);   // un 0x00 n'est pas un 0x30

    // Deux identites quelconques, en plage controleur.
    uint8_t src[3] = {0x06, 0xC1, 0x84}, src2[3] = {0x07, 0x11, 0x22}, key2[16];
    uint8_t key[16] = {0x13,0x96,0x29,0xF8,0x1D,0xE6,0x5A,0x06,0xD8,0x8F,0x13,0xA3,0x10,0x0F,0xC9,0x3E};
    // Identite tiree : adresse en plage controleur quel que soit l'alea, cle = R ^ AES(IV) ^ X4.
    {
        const uint8_t first_bytes[] = {0x00, 0xFF, 0x0D, 0x02, 0x09, 0x7A};
        for (uint8_t fb : first_bytes) {
            uint8_t rnd[19], rs[3], rk[16], rx4[4], iv[16], aes[16];
            for (int i = 0; i < 19; i++) rnd[i] = (uint8_t)(0xA5 ^ (i * 37) ^ fb);
            rnd[0] = fb;
            assert(io_make_random_identity(rnd, 1762768800000000ULL, rs, rk, rx4));
            assert(rs[0] >= 0x02 && rs[0] <= 0x09 && rs[1] == rnd[1] && rs[2] == rnd[2]);
            for (int i = 0; i < 16; i++) iv[i] = rs[i % 3];
            assert(iohome::crypto::aes128_encrypt(iv, iohome::TRANSFER_KEY, aes));
            for (int i = 0; i < 16; i++) assert((uint8_t)(rk[i] ^ aes[i] ^ rx4[i & 3]) == rnd[3 + i]);
            assert(rx4[3] == 0);   // X4 garde son format, index 0
            // R porte l'alea : meme adresse et meme heure, R different => cle differente
            uint8_t rnd2[19], rk2[16];
            memcpy(rnd2, rnd, 19); rnd2[10] ^= 0x01;
            assert(io_make_random_identity(rnd2, 1762768800000000ULL, rs, rk2, rx4));
            assert(memcmp(rk, rk2, 16) != 0);
        }
        uint8_t rs[3], rk[16];
        assert(!io_make_random_identity(nullptr, 1, rs, rk, nullptr));
    }
    assert(io_store_set(src, key, &profile, 0x1234));
    uint8_t stored_key[16]; io_profile_t stored_profile;
    assert(io_store_get_key(src, stored_key) && memcmp(key, stored_key, 16) == 0);
    assert(io_store_get_profile(src, &stored_profile) && memcmp(&profile, &stored_profile, sizeof profile) == 0);
    assert(sent.empty());

    // Commande MONTER : rejeu VERBATIM de payload[UP] (dest cmd_target). La telecommande captee ne met
    // pas le bit basse conso (0x00) : la 1re copie le porte quand meme, comme la passerelle de reference.
    assert(io_hc_send_shutter_1w(src, key, IO_ACTION_UP) == 0);
    assert(sent[0].size() == 27 && memcmp(&sent[0][2], cmd_dst, 3) == 0);
    assert(sent[0][9+2] == 0x00 && sent[0][9+5] == 0xD3);   // bouton et [5] du vrai UP, non reecrits
    assert(sent[0][17] == 0x12 && sent[0][18] == 0x34);     // code roulant (payload 8 -> offset 17)
    check_burst(0x1234, 17, 0x20, true);
    assert(!io_store_set(src, key, &profile, 0x1234));       // deja consomme : jamais de recul
    assert(io_store_set(src, key, &profile, -1));

    // Commande DESCENDRE : payload[DOWN] verbatim ([2]=C8, [5]=D3), distinct de UP.
    assert(io_hc_send_shutter_1w(src, key, IO_ACTION_DOWN) == 0);
    assert(sent[0][9+2] == 0xC8 && sent[0][9+5] == 0xD3);
    check_burst(0x1235, 17, 0x20, true);

    // Enrolement ecole passerelle de reference (capture Somfy de lecanard38 2026-11-08) : EXACTEMENT 2 copies a seq
    // CONSTANTE, FC20 (bit 0x20 de ctrl1) puis FC00. man_id = IO_ENROLL_MAN_ID (0x01, marque de
    // l'ENROLEUR), PAS le man_id capte du remote (0x02 ici). Le CRC couvre ctrl1 : propre a chaque
    // variante. (Ni 4x FC00 d'io12k, ni 4x FC20 de vodhash : la paire du Somfy.)
    assert(io_hc_pair_1w(&profile, src, key, NULL, NULL) == 0);
    assert(sent.size() == 2);                                              // paire de reference, pas 4 copies
    for (const auto &f : sent) {
        assert(f.size() == 31 && f[8] == 0x30 && memcmp(&f[2], enroll_dst, 3) == 0);
        assert(f[25] == IO_ENROLL_MAN_ID && f[26] == 0x01);               // enroleur 0x01, statut 0x01
        assert(f[27] == 0x12 && f[28] == 0x36);                           // MEME seq 0x1236 sur les 2
        assert(crypto::verify_crc16(f.data(), f.size()));                 // CRC propre a chaque variante
    }
    assert(sent[0][1] == 0x20 && sent[1][1] == 0x00);                     // copie 1 = FC20, copie 2 = FC00
    assert(sent_at[1] - sent_at[0] == (int64_t)IO_ENROLL_CTRL1_GAP_MS * 1000); // debut-a-debut = 143 ms
    assert(std::equal(sent[0].begin() + 2, sent[0].end() - 2, sent[1].begin() + 2));  // seul ctrl1+CRC changent
    assert(sent[0][0] == sent[1][0]);
    sent.clear();
    sent_at.clear();

    commit_ok = false;
    assert(io_hc_send_shutter_1w(src, key, IO_ACTION_DOWN) == -1 && sent.empty());
    assert(!io_store_set(src, key, &profile, 0x2000));
    commit_ok = true;
    radio_ok = false;
    assert(io_hc_send_shutter_1w(src, key, IO_ACTION_DOWN) == -1);
    check_burst(0x1237, 17, 0x20, true);   // une seule rafale meme si chaque TX echoue
    radio_ok = true;
    assert(io_store_set(src, key, &profile, 65535));
    assert(io_hc_send_shutter_1w(src, key, IO_ACTION_STOP) == 0);
    assert(sent[0][9+2] == 0xD2 && sent[0][9+5] == 0xD2);   // STOP : [5]=D2, pas D3
    check_burst(65535, 17, 0x20, true);
    assert(io_hc_send_shutter_1w(src, key, IO_ACTION_STOP) == -1 && sent.empty());
    assert(!io_store_set(src, key, &profile, 0));
    assert(io_store_erase_all() == 3);
    assert(!io_store_get_key(src, key2));
    uint16_t seq;
    assert(!io_store_next_rolling(src, &seq));
    assert(io_store_set(src, key, &profile, 0));
    assert(io_store_next_rolling(src, &seq) && seq == 0);
    // Identite FRAICHE (rolling=-1, jamais vue en NVS) : compteur initial = IO_ENROLL_INITIAL_ROLLING
    // (0x0003), verite terrain de la passerelle de reference (ses identites demarrent a 0003). src2 n'a jamais ete stockee.
    assert(io_store_set(src2, key, &profile, -1));
    assert(io_store_next_rolling(src2, &seq) && seq == 0x0003);   // 0x0003 voulu (reference), pas le vieux 0x0001
    // Editer les releves : profil change, cle et compteur intacts. Oublier une identite n'enleve que la sienne.
    {
        io_profile_t edited = profile, back; edited.man_id = 0x01;
        const size_t before = saved.size();
        assert(io_store_set_profile(src2, &edited) && io_store_get_profile(src2, &back) && back.man_id == 0x01);
        assert(io_store_next_rolling(src2, &seq) && seq == 0x0004);
        const uint8_t unknown[3] = {0x05, 0x55, 0x55};
        assert(!io_store_set_profile(unknown, &edited) && saved.size() == before);
        assert(io_store_erase(unknown) && saved.size() == before);
        assert(io_store_erase(src2) && saved.size() == before - 3 && !io_store_get_key(src2, key2));
        assert(io_store_get_key(src, key2) && memcmp(key2, key, 16) == 0);
        commit_ok = false; assert(!io_store_erase(src)); commit_ok = true;
        assert(io_store_get_key(src, key2));   // effacement non valide en flash : l'identite reste
    }
    test_backup(src, key, profile);
    // Ceremonie d'ajout : 0x39 signe a NOTRE adresse vers 00003F, puis 0x30 vers les 4 destinations au
    // MEME code roulant, avec le man_id de l'ENROLEUR (IO_ENROLL_MAN_ID), pas celui capte. Rien apres le
    // 0x30 : STOP et DESCENTE sont desactives (essai du 2026-11-29). Chaque trame : 4 copies, la 1re avec
    // le bit basse conso, un code roulant par trame.
    sent.clear(); sent_at.clear();
    assert(io_store_set(src, key, &profile, 0x0100));
    uint8_t cer30[31]; int cer30_len = 0;
    assert(io_hc_pair_1w_ceremony(&profile, src, key, cer30, &cer30_len) == 0);
    assert(sent.size() == 4 + 16);                                       // 0x39 puis 0x30 x4 dest, aucune commande
    auto check_group = [&](size_t first, uint8_t cmd, const uint8_t dst[3], size_t seq_at, uint16_t seq,
                           bool lpm_first) {
        for (size_t c = 0; c < 4; c++) {
            const auto &f = sent[first + c];
            assert(f[8] == cmd && memcmp(&f[2], dst, 3) == 0 && memcmp(&f[5], src, 3) == 0);
            assert(f[1] == ((lpm_first && c == 0) ? 0x20 : 0x00));
            assert(f[seq_at] == (seq >> 8) && f[seq_at + 1] == (seq & 0xFF));
            assert(crypto::verify_crc16(f.data(), f.size()));
            assert(std::equal(f.begin() + 2, f.end() - 2, sent[first].begin() + 2));   // seuls ctrl1 et CRC changent
        }
    };
    check_group(0, 0x39, IO_PAIR_BROADCAST, 10, 0x0100, true);
    for (size_t d = 0; d < 4; d++) {
        check_group(4 + 4 * d, 0x30, IO_PAIR_DESTS[d], 27, 0x0101, true);   // meme code roulant partout
        assert(sent[4 + 4 * d][25] == IO_ENROLL_MAN_ID && sent[4 + 4 * d][26] == profile.pair_status);
    }
    assert(profile.man_id == 0x02 && IO_ENROLL_MAN_ID == 0x01);          // le man_id capte (0x02) n'est PAS emis
    assert(cer30_len == 31 && memcmp(&cer30[2], IO_PAIR_DESTS[0], 3) == 0 && cer30[8] == 0x30);
    sent.clear(); sent_at.clear();
    io_profile_t no_man = profile;
    no_man.man_id = 0;                                                   // pas de 0x30 capte : on ne devine pas
    assert(io_hc_pair_1w_ceremony(&no_man, src, key, NULL, NULL) == -1 && sent.empty());

    // Suite Somfy : les octets de la telecommande 6D1846 (capture du 17/12), dans l'ordre, un code roulant par
    // trame, quatre copies identiques a 25 ms, aucune basse conso, et jamais de 0x39.
    {
        static const struct { int at; uint8_t cmd; std::vector<uint8_t> data; } want[] = {
            {0, 0x30, {}}, {111, 0x20, {2,3,0x0C,0,0}}, {388, 0x20, {2,3,5,2,0}}, {638, 0x20, {2,3,5,3,0}},
            {888, 0x20, {2,3,5,4,0}}, {1138, 0x20, {2,3,5,5,0}}, {1388, 0x20, {2,3,5,6,0}}, {1638, 0x20, {2,3,5,7,0}},
            {1887, 0x2E, {0}}, {1988, 0x20, {2,3,5,8,0}}, {2137, 0x20, {2,3,5,9,0}}, {2348, 0x20, {2,3,5,0xFF,0}}};
        const size_t steps = sizeof want / sizeof want[0];
        sent.clear(); sent_at.clear();
        assert(io_store_set(src, key, &profile, 0x0200));
        uint8_t f30[31]; int f30_len = 0;
        assert(io_man_is_somfy(0x02) && !io_man_is_somfy(0x01));
        assert(io_hc_pair_1w_somfy(&profile, src, key, f30, &f30_len) == 0);
        assert(sent.size() == 4 * steps);
        for (size_t i = 0; i < steps; i++) for (size_t c = 0; c < 4; c++) {
            const auto &f = sent[4 * i + c];
            const uint16_t seq = (uint16_t)(0x0200 + i);
            assert(f == sent[4 * i] && f[1] == 0x00 && f[8] == want[i].cmd && f[8] != 0x39);
            assert(memcmp(&f[2], enroll_dst, 3) == 0 && memcmp(&f[5], src, 3) == 0);
            assert(sent_at[4 * i + c] - sent_at[0] == (want[i].at + 25 * (int)c) * 1000LL);
            assert(crypto::verify_crc16(f.data(), f.size()));
            if (i == 0) {
                assert(f.size() == 31 && f[0] == 0xFC && f[25] == 0x02 && f[26] == 0x01 && f[27] == (seq >> 8) && f[28] == (seq & 255));
                continue;
            }
            const size_t n = want[i].data.size();
            assert(f.size() == 9 + n + 2 + 6 + 2 && f[0] == (n == 5 ? 0xF5 : 0xF1));   // en-tetes captes
            assert(std::equal(want[i].data.begin(), want[i].data.end(), f.begin() + 9));
            assert(f[9 + n] == (seq >> 8) && f[10 + n] == (seq & 255));
        }
        assert(f30_len == 31 && memcmp(f30, sent[0].data(), 31) == 0);
        sent.clear(); sent_at.clear();
        quiet_fail_from = 4 * 11;                                            // la derniere salve ne part pas
        assert(io_store_set(src, key, &profile, 0x0300));
        assert(io_hc_pair_1w_somfy(&profile, src, key, NULL, NULL) == -1);   // une suite a trou n'est pas un succes
        quiet_fail_from = -1; sent.clear(); sent_at.clear();
    }
    puts("banc io 1W : capture par action + enrolement, rejeu verbatim, identite, compteur, rafales et persistance OK");
}
