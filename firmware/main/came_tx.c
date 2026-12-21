/* came_tx : voir came_tx.h. Encodeur CAME TOP-432 propre (E6), separe du rejeu brut. */
#include "came_tx.h"
#include "radio.h"
#include "esp_log.h"

static const char *TAG = "came_tx";

int came_tx_emit(uint16_t code12, int repeats) {
    uint8_t  lv[2 * (1 + CAME_TX_CODE_BITS)];
    uint32_t us[2 * (1 + CAME_TX_CODE_BITS)];
    int n = came_tx_build_frame(code12, lv, us, (int)(sizeof lv / sizeof lv[0]));
    if (n < 2) return -1;
    if (repeats < 1) repeats = 1;
    int r = 0;
    for (int k = 0; k < repeats && r == 0; k++)
        r = radio_tx_ook_pulses(CAME_TX_FREQ_KHZ, lv, us, n);
    ESP_LOGW(TAG, "CAME TX code=0x%03X : %d cellules, %d trames a %u kHz, rc=%d",
             code12 & 0xFFF, n, repeats, (unsigned)CAME_TX_FREQ_KHZ, r);
    return r;
}
