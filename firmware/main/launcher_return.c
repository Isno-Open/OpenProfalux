/* Le retour au launcher par un appui long. Voir launcher_return.h. */
#include "launcher_return.h"

#include "hardware_config.h"   /* board_pins.h : BTN_PIN, engendre depuis `ui.button` */

#if BTN_PIN >= 0

#include "button_hold.h"
#include "status_led_target.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "launcher";

static const esp_partition_t *boot_note(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                    (esp_partition_subtype_t)LAUNCHER_BOOT_NOTE_SUBTYPE, NULL);
}

/* Efface la note : illisible, elle vaut NONE, et le chargeur demarre le launcher. */
static void return_now(const esp_partition_t *note)
{
    esp_err_t err = esp_partition_erase_range(note, 0, note->size);
    if (err != ESP_OK) {
        /* Note intacte : redemarrer relancerait OpenProfalux, le geste n'aurait servi a rien. */
        ESP_LOGE(TAG, "note du launcher non effacee (%s) : on reste", esp_err_to_name(err));
        status_led_set_return_hold(false);
        return;
    }
    ESP_LOGW(TAG, "appui long : retour au launcher ISNO");
    vTaskDelay(pdMS_TO_TICKS(100));   /* le journal part sur la liaison serie */
    esp_restart();
}

static void button_task(void *arg)
{
    const esp_partition_t *note = arg;
    button_hold_t hold;
    button_hold_init(&hold);
    for (;;) {
        bool low = gpio_get_level((gpio_num_t)BTN_PIN) == BUTTON_PRESSED_LEVEL;
        button_hold_state_t st = button_hold_step(&hold, low, (uint32_t)(esp_timer_get_time() / 1000));
        status_led_set_return_hold(st == BUTTON_HOLD_HOLDING);
        if (st == BUTTON_HOLD_RETURN) {
            return_now(note);
        }
        vTaskDelay(pdMS_TO_TICKS(BUTTON_HOLD_SAMPLE_MS));
    }
}

void launcher_return_start(void)
{
    const esp_partition_t *note = boot_note();
    if (note == NULL) {
        ESP_LOGI(TAG, "pas de partition lchr_boot : pas de launcher, le bouton ne fait rien");
        return;
    }
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BTN_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,   /* appuye, le bouton tire a la masse */
    };
    if (gpio_config(&io) != ESP_OK) {
        ESP_LOGE(TAG, "broche du bouton %d refusee : pas de retour au launcher par le bouton", BTN_PIN);
        return;
    }
    if (xTaskCreate(button_task, "lchr_button", 2560, (void *)note, 3, NULL) != pdPASS) {
        ESP_LOGE(TAG, "tache du bouton non creee");
        return;
    }
    ESP_LOGI(TAG, "bouton GPIO%d : %u s d'appui ramenent au launcher", BTN_PIN,
             (unsigned)(BUTTON_HOLD_RETURN_MS / 1000));
}

#else /* pas de bouton declare : rien a ecouter */

void launcher_return_start(void) {}

#endif
