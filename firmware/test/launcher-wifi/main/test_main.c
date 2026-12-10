/* Banc de test de la reprise du WiFi depose par le launcher ISNO (launcher_wifi.c),
 * sur la VRAIE bibliotheque NVS d'ESP-IDF (cible linux), partition emulee.
 *
 * Le launcher est joue par `deposit()`, qui ecrit ce que son contrat decrit. Chaque
 * cas repart d'une NVS vide. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "launcher_wifi.h"

static int s_fail, s_count;
#define CHECK(cond, what) do { s_count++; if (!(cond)) { s_fail++; printf("ECHEC %s (ligne %d)\n", what, __LINE__); } } while (0)

static void fresh(void)
{
    nvs_flash_deinit();
    nvs_flash_erase();
    nvs_flash_init();
}

static void put(const char *ns, const char *key, const char *value)
{
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) { s_fail++; return; }
    nvs_set_str(h, key, value);
    nvs_commit(h);
    nvs_close(h);
}

/* Ce que le launcher depose avant de lancer le firmware. */
static void deposit(const char *ssid, const char *pass)
{
    if (ssid) put(LAUNCHER_WIFI_NS, LAUNCHER_WIFI_KEY_SSID, ssid);
    if (pass) put(LAUNCHER_WIFI_NS, LAUNCHER_WIFI_KEY_PASS, pass);
}

