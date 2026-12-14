/* Banc hote de l'entite « update » de Home Assistant (ha_update.c). Pur, un simple gcc suffit,
 * rend 1 au premier echec. Issu du signalement du 2026-12-02 : le bouton « Installer » de HA ne
 * montrait rien pendant le telechargement, et un clic avant la premiere verification GitHub
 * etait ignore en silence.
 *
 * Mutations verifiees :
 *  - in_progress toujours "false" dans ha_update_state_json -> T2 echoue ;
 *  - ha_update_should_publish rend toujours false -> T4 echoue ;
 *  - ha_install_decide rend HA_INSTALL_NOW sans adresse connue -> T6 echoue. */
#include "ha_update.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(name, cond) do { if (cond) printf("ok   %s\n", name); \
                               else { printf("FAIL %s\n", name); fails++; } } while (0)

static int has(const char *s, const char *sub) { return strstr(s, sub) != NULL; }

int main(void) {
    char b[320];

    /* T1 : hors installation, HA lit « pas en cours » et un pourcentage nul (null). */
    ha_update_state_t idle = { "0.2.18", "0.2.19", HA_UPDATE_IDLE };
    CHECK("T1 longueur",       ha_update_state_json(b, sizeof(b), &idle) > 0);
    CHECK("T1 versions",       has(b, "\"installed_version\":\"0.2.18\"") && has(b, "\"latest_version\":\"0.2.19\""));
    CHECK("T1 pas en cours",   has(b, "\"in_progress\":false") && has(b, "\"update_percentage\":null"));

    /* T2 : pendant l'installation, la barre de HA a de quoi avancer. */
    ha_update_state_t busy = { "0.2.18", "0.2.19", 35 };
    ha_update_state_json(b, sizeof(b), &busy);
    CHECK("T2 en cours",       has(b, "\"in_progress\":true") && has(b, "\"update_percentage\":35"));

    /* T3 : sans version connue, aucune mise a jour n'est signalee ; tampon trop court refuse. */
    ha_update_state_t unk = { "0.2.18", "", HA_UPDATE_IDLE };
    ha_update_state_json(b, sizeof(b), &unk);
    CHECK("T3 latest = installee", has(b, "\"latest_version\":\"0.2.18\""));
    CHECK("T3 tampon court",   ha_update_state_json(b, 40, &idle) == -1);

    /* T4 : pas de publication par morceau, mais debut, pas franchi et fin. */
    CHECK("T4 debut",          ha_update_should_publish(HA_UPDATE_IDLE, 0));
    CHECK("T4 sous le pas",    !ha_update_should_publish(10, 10 + HA_UPDATE_STEP_PCT - 1));
    CHECK("T4 pas franchi",    ha_update_should_publish(10, 10 + HA_UPDATE_STEP_PCT));
    CHECK("T4 fin",            ha_update_should_publish(98, HA_UPDATE_PCT_MAX));
    CHECK("T4 fin une fois",   !ha_update_should_publish(HA_UPDATE_PCT_MAX, HA_UPDATE_PCT_MAX));
    int pub = 0, last = HA_UPDATE_IDLE;
    for (uint32_t w = 0; w <= 1317792; w += 4096) {   /* une image ATOM, par morceaux de 4 Ko */
        int p = ha_update_percent(w, 1317792);
        if (ha_update_should_publish(last, p)) { last = p; pub++; }
    }
    if (ha_update_should_publish(last, ha_update_percent(1317792, 1317792))) pub++;
    CHECK("T4 ~21 messages pour ~320 morceaux", pub >= 20 && pub <= 22);

    /* T5 : pourcentage borne, taille inconnue = 0. */
    CHECK("T5 taille inconnue", ha_update_percent(1000, 0) == 0);
    CHECK("T5 moitie",         ha_update_percent(500, 1000) == 50);
    CHECK("T5 borne",          ha_update_percent(2000, 1000) == HA_UPDATE_PCT_MAX);

    /* T6 : decision sur « Installer ». */
    const char *url = "https://github.com/Isno-Open/OpenProfalux/releases/download/v0.2.19/x-ota.bin";
    CHECK("T6 installer",      ha_install_decide("0.2.18", "0.2.19", url, false) == HA_INSTALL_NOW);
    CHECK("T6 pas verifie",    ha_install_decide("0.2.18", "", "", false) == HA_INSTALL_AFTER_CHECK);
    CHECK("T6 sans adresse",   ha_install_decide("0.2.18", "0.2.19", "", false) == HA_INSTALL_AFTER_CHECK);
    CHECK("T6 a jour",         ha_install_decide("0.2.19", "0.2.19", url, false) == HA_INSTALL_UP_TO_DATE);
    CHECK("T6 occupe",         ha_install_decide("0.2.18", "0.2.19", url, true) == HA_INSTALL_BUSY);

    printf(fails ? "%d echec(s)\n" : "tout passe\n", fails);
    return fails ? 1 : 0;
}
