/* Le retour au launcher par un appui long. Voir launcher_return.h. */
#include "launcher_return.h"

#include "hardware_config.h"   /* board_pins.h : BTN_PIN, engendre depuis `ui.button` */

#include "esp_log.h"
#include "esp_partition.h"

static const char *TAG = "launcher";

/* La note du launcher, trouvee par son sous-type, jamais par une adresse. NULL sans launcher, et
 * toujours NULL sur une carte qui ne se declare pas ISNO. */
static const esp_partition_t *boot_note(void)
{
#if BOARD_IS_ISNO
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                    (esp_partition_subtype_t)LAUNCHER_BOOT_NOTE_SUBTYPE, NULL);
#else
    return NULL;
#endif
}

bool launcher_return_available(void)
{
    return boot_note() != NULL;
}

bool launcher_return_erase(void)
{
    const esp_partition_t *note = boot_note();
    if (note == NULL) {
        ESP_LOGW(TAG, "pas de launcher sur cette carte : rien a effacer");
        return false;
    }
    esp_err_t err = esp_partition_erase_range(note, 0, note->size);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "note du launcher non effacee (%s) : on reste", esp_err_to_name(err));
        return false;
    }
    ESP_LOGW(TAG, "note du launcher effacee : le prochain demarrage lance le launcher ISNO");
    return true;
}

#if BTN_PIN >= 0

#include "button_hold.h"
#include "status_led_target.h"

#include "driver/gpio.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* La LED pour chaque moment du geste. */
static status_led_return_t led_for(button_hold_state_t st)
{
    switch (st) {
    case BUTTON_HOLD_HOLDING:      return STATUS_RETURN_HOLDING;
    case BUTTON_HOLD_RETURN:
    case BUTTON_HOLD_WAIT_RELEASE:
    case BUTTON_HOLD_STUCK:
    case BUTTON_HOLD_RESTART:      return STATUS_RETURN_ACCEPTED;
    case BUTTON_HOLD_IDLE:
    default:                       return STATUS_RETURN_NONE;
    }
}

static void button_task(void *arg)
{
    (void)arg;
    button_hold_t hold;
    button_hold_init(&hold);
    for (;;) {
        bool low = gpio_get_level((gpio_num_t)BTN_PIN) == BUTTON_PRESSED_LEVEL;
        button_hold_state_t st = button_hold_step(&hold, low, (uint32_t)(esp_timer_get_time() / 1000));
        status_led_set_return(led_for(st));
        if (st == BUTTON_HOLD_RETURN && !launcher_return_erase()) {
            button_hold_abort(&hold);
            status_led_set_return(STATUS_RETURN_NONE);
        } else if (st == BUTTON_HOLD_RETURN) {
            ESP_LOGW(TAG, "appui long : note effacee, relacher le bouton pour revenir au launcher ISNO");
        } else if (st == BUTTON_HOLD_STUCK) {
            ESP_LOGE(TAG, "bouton toujours tenu %u s apres l'effacement : bloque ? On redemarrera au relachement "
                          "(doigt pose, la carte partirait en mode telechargement)",
                     (unsigned)(BUTTON_HOLD_STUCK_MS / 1000));
        } else if (st == BUTTON_HOLD_RESTART) {
            /* Seul chemin vers le redemarrage : la decision a vu la broche relachee, stable. */
            ESP_LOGW(TAG, "bouton relache : retour au launcher ISNO");
            esp_restart();
        }
        vTaskDelay(pdMS_TO_TICKS(BUTTON_HOLD_SAMPLE_MS));
    }
}

void launcher_return_start(void)
{
    if (!launcher_return_available()) {
        ESP_LOGI(TAG, "pas de carte ISNO avec launcher (lchr_boot) : le bouton ne fait rien");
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
    if (xTaskCreate(button_task, "lchr_button", 2560, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE(TAG, "tache du bouton non creee");
        return;
    }
    ESP_LOGI(TAG, "bouton GPIO%d : %u s d'appui ramenent au launcher", BTN_PIN,
             (unsigned)(BUTTON_HOLD_RETURN_MS / 1000));
}

#else /* pas de bouton declare : rien a ecouter */

void launcher_return_start(void) {}

#endif
