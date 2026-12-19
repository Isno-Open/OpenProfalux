/* Modulations d'une copie : noms et registres (voir modulation.h). */
#include "modulation.h"
#include <string.h>

static const char *const NAME[] = { MODULATION_NAMES };
_Static_assert(sizeof NAME / sizeof NAME[0] == MOD_COUNT, "MODULATION_NAMES : un nom par modulation");
static const char *const WITH_DEVIATION[] = { MODULATION_WITH_DEVIATION };
/* MOD_FORMAT de MDMCFG2, dans l'ordre de modulation_t (fiche CC1101, table du registre 0x12). */
static const uint8_t MOD_FORMAT[] = { 3, 0, 1 };
_Static_assert(sizeof MOD_FORMAT / sizeof MOD_FORMAT[0] == MOD_COUNT, "MOD_FORMAT : un code par modulation");

int modulation_of(const char *name) {
    for (int m = 0; name && m < MOD_COUNT; m++) if (!strcmp(name, NAME[m])) return m;
    return -1;
}
const char *modulation_name(modulation_t m) { return (unsigned)m < MOD_COUNT ? NAME[m] : NULL; }
bool modulation_has_deviation(modulation_t m) {
    for (size_t i = 0; i < sizeof WITH_DEVIATION / sizeof WITH_DEVIATION[0]; i++)
        if (modulation_name(m) && !strcmp(modulation_name(m), WITH_DEVIATION[i])) return true;
    return false;
}
uint8_t modulation_mod_format(modulation_t m) { return (unsigned)m < MOD_COUNT ? MOD_FORMAT[m] : MOD_FORMAT[MOD_OOK]; }
uint8_t modulation_deviatn(uint32_t deviation_khz, uint32_t xosc_khz) {
    const double target = (double)deviation_khz * 1000.0;
    double best = -1;
    uint8_t reg = 0;
    for (int e = 0; e < 8; e++) for (int m = 0; m < 8; m++) {
        const double dev = (double)xosc_khz * 1000.0 / 131072.0 * (8 + m) * (double)(1u << e);
        const double gap = dev > target ? dev - target : target - dev;
        if (best < 0 || gap < best) { best = gap; reg = (uint8_t)((e << 4) | m); }
    }
    return reg;
}
