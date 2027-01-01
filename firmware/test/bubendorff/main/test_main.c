/*
 * Banc du codec Bubendorff (bubendorff.c), sur PC. Voir README.md.
 *
 * Les vecteurs viennent d'une AUTRE ecriture du meme calcul (un modele Python, confronte a des trames
 * de reference), pas du code teste. Identites et graines y sont arbitraires : aucune n'est reelle.
 * Ce que le banc ne prouve pas : qu'un volet obeisse. Cela demande un volet.
 */
#include "bubendorff.h"
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { g_fail++; printf("  FAIL (%d) ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint32_t source, seed; uint16_t counter; uint8_t cmd; const char *hex; } vector_t;
static const vector_t VECTORS[] = {
    { 0x011234, 0xCAFEF00Du,     0, 0x00, "a601123400011680cafef00d80c06f" },
    { 0x011234, 0xCAFEF00Du,     1, 0x00, "a60112340001d05a11aa227580ec2c" },
    { 0x011234, 0xCAFEF00Du,     2, 0x00, "a60112340001411fce5403d380212d" },
    { 0x011234, 0xCAFEF00Du,     2, 0x01, "a60112340001411fce5403d381e1ec" },
    { 0x011234, 0xCAFEF00Du,     2, 0x0A, "a60112340001411fce5403d38a26ad" },
    { 0x011234, 0xCAFEF00Du,     8, 0x00, "a60112340001146dfe64f9b5806366" },
    { 0x011234, 0xCAFEF00Du,     9, 0x00, "a6011234000128dafcee75d400e43b" },
    { 0x011234, 0xCAFEF00Du,    10, 0x00, "a6011234000151b4d8a81e9d00aef8" },
    { 0x011234, 0xCAFEF00Du,   300, 0x00, "a6011234000125d7c2a8fba8005f9a" },
    { 0x011234, 0xCAFEF00Du,   300, 0x01, "a6011234000125d7c2a8fba8019f5b" },
    { 0x011234, 0xCAFEF00Du,   300, 0x0A, "a6011234000125d7c2a8fba80a581a" },
    { 0x011234, 0xCAFEF00Du,  4097, 0x00, "a601123400013a10308eaaf100353d" },
    { 0x011234, 0xCAFEF00Du, 51443, 0x00, "a601123400010168b78a080000d2ec" },
    { 0x011234, 0xCAFEF00Du, 51444, 0x00, "a601123400011680cafef00d80c06f" },
    { 0x011234, 0xCAFEF00Du, 51445, 0x00, "a60112340001d05a11aa227580ec2c" },
    { 0x011234, 0xCAFEF00Du, 65535, 0x00, "a60112340001c2f515459790007099" },
    { 0x01BEEF, 0x00000007u,     0, 0x00, "a601beef000116800000000780b588" },
    { 0x01BEEF, 0x00000007u,     1, 0x00, "a601beef0001d05ad66d1f1f803b53" },
    { 0x01BEEF, 0x00000007u,     2, 0x00, "a601beef0001411f7fc016b680810f" },
    { 0x01BEEF, 0x00000007u,     2, 0x01, "a601beef0001411f7fc016b68141ce" },
    { 0x01BEEF, 0x00000007u,     2, 0x0A, "a601beef0001411f7fc016b68a868f" },
    { 0x01BEEF, 0x00000007u,     8, 0x00, "a601beef0001146d014fc5e780e1ce" },
    { 0x01BEEF, 0x00000007u,     9, 0x00, "a601beef000128da0363ae25002979" },
    { 0x01BEEF, 0x00000007u,    10, 0x00, "a601beef000151b49f0ab89a0014c5" },
    { 0x01BEEF, 0x00000007u,   300, 0x00, "a601beef000125d7421a22b2007c2e" },
    { 0x01BEEF, 0x00000007u,   300, 0x01, "a601beef000125d7421a22b201bcef" },
    { 0x01BEEF, 0x00000007u,   300, 0x0A, "a601beef000125d7421a22b20a7bae" },
    { 0x01BEEF, 0x00000007u,  4097, 0x00, "a601beef00013a108304aed9002805" },
    { 0x01BEEF, 0x00000007u, 51443, 0x00, "a601beef000101686e22d10400444a" },
    { 0x01BEEF, 0x00000007u, 51444, 0x00, "a601beef000116800000000780b588" },
    { 0x01BEEF, 0x00000007u, 51445, 0x00, "a601beef0001d05ad66d1f1f803b53" },
    { 0x01BEEF, 0x00000007u, 65535, 0x00, "a601beef0001c2f5cfa1079d00f0ba" },
    { 0x010001, 0x80000001u,     0, 0x00, "a6010001000116808000000180428d" },
    { 0x010001, 0x80000001u,     1, 0x00, "a60100010001d05a6002d75c80b230" },
    { 0x010001, 0x80000001u,     2, 0x00, "a60100010001411f10046580804a07" },
    { 0x010001, 0x80000001u,     2, 0x01, "a60100010001411f10046580818ac6" },
    { 0x010001, 0x80000001u,     2, 0x0A, "a60100010001411f100465808a4d87" },
    { 0x010001, 0x80000001u,     8, 0x00, "a60100010001146d033b80e080bdb8" },
    { 0x010001, 0x80000001u,     9, 0x00, "a6010001000128da066caddc00e403" },
    { 0x010001, 0x80000001u,    10, 0x00, "a6010001000151b424ef008c00cf9f" },
    { 0x010001, 0x80000001u,   300, 0x00, "a6010001000125d7cac2cc8400df84" },
    { 0x010001, 0x80000001u,   300, 0x01, "a6010001000125d7cac2cc84011f45" },
    { 0x010001, 0x80000001u,   300, 0x0A, "a6010001000125d7cac2cc840ad804" },
    { 0x010001, 0x80000001u,  4097, 0x00, "a601000100013a10757620cb0047bd" },
    { 0x010001, 0x80000001u, 51443, 0x00, "a601000100010168a1e11128006539" },
    { 0x010001, 0x80000001u, 51444, 0x00, "a6010001000116808000000180428d" },
    { 0x010001, 0x80000001u, 51445, 0x00, "a60100010001d05a6002d75c80b230" },
    { 0x010001, 0x80000001u, 65535, 0x00, "a60100010001c2f5d727db62003934" },
};
#define N_VECTORS (sizeof VECTORS / sizeof VECTORS[0])

/* Un envoi complet, une unite de 400 us par bit : au compteur 0 (montee), puis au compteur 300 (descente).
 * La reference s'arrete 4 unites avant la fin du dernier silence. */
#define REF_CHIPS 2248
static const char BURST_0[] =
    "00000ffffffad2cd2aaacb2ab34aaaab2aaad32aaaacccb4d554ab5534aaaaacaab554d2001ffffff5a59a55559655669555"
    "565555a65555599969aaa956aa69555559556aa9a4003fffffeb4b34aaab2caacd2aaaacaaab4caaaab332d35552ad54d2aa"
    "aab2aad55348007fffffd69669555659559a555559555559a669995956666656599a955565a6a5a65000ffffffb555555555"
    "555555555555555555555555555555555555555555555555554001ffffff6aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    "aaaaaaaaaaaaaaaaaaaa8003fffffed555555555555555555555555555555555555555555555555555555555550007fffffd"
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa00";
static const char BURST_300[] =
    "00000ffffffad2cd2aaacb2ab34aaaab2aab32cb5334cab4accd4d54accd2aab552d4d32001ffffff5a59a55559655669555"
    "5655566596a6699569599a9aa9599a5556aa5a9a64003fffffeb4b34aaab2caacd2aaaacaaaccb2d4cd32ad2b3353552b334"
    "aaad54b534c8007fffffd69669555659559a5555595559965a99a655a5666a6aa56669555aa96a699000ffffffb555555555"
    "555555555555555555555555555555555555555555555555554001ffffff6aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    "aaaaaaaaaaaaaaaaaaaa8003fffffed555555555555555555555555555555555555555555555555555555555550007fffffd"
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa00";

static void to_hex(const uint8_t *d, int n, char *out) { for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", d[i]); }

static void t_frames(void) {
    printf("T1 trames contre %u vecteurs\n", (unsigned)N_VECTORS);
    for (size_t i = 0; i < N_VECTORS; i++) {
        const vector_t *v = &VECTORS[i];
        const bub_remote_t r = { v->source, v->seed };
        uint8_t f[BUB_FRAME_BYTES]; char hex[2 * BUB_FRAME_BYTES + 1];
        bub_frame(&r, v->counter, (bub_cmd_t)v->cmd, f);
        to_hex(f, BUB_FRAME_BYTES, hex);
        CHECK(!strcmp(hex, v->hex), "source %06X compteur %u cmd %02X : %s, attendu %s",
              (unsigned)v->source, v->counter, v->cmd, hex, v->hex);
    }
}

static void t_counter(void) {
    printf("T2 suite des compteurs\n");
    CHECK(bub_next_counter(0) == 2, "apres la presentation (trames 0 et 1), le suivant est 2");
    CHECK(bub_next_counter(2) == 3, "2 -> 3");
    CHECK(bub_next_counter(BUB_COUNTER_PERIOD - 1) == 0, "fin de cycle -> 0");
}

static void t_burst(uint16_t counter, bub_cmd_t cmd, const char *want) {
    printf("T3 envoi complet, compteur %u\n", counter);
    const bub_remote_t r = { VECTORS[0].source, VECTORS[0].seed };
    static uint8_t lv[BUB_MAX_PULSES]; static uint32_t us[BUB_MAX_PULSES];
    const int n = bub_burst(&r, counter, cmd, lv, us, BUB_MAX_PULSES);
    CHECK(n > 0, "le majorant BUB_MAX_PULSES ne suffit pas");
    uint8_t bits[REF_CHIPS / 8] = { 0 };
    int pos = 0;
    for (int i = 0; i < n; i++) {
        CHECK(i == 0 || lv[i] != lv[i - 1], "impulsion %d : niveau non alterne", i);
        CHECK(us[i] % BUB_CHIP_US == 0, "impulsion %d : duree %u", i, (unsigned)us[i]);
        for (uint32_t c = us[i] / BUB_CHIP_US; c > 0; c--, pos++)
            if (lv[i]) {
                CHECK(pos < REF_CHIPS, "porteuse apres la fin de la reference");
                if (pos < REF_CHIPS) bits[pos / 8] |= (uint8_t)(0x80 >> (pos % 8));
            }
    }
    CHECK(pos == BUB_BURST_CHIPS, "%d unites, attendu %d", pos, BUB_BURST_CHIPS);
    char hex[2 * sizeof bits + 1];
    to_hex(bits, sizeof bits, hex);
    CHECK(!strcmp(hex, want), "flux different");
    CHECK(bub_burst(&r, counter, cmd, lv, us, n - 1) == -1, "tampon trop petit accepte");
}

int main(void) {
    t_frames();
    t_counter();
    t_burst(0, BUB_CMD_UP, BURST_0);
    t_burst(300, BUB_CMD_DOWN, BURST_300);
    printf(g_fail ? "ECHEC : %d\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
