/* io_store : voir io_store.h. Identites io de la carte (une par source), persistees en NVS. */
#include "io_store.h"
#include <string.h>
#include <stdio.h>
#include "nvs.h"

#define NS "iohc"

/* Cle NVS propre a une source : "k<6 hexa>" pour la cle, "r<6 hexa>" pour le compteur.
 * 7 caracteres, bien sous la limite NVS de 15. */
static void key_name(const uint8_t src[3], char prefix, char out[8]) {
    snprintf(out, 8, "%c%02X%02X%02X", prefix, src[0], src[1], src[2]);
}

bool io_store_get_key(const uint8_t src[3], uint8_t key[16]) {
    if (!src || !key) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    char nk[8]; key_name(src, 'k', nk);
    size_t n = 16;
    bool ok = nvs_get_blob(h, nk, key, &n) == ESP_OK && n == 16;
    nvs_close(h);
    return ok;
}

/* Reserve avant TX : une erreur NVS interdit l'emission, jamais de retour a zero. */
bool io_store_next_rolling(const uint8_t src[3], uint16_t *out) {
    if (!src || !out) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    char nr[8]; key_name(src, 'r', nr);
    uint32_t roll;
    esp_err_t e = nvs_get_u32(h, nr, &roll);
    if (e == ESP_OK && roll > UINT16_MAX) e = ESP_ERR_INVALID_STATE;
    if (e == ESP_OK) e = nvs_set_u32(h, nr, roll + 1);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) return false;
    *out = (uint16_t)roll;
    return true;
}

static bool profile_valid(const io_profile_t *p) {
    for (int a = 0; a < IO_ACTION_COUNT; a++)
        if (p->payload_len[a] < IO_PAYLOAD_MIN || p->payload_len[a] > IO_PAYLOAD_SEND_MAX) return false;
    return true;
}

/* rolling = prochain compteur emis ; -1 conserve l'existant, ou initialise a IO_ENROLL_INITIAL_ROLLING. */
bool io_store_set(const uint8_t src[3], const uint8_t key[16],
                  const io_profile_t *p, int rolling) {
    if (!src || !key || !p || rolling < -1 || rolling > UINT16_MAX) return false;
    if (!profile_valid(p)) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    char nk[8], nr[8], np[8];
    key_name(src, 'k', nk); key_name(src, 'r', nr); key_name(src, 'p', np);
    uint32_t roll = IO_ENROLL_INITIAL_ROLLING;
    esp_err_t e = nvs_get_u32(h, nr, &roll);
    bool found = e == ESP_OK;
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (rolling >= 0) {
        /* Une adoption ne peut pas reculer un compteur deja reserve localement. */
        if (e == ESP_OK && found && (uint32_t)rolling < roll) e = ESP_ERR_INVALID_STATE;
        roll = (uint32_t)rolling;
    }
    if (e == ESP_OK) e = nvs_set_blob(h, nk, key, 16);
    if (e == ESP_OK) e = nvs_set_blob(h, np, p, sizeof *p);
    if (e == ESP_OK) e = nvs_set_u32(h, nr, roll);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

bool io_store_get_profile(const uint8_t src[3], io_profile_t *p) {
    if (!src || !p) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    char np[8]; key_name(src, 'p', np);
    size_t n = sizeof *p;
    bool ok = nvs_get_blob(h, np, p, &n) == ESP_OK && n == sizeof *p;
    nvs_close(h);
    return ok;
}

bool io_store_set_profile(const uint8_t src[3], const io_profile_t *p) {
    uint8_t key[16];
    if (!src || !p || !profile_valid(p) || !io_store_get_key(src, key)) return false;
    memset(key, 0, sizeof key);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    char np[8]; key_name(src, 'p', np);
    esp_err_t e = nvs_set_blob(h, np, p, sizeof *p);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

static bool read_rolling(const uint8_t src[3], uint32_t *roll) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    char nr[8]; key_name(src, 'r', nr);
    bool ok = nvs_get_u32(h, nr, roll) == ESP_OK;
    nvs_close(h);
    return ok;
}

bool io_store_export(const uint8_t src[3], io_identity_t *out) {
    if (!src || !out) return false;
    memset(out, 0, sizeof *out);
    memcpy(out->src, src, 3);
    if (io_store_get_key(src, out->key) && io_store_get_profile(src, &out->profile) && profile_valid(&out->profile)
        && read_rolling(src, &out->rolling) && out->rolling <= UINT16_MAX) return true;
    memset(out, 0, sizeof *out);
    return false;
}

uint32_t io_store_restored_rolling(const uint8_t src[3], uint32_t saved) {
    uint32_t here = 0, next = saved + IO_RESTORE_ROLLING_JUMP;
    if (next > UINT16_MAX) next = UINT16_MAX;
    return src && read_rolling(src, &here) && here > next ? here : next;
}

bool io_store_replace(const io_identity_t *ids, int n) {
    if (n < 0 || (n > 0 && !ids) || io_store_erase_all() < 0) return false;
    for (int i = 0; i < n; i++)
        if (ids[i].rolling > UINT16_MAX || !io_store_set(ids[i].src, ids[i].key, &ids[i].profile, (int)ids[i].rolling)) return false;
    return true;
}

bool io_store_erase(const uint8_t src[3]) {
    if (!src) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    static const char PREFIXES[] = { 'k', 'p', 'r' };
    esp_err_t e = ESP_OK;
    for (size_t i = 0; i < sizeof PREFIXES && e == ESP_OK; i++) {
        char name[8]; key_name(src, PREFIXES[i], name);
        e = nvs_erase_key(h, name);
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    }
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

/* Purge explicite des identites, profils et compteurs io. */
int io_store_erase_all(void) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return -1;
    size_t used = 0;
    nvs_get_used_entry_count(h, &used);   /* avant purge, pour le compte rendu */
    esp_err_t e = nvs_erase_all(h);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK ? (int)used : -1;
}
