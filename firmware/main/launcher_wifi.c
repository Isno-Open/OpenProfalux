#include "launcher_wifi.h"

#include <string.h>
#include "nvs.h"

#define PASS_MIN 8

bool launcher_wifi_adopt(char *ssid, char *pass)
{
    if (ssid == NULL || pass == NULL || ssid[0] != '\0') {
        return false;   /* le boitier a son reseau : il prime */
    }

    char s[WIFI_SSID_BUF] = "", p[WIFI_PASS_BUF] = "";
    nvs_handle_t src;
    if (nvs_open(LAUNCHER_WIFI_NS, NVS_READONLY, &src) != ESP_OK) {
        return false;   /* pas de launcher sur cette carte */
    }
    size_t ls = sizeof s, lp = sizeof p;
    /* Une valeur plus longue que le tampon rend une erreur : refusee, jamais tronquee. */
    bool ok = nvs_get_str(src, LAUNCHER_WIFI_KEY_SSID, s, &ls) == ESP_OK && s[0] != '\0';
    if (ok && nvs_get_str(src, LAUNCHER_WIFI_KEY_PASS, p, &lp) != ESP_OK) {
        ok = false;     /* clef absente ou hors bornes : le depot est incomplet */
    }
    nvs_close(src);
    size_t plen = strlen(p);
    if (!ok || (plen != 0 && plen < PASS_MIN)) {
        return false;
    }

    /* Range dans le reglage du boitier AVANT de l'annoncer : sinon le reseau serait
     * utilise ce demarrage-ci, puis redemande au suivant si le depot a disparu. */
    nvs_handle_t dst;
    if (nvs_open(CFG_NS, NVS_READWRITE, &dst) != ESP_OK) {
        return false;
    }
    /* La clef AVANT le nom : le nom sert de marqueur « le boitier a son reseau ». Deux ecritures
     * NVS ne sont pas atomiques entre elles ; si la seconde echoue ou si le courant tombe entre
     * les deux, il ne reste qu'une clef sans nom, donc un boitier toujours sans reseau, qui
     * reprendra le depot au demarrage suivant. Dans l'autre ordre il resterait un nom sans sa
     * clef, et la reprise serait refusee pour toujours. */
    esp_err_t err = nvs_set_str(dst, CFG_KEY_WIFI_PASS, p);
    if (err == ESP_OK) err = nvs_set_str(dst, CFG_KEY_WIFI_SSID, s);
    if (err == ESP_OK) err = nvs_commit(dst);
    nvs_close(dst);
    if (err != ESP_OK) {
        return false;
    }

    memcpy(ssid, s, sizeof s);
    memcpy(pass, p, sizeof p);
    return true;
}
