/* Banc hote de la couche radio : ce que le CC1101 emet REELLEMENT pour chaque protocole gere.
 *
 * Pour chaque profil de profiles.json (liste engendree, voir gen_profiles.py), on applique a une
 * puce simulee la configuration de sa couche radio par le chemin du firmware (radio_phy_apply), on
 * relit les registres et on verifie modulation, format de paquet, debit, excursion et puissance.
 * Chaque profil est eprouve trois fois : puce sortant de reset, puce venant de l'AUTRE couche radio
 * (un volet io pilote juste apres un volet Profalux, et l'inverse), et apres 50 allers-retours.
 * C'est le deuxieme cas qui compte : un registre que l'autre table regle et que celle-ci oublie
 * reste en place, et la trame part dans un melange des deux.
 *
 * Mutations qui DOIVENT faire echouer ce banc (verifiees le 2026-11-29) :
 *  - retirer {0x08, 0x00} (PKTCTRL0) de IO_REGS : l'io reste en serie asynchrone apres de l'OOK ;
 *  - retirer {0x12, 0x06} (MDMCFG2) de IO_REGS : l'io reste en OOK ;
 *  - mettre IO_PATABLE_TX a 0x00 : emission io a puissance nulle ;
 *  - retirer l'appel bus->write_patable de la branche io de radio_phy_apply : l'io herite du
 *    PATABLE[0] = 0x00 de l'OOK, puissance nulle ;
 *  - retirer CC_FREND0 de CC1101_OOK_REGS : l'OOK garde l'index 0, porteuse jamais modulee. */
#include "cc1101_modem.h"
#include "radio_profile.h"
#include "profiles.gen.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
static void check(const char *name, int ok, const char *detail) {
    if (!ok) { printf("FAIL %s : %s\n", name, detail); fails++; }
    else     printf("ok   %s\n", name);
}

/* Puce simulee : les registres de configuration et la table de puissance, avec la semantique
 * d'ecriture du CC1101 (la table se remplit a partir de l'index 0, le reste est garde). */
static uint8_t s_regs[CC1101_CFG_REG_COUNT];
static uint8_t s_patable[CC1101_PATABLE_SIZE];

static void sim_write_reg(uint8_t addr, uint8_t val) {
    if (addr < CC1101_CFG_REG_COUNT) s_regs[addr] = val;
}
static void sim_write_patable(const uint8_t *levels, size_t n) {
    for (size_t i = 0; i < n && i < CC1101_PATABLE_SIZE; i++) s_patable[i] = levels[i];
}
static const cc1101_bus_t SIM_BUS = { .write_reg = sim_write_reg, .write_patable = sim_write_patable };

/* Valeurs de reset de la fiche technique pour les registres qui decident de la modulation. */
static void sim_reset(void) {
    memset(s_regs, 0, sizeof(s_regs));
    memset(s_patable, 0, sizeof(s_patable));
    s_regs[0x04] = 0xD3; s_regs[0x05] = 0x91;   /* SYNC1, SYNC0 */
    s_regs[CC_PKTCTRL0] = 0x45;
    s_regs[CC_MDMCFG4] = 0x8C; s_regs[CC_MDMCFG3] = 0x22; s_regs[CC_MDMCFG2] = 0x02;
    s_regs[CC_DEVIATN] = 0x47;
    s_regs[CC_FREND0] = 0x10;
    s_patable[0] = 0xC6;
}

static void expect_phy(const char *profile, const char *scenario, radio_phy_t phy) {
    cc1101_modem_t m;
    cc1101_modem_decode(s_regs, s_patable, &m);
    char name[160], line[256];
    snprintf(name, sizeof(name), "%s, %s", profile, scenario);
    cc1101_modem_describe(&m, phy, line, sizeof(line));
    check(name, cc1101_modem_check(&m, phy) == 0, line);
}

