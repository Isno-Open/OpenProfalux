/* La LED d'etat sur la puce. Voir status_led_target.h.
 *
 * Modele : le pilote du launcher ISNO (isno-launcher, isno_board/status_led_target.c), LEDC
 * 13 bits a 5 kHz. Comme lui, UN SEUL PILOTE POSSEDE LES BROCHES DE LA LED : releve le
 * 2026-12-18 sur le launcher 0.1.36, deux pilotes sur GPIO26 faisaient dire a ESP-IDF
 * « gpio: conflict found » puis « ledc: GPIO is not usable ». Ici, aucun autre fichier ne lit
 * LED_PIN_RED, LED_PIN_GREEN ni LED_PIN_BLUE (firmware/test/status-led/check_wiring.py).
 *
 * Pourquoi la Super restait eteinte en 0.2.21 : le launcher eteint le rouge (GPIO47 tenu haut)
 * puis lance OpenProfalux, qui ne pilotait aucune LED. Au redemarrage les broches reviennent en
 * entree, R92 rallume le rouge le temps du demarrage, et plus rien ne parlait ensuite.
 */
#include "status_led_target.h"

#include "hardware_config.h"   /* board_pins.h : LED_RGB_KIND, LED_PIN_*, LED_BRIGHTNESS_*_PCT */

/* Une LED RGB est declaree des que son canal rouge l'est (gen_board.py exige les trois canaux,
 * leur luminosite et la sorte ensemble) : un test que le preprocesseur sait faire, sur une
 * valeur engendree depuis la declaration. */
#if LED_PIN_RED >= 0

#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

_Static_assert(LED_RGB_KIND == STATUS_LED_KIND_RGB_DISCRETE,
               "LED RGB declaree d'une sorte que ce pilote ne sait pas piloter");
_Static_assert(LED_PIN_GREEN >= 0 && LED_PIN_BLUE >= 0, "LED RGB declaree sans tous ses canaux");

static const char *TAG = "led";

static const int PIN[STATUS_LED_CH_COUNT] = {
    [STATUS_LED_CH_RED]   = LED_PIN_RED,
    [STATUS_LED_CH_GREEN] = LED_PIN_GREEN,
    [STATUS_LED_CH_BLUE]  = LED_PIN_BLUE,
};
static const unsigned BRIGHTNESS_PCT[STATUS_LED_CH_COUNT] = {
    [STATUS_LED_CH_RED]   = LED_BRIGHTNESS_RED_PCT,
    [STATUS_LED_CH_GREEN] = LED_BRIGHTNESS_GREEN_PCT,
    [STATUS_LED_CH_BLUE]  = LED_BRIGHTNESS_BLUE_PCT,
};

/* Le PWM : 13 bits a 5 kHz, sans scintillement visible, et 3 % s'y ecrit a 0,01 % pres. Le
 * plein (100 %) vaut 2^13 dans LEDC, pas 2^13 - 1 : c'est ce qui tient une anode commune
 * eteinte, broche haute en permanence. */
#define LED_SPEED_MODE    LEDC_LOW_SPEED_MODE
#define LED_TIMER         LEDC_TIMER_0
#define LED_RESOLUTION    LEDC_TIMER_13_BIT
#define LED_DUTY_FULL     (1u << 13)
#define LED_FREQ_HZ       5000
/* Le premier canal LEDC pris ; les trois suivent. Aucun autre code d'OpenProfalux ne se sert
 * de LEDC (l'emission radio passe par RMT). */
#define LED_FIRST_CHANNEL LEDC_CHANNEL_0
#define LED_TICK_MS       20   /* sous la demi-periode du clignotement rapide (100 ms) */

static volatile status_led_link_t s_link = STATUS_LINK_UNCONFIGURED;
static volatile status_led_return_t s_return = STATUS_RETURN_NONE;   /* launcher_return.c */
static bool s_ready;     /* LEDC configure, broches prises */
static bool s_started;   /* la tache d'etat tourne */

static void show(status_led_color_t color)
{
    for (int ch = 0; ch < STATUS_LED_CH_COUNT; ch++) {
        uint32_t duty = status_led_channel_duty(color, (status_led_channel_t)ch, BRIGHTNESS_PCT[ch],
                                                LED_ACTIVE_HIGH != 0, LED_DUTY_FULL);
        ledc_set_duty(LED_SPEED_MODE, (ledc_channel_t)(LED_FIRST_CHANNEL + ch), duty);
        ledc_update_duty(LED_SPEED_MODE, (ledc_channel_t)(LED_FIRST_CHANNEL + ch));
    }
}

static void led_task(void *arg)
{
    (void)arg;
    status_led_status_t last_status = STATUS_COUNT;
    status_led_color_t last_color = STATUS_LED_COLOR_COUNT;
    for (;;) {
        status_led_status_t status = status_led_derive(s_link, s_return);
        if (status != last_status) {
            ESP_LOGI(TAG, "etat : %s", status_led_status_str(status));
            last_status = status;
        }
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        status_led_color_t color = status_led_color_at(status_led_look(status), now_ms);
        if (color != last_color) {
            show(color);
            last_color = color;
        }
        vTaskDelay(pdMS_TO_TICKS(LED_TICK_MS));
    }
}

void status_led_init(void)
{
    if (s_ready) {
        return;
    }
    ledc_timer_config_t timer = {
        .speed_mode = LED_SPEED_MODE,
        .duty_resolution = LED_RESOLUTION,
        .timer_num = LED_TIMER,
        .freq_hz = LED_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    if (ledc_timer_config(&timer) != ESP_OK) {
        ESP_LOGE(TAG, "minuterie PWM refusee : LED non pilotee");
        return;
    }
    for (int ch = 0; ch < STATUS_LED_CH_COUNT; ch++) {
        /* Eteinte au depart, polarite comprise : une anode commune s'eteint HAUTE. */
        ledc_channel_config_t c = {
            .gpio_num = PIN[ch],
            .speed_mode = LED_SPEED_MODE,
            .channel = (ledc_channel_t)(LED_FIRST_CHANNEL + ch),
            .timer_sel = LED_TIMER,
            .duty = status_led_channel_duty(STATUS_LED_COLOR_OFF, (status_led_channel_t)ch,
                                            BRIGHTNESS_PCT[ch], LED_ACTIVE_HIGH != 0, LED_DUTY_FULL),
            .hpoint = 0,
        };
        if (ledc_channel_config(&c) != ESP_OK) {
            ESP_LOGE(TAG, "canal PWM de la broche %d refuse : LED non pilotee", PIN[ch]);
            return;
        }
    }
    s_ready = true;
}

void status_led_start(void)
{
    status_led_init();
    if (!s_ready || s_started) {
        return;
    }
    if (xTaskCreate(led_task, "status_led", 2560, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "tache de la LED d'etat non creee");
        return;
    }
    s_started = true;
}

void status_led_set_wifi(status_led_link_t link)
{
    s_link = link;
}

void status_led_set_return(status_led_return_t ret)
{
    s_return = ret;
}

#else /* pas de LED RGB declaree : rien a piloter, comme avant */

_Static_assert(LED_RGB_KIND == STATUS_LED_KIND_NONE, "sorte de LED RGB declaree sans ses canaux");

void status_led_init(void) {}
void status_led_start(void) {}
void status_led_set_wifi(status_led_link_t link) { (void)link; }
void status_led_set_return(status_led_return_t ret) { (void)ret; }

#endif
