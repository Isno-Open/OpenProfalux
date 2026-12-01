/* Les modulations qu'une COPIE sait capter puis rejouer (docs/PROFILES.md, section 3) : celles que le CC1101 demodule
 * en sortie brute, sur GDO0 (mode asynchrone), c'est-a-dire OOK/ASK, 2-FSK et GFSK. Le 4-FSK et le MSK ne passent
 * qu'en mode paquet : ils releveront d'un encodeur natif, qui fixe sa modulation lui-meme.
 *
 * Un protocole natif (encodeur dans le firmware) impose sa modulation ; un protocole de rejeu laisse le profil la
 * choisir. La liste des noms ci-dessous est leur seule definition : le lecteur du catalogue la lit, et le generateur de
 * l'interface (ui/scripts/gen-catalog.ts) la relit ici pour la confronter au schema.
 *
 * Unite PURE (aucun registre ecrit ici) : le banc firmware/test/catalog la compile telle quelle. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { MOD_OOK, MOD_2FSK, MOD_GFSK, MOD_COUNT } modulation_t;
#define MODULATION_NAMES "OOK", "2-FSK", "GFSK"
/* Celles qui decalent la frequence : leur profil declare une deviation. */
#define MODULATION_WITH_DEVIATION "2-FSK", "GFSK"
/* La deviation que le registre DEVIATN sait poser (fiche CC1101, quartz 26 MHz : de 1,587 a 380,859 kHz). */
#define MODULATION_DEVIATION_MIN_KHZ 2
#define MODULATION_DEVIATION_MAX_KHZ 380

/* Ce qu'une capture ou un rejeu pose sur la radio. deviation_khz vaut 0 en OOK. */
typedef struct { modulation_t mod; uint16_t deviation_khz; } modem_t;
#define MODEM_OOK ((modem_t){ MOD_OOK, 0 })

/* La modulation d'un nom (« OOK », « 2-FSK »...), -1 si inconnu. */
int modulation_of(const char *name);
/* Le nom d'une modulation, NULL hors borne. */
const char *modulation_name(modulation_t m);
/* Vrai si cette modulation declare une deviation. */
bool modulation_has_deviation(modulation_t m);
/* Le champ MOD_FORMAT de MDMCFG2 (bits 6..4) : 0 = 2-FSK, 1 = GFSK, 3 = ASK/OOK. */
uint8_t modulation_mod_format(modulation_t m);
/* Le registre DEVIATN le plus proche de deviation_khz : DEVIATION_E (bits 6..4), DEVIATION_M (bits 2..0).
 * deviation = f_xosc / 2^17 * (8 + M) * 2^E ; xosc_khz est le quartz declare (CC1101_XOSC_KHZ). */
uint8_t modulation_deviatn(uint32_t deviation_khz, uint32_t xosc_khz);