int main(void) {
    /* Le decodeur lui-meme, sur des valeurs calculees a la main depuis la fiche technique. */
    sim_reset();
    radio_phy_apply(RADIO_PHY_IO_FSK, &SIM_BUS);
    cc1101_modem_t m;
    cc1101_modem_decode(s_regs, s_patable, &m);
    check("io : debit 38383 bit/s", m.drate_bps == 38383, "debit decode different");
    check("io : excursion 19042 Hz", m.deviation_hz == 19042, "excursion decodee differente");
    check("io : synchro 0x57FD", m.sync_word == 0x57FD, "mot de synchro different");

    /* Le controle sait echouer : une puce en OOK n'est pas conforme a l'io, et inversement. */
    check("une puce en io n'est pas de l'OOK", cc1101_modem_check(&m, RADIO_PHY_OOK_ASYNC) != 0, "accepte a tort");
    sim_reset();
    radio_phy_apply(RADIO_PHY_OOK_ASYNC, &SIM_BUS);
    cc1101_modem_decode(s_regs, s_patable, &m);
    check("une puce en OOK n'est pas de l'io", cc1101_modem_check(&m, RADIO_PHY_IO_FSK) != 0, "accepte a tort");
    s_patable[1] = 0x00;
    cc1101_modem_decode(s_regs, s_patable, &m);
    check("OOK a puissance nulle : refuse", (cc1101_modem_check(&m, RADIO_PHY_OOK_ASYNC) & MODEM_BAD_PA_LEVEL) != 0, "accepte a tort");

    /* Chaque profil gere, dans les trois situations. */
    check("au moins un profil", PROFILE_COUNT > 0, "profiles.gen.h vide");
    int seen[RADIO_PHY_COUNT] = {0};
    for (size_t i = 0; i < PROFILE_COUNT; i++) {
        const profile_row_t *p = &PROFILES[i];
        const int phy = radio_phy_from_modulation(p->modulation);
        char name[160];
        snprintf(name, sizeof(name), "%s : modulation \"%s\" portee par une couche radio", p->name, p->modulation);
        check(name, phy >= 0, "aucune couche radio du boitier ne produit cette modulation");
        if (phy < 0) continue;
        seen[phy]++;

        sim_reset();
        radio_phy_apply((radio_phy_t)phy, &SIM_BUS);
        expect_phy(p->name, "puce sortant de reset", (radio_phy_t)phy);

        for (int other = 0; other < RADIO_PHY_COUNT; other++) {
            if (other == phy) continue;
            sim_reset();
            radio_phy_apply((radio_phy_t)other, &SIM_BUS);
            radio_phy_apply((radio_phy_t)phy, &SIM_BUS);
            char scenario[96];
            snprintf(scenario, sizeof(scenario), "juste apres %s", radio_phy_name((radio_phy_t)other));
            expect_phy(p->name, scenario, (radio_phy_t)phy);

            for (int k = 0; k < 50; k++) {
                radio_phy_apply((radio_phy_t)other, &SIM_BUS);
                radio_phy_apply((radio_phy_t)phy, &SIM_BUS);
            }
            snprintf(scenario, sizeof(scenario), "apres 50 allers-retours avec %s", radio_phy_name((radio_phy_t)other));
            expect_phy(p->name, scenario, (radio_phy_t)phy);
        }

        /* La porteuse relue dans les registres est celle que le firmware y ecrit pour ce profil. */
        const uint32_t word = radio_cc1101_freq_word(p->freq_khz);
        s_regs[CC_FREQ2] = (uint8_t)(word >> 16); s_regs[CC_FREQ1] = (uint8_t)(word >> 8); s_regs[CC_FREQ0] = (uint8_t)word;
        cc1101_modem_t back;
        cc1101_modem_decode(s_regs, s_patable, &back);
        snprintf(name, sizeof(name), "%s : porteuse relue %u kHz", p->name, p->freq_khz);
        check(name, back.freq_khz == p->freq_khz, "la porteuse relue differe de celle ecrite");

        /* La frequence declaree tombe dans la bande que le profil annonce. */
        const int in_868 = !strcmp(p->band, "868"), in_433 = !strcmp(p->band, "433");
        snprintf(name, sizeof(name), "%s : %u kHz dans la bande %s", p->name, p->freq_khz, p->band);
        check(name, (in_868 && radio_freq_in_band(p->freq_khz, 863000, 870000)) ||
                    (in_433 && radio_freq_in_band(p->freq_khz, 433050, 434790)), "frequence hors de la bande annoncee");
    }
    /* Chaque couche radio du boitier sert au moins un profil : sinon elle n'est eprouvee par rien. */
    for (int phy = 0; phy < RADIO_PHY_COUNT; phy++) {
        char name[96];
        snprintf(name, sizeof(name), "couche radio %s : utilisee par un profil", radio_phy_name((radio_phy_t)phy));
        check(name, seen[phy] > 0, "aucun profil ne l'utilise");
    }

    printf("\n%s (%d echec%s)\n", fails ? "ECHEC" : "TOUT EST BON", fails, fails > 1 ? "s" : "");
    return fails ? 1 : 0;
}
