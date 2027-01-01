/* bubendorff_tx : emission radio Bubendorff (voir bubendorff_tx.h). */
#include "bubendorff_tx.h"
#include <stdlib.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pfx_enrol.h"   /* PFX_BTN_* */
#include "radio.h"

static const char *TAG = "bubendorff_tx";

bub_cmd_t bub_tx_cmd_from_button(uint8_t pfx_btn) {
    switch (pfx_btn) {
    case PFX_BTN_UP:   return BUB_CMD_UP;
    case PFX_BTN_DOWN: return BUB_CMD_DOWN;
    default:           return BUB_CMD_STOP;
    }
}

int bub_tx_emit(const bub_remote_t *r, uint16_t counter, bub_cmd_t cmd, uint32_t freq_khz) {
    /* Une dizaine de kilo-octets, le temps de l'emission : sur le tas, pour ne rien prendre le reste du temps. */
    uint8_t  *levels = malloc(BUB_MAX_PULSES * sizeof *levels);
    uint32_t *us     = malloc(BUB_MAX_PULSES * sizeof *us);
    int rc = -1;
    if (!levels || !us) {
        ESP_LOGE(TAG, "TX annule : pas assez de memoire");
    } else {
        const int n = bub_burst(r, counter, cmd, levels, us, BUB_MAX_PULSES);
        for (int i = 0; i < BUB_TX_BURSTS && n > 0; i++) {
            if (radio_tx_ook_pulses(freq_khz ? freq_khz : BUB_FREQ_KHZ, levels, us, n) == 0) rc = 0;
            else ESP_LOGE(TAG, "envoi %d sur %d non parti", i + 1, BUB_TX_BURSTS);
            /* L'emission occupe le processeur pendant 0,9 s : on le rend entre deux envois, sans quoi une
             * centrale de plusieurs volets affamerait la tache de fond jusqu'au chien de garde. */
            vTaskDelay(1);
        }
    }
    free(levels);
    free(us);
    return rc;
}