/* Ce que le boitier a en reglage, relu comme main.c le relit. Vide si absent. */
static void stored(char *ssid, char *pass)
{
    ssid[0] = pass[0] = '\0';
    nvs_handle_t h;
    if (nvs_open(CFG_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t sz = WIFI_SSID_BUF; nvs_get_str(h, CFG_KEY_WIFI_SSID, ssid, &sz);
    sz = WIFI_PASS_BUF;        nvs_get_str(h, CFG_KEY_WIFI_PASS, pass, &sz);
    nvs_close(h);
}

int main(void)
{
    char ssid[WIFI_SSID_BUF], pass[WIFI_PASS_BUF], s2[WIFI_SSID_BUF], p2[WIFI_PASS_BUF];
    char s32[33], s33[34], p64[65], p65[66];
    memset(s32, 'a', 32); s32[32] = '\0';
    memset(s33, 'a', 33); s33[33] = '\0';
    memset(p64, 'c', 64); p64[64] = '\0';
    memset(p65, 'd', 65); p65[65] = '\0';

    /* T1 : carte sans launcher, boitier neuf. Rien a reprendre, rien n'est ecrit. */
    fresh(); ssid[0] = pass[0] = '\0';
    CHECK(!launcher_wifi_adopt(ssid, pass), "T1 sans depot : rien repris");
    stored(s2, p2);
    CHECK(ssid[0] == '\0' && s2[0] == '\0', "T1 sans depot : rien ecrit");

    /* T2 : le launcher a depose un reseau, le boitier n'en a pas. Repris ET range. */
    fresh(); deposit("Maison", "motdepasse"); ssid[0] = pass[0] = '\0';
    CHECK(launcher_wifi_adopt(ssid, pass), "T2 depot repris");
    CHECK(strcmp(ssid, "Maison") == 0 && strcmp(pass, "motdepasse") == 0, "T2 valeurs rendues");
    stored(s2, p2);
    CHECK(strcmp(s2, "Maison") == 0 && strcmp(p2, "motdepasse") == 0, "T2 range dans le reglage du boitier");

    /* T3 : le boitier a deja son reseau. Il prime, le depot n'est pas regarde. */
    fresh(); deposit("Maison", "motdepasse"); put(CFG_NS, CFG_KEY_WIFI_SSID, "Atelier"); put(CFG_NS, CFG_KEY_WIFI_PASS, "autreclef");
    strcpy(ssid, "Atelier"); strcpy(pass, "autreclef");
    CHECK(!launcher_wifi_adopt(ssid, pass), "T3 le reglage du boitier prime");
    stored(s2, p2);
    CHECK(strcmp(ssid, "Atelier") == 0 && strcmp(s2, "Atelier") == 0 && strcmp(p2, "autreclef") == 0, "T3 rien n'est ecrase");

    /* T4 : le depot a disparu (un autre firmware a efface, ou launcher retire) apres une
     * reprise. Le boitier garde son reseau : il l'a range a T2. */
    fresh(); deposit("Maison", "motdepasse"); ssid[0] = pass[0] = '\0';
    launcher_wifi_adopt(ssid, pass);
    nvs_handle_t h; nvs_open(LAUNCHER_WIFI_NS, NVS_READWRITE, &h); nvs_erase_all(h); nvs_commit(h); nvs_close(h);
    stored(s2, p2);
    CHECK(strcmp(s2, "Maison") == 0, "T4 le reseau repris survit a la disparition du depot");

    /* T5 : reseau ouvert (clef vide) : repris. */
    fresh(); deposit("Ouvert", ""); ssid[0] = pass[0] = '\0';
    CHECK(launcher_wifi_adopt(ssid, pass) && strcmp(ssid, "Ouvert") == 0 && pass[0] == '\0', "T5 reseau ouvert repris");

    /* T6 : bornes hautes, 32 et 64 caracteres : reprises entieres, pas tronquees. */
    fresh(); deposit(s32, p64); ssid[0] = pass[0] = '\0';
    CHECK(launcher_wifi_adopt(ssid, pass), "T6 bornes hautes reprises");
    stored(s2, p2);
    CHECK(strcmp(s2, s32) == 0 && strcmp(p2, p64) == 0, "T6 32 et 64 caracteres entiers");

    /* T7 : hors bornes ou incomplet : refuse en entier, rien n'est ecrit. */
    fresh(); deposit(s33, "motdepasse"); ssid[0] = pass[0] = '\0';
    CHECK(!launcher_wifi_adopt(ssid, pass), "T7 SSID de 33 caracteres refuse");
    fresh(); deposit("Maison", p65); ssid[0] = pass[0] = '\0';
    CHECK(!launcher_wifi_adopt(ssid, pass), "T7 clef de 65 caracteres refusee");
    fresh(); deposit("Maison", "1234567"); ssid[0] = pass[0] = '\0';
    CHECK(!launcher_wifi_adopt(ssid, pass), "T7 clef de 7 caracteres refusee");
    fresh(); deposit("Maison", NULL); ssid[0] = pass[0] = '\0';
    CHECK(!launcher_wifi_adopt(ssid, pass), "T7 depot sans clef refuse");
    fresh(); deposit("", "motdepasse"); ssid[0] = pass[0] = '\0';
    CHECK(!launcher_wifi_adopt(ssid, pass), "T7 SSID vide refuse");
    stored(s2, p2);
    CHECK(ssid[0] == '\0' && s2[0] == '\0', "T7 rien n'est ecrit apres un refus");

    /* T8 : reprise interrompue apres la premiere ecriture (courant coupe, NVS pleine). Il ne
     * reste que la clef, sans nom : le boitier est toujours sans reseau, et reprend le depot au
     * demarrage suivant. Un nom reste seul bloquerait la reprise pour toujours. */
    fresh(); deposit("Maison", "motdepasse"); put(CFG_NS, CFG_KEY_WIFI_PASS, "motdepasse");
    stored(s2, p2);
    CHECK(s2[0] == '\0', "T8 etat interrompu : pas de nom, le boitier se sait sans reseau");
    ssid[0] = pass[0] = '\0';
    CHECK(launcher_wifi_adopt(ssid, pass) && strcmp(ssid, "Maison") == 0, "T8 la reprise interrompue se refait");

    printf("%d controle(s), %d echec(s)\n", s_count, s_fail);
    return s_fail == 0 ? 0 : 1;
}
