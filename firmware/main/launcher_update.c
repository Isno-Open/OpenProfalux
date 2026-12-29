#include "launcher_update.h"

#include "esp_partition.h"
#include "nvs.h"

static const esp_partition_t *note_partition(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)LAUNCHER_NOTE_SUBTYPE, NULL);
}

bool launcher_update_offered(void)
{
    nvs_handle_t h;
    uint8_t can = 0;
    if (note_partition() == NULL || nvs_open(LAUNCHER_UPDATE_NS, NVS_READONLY, &h) != ESP_OK) return false;
    const bool ok = nvs_get_u8(h, LAUNCHER_UPDATE_KEY_CAN, &can) == ESP_OK && can >= LAUNCHER_UPDATE_CONTRACT;
    nvs_close(h);
    return ok;
}

esp_err_t launcher_update_request(const char *slug)
{
    const esp_partition_t *note = note_partition();
    if (note == NULL || !launcher_update_offered()) return ESP_ERR_NOT_SUPPORTED;
    nvs_handle_t h;
    esp_err_t err = nvs_open(LAUNCHER_UPDATE_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, LAUNCHER_UPDATE_KEY_TRY, 0);   /* un compte laisse par une demande precedente la refuserait */
    if (err == ESP_OK) err = nvs_set_str(h, LAUNCHER_UPDATE_KEY_SLUG, slug);
    if (err == ESP_OK) err = nvs_commit(h);
    /* La note EN DERNIER : effacee sans demande, la carte resterait sur la page du launcher sans rien dire. */
    if (err == ESP_OK) err = esp_partition_erase_range(note, 0, note->erase_size);
    if (err != ESP_OK) {
        nvs_erase_key(h, LAUNCHER_UPDATE_KEY_SLUG);
        nvs_commit(h);
    }
    nvs_close(h);
    return err;
}
