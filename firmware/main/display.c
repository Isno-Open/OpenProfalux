/* Ecran du mikroBUS : voir display.h. Le pilote du SSD1351 tient ici : ESP-IDF fournit la liaison
 * (esp_lcd_panel_io_spi : CS, D/C et file DMA), mais le registre de composants d'Espressif n'a pas de
 * pilote SSD1351 (verifie le 2026-12-18) ; une vingtaine de commandes suffisent pour du texte. Pas de
 * LVGL : pour 96 x 96 points et une police fixe, il couterait des dizaines de Ko pour rien.
 *
 * Tout ce qui decrit l'ecran (broches du mikroBUS, geometrie, reglages de la dalle) vient de
 * board_pins.h, engendre depuis boards/<carte>.json et boards/mikrobus/oled-c.json : rien n'est ecrit
 * ici. Les commandes et leur ordre sont ceux de la fiche du SSD1351 et du pilote mikroSDK de la Click
 * (oledc_default_cfg). */
#include "display.h"

#include <string.h>
#include <time.h>

#include "hardware_config.h"

#if BOARD_HAS_MIKROBUS

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <esp_attr.h>
#include <driver/gpio.h>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <esp_lcd_io_spi.h>
#include <esp_lcd_panel_io.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_timer.h>

#include "cc1101.h"        /* cc1101_rx_level : niveau publie par l'ecoute, lu sans toucher a la puce */
#include "display_png.h"
#include "display_view.h"
#include "radio.h"         /* radio_last_tx_radio */
#include "shutters.h"      /* SH_ID_LEN, shutters_motion */
#include "wifi_bridge.h"

static const char *TAG = "display";

_Static_assert(DISPLAY_NAME_LEN == SH_ID_LEN, "le nom d'un volet doit tenir tel quel dans la vue");
_Static_assert(DISPLAY_HEIGHT / DISPLAY_CELL_H >= DISPLAY_ROWS_NEEDED, "ecran declare trop bas pour la mise en page");
_Static_assert(DISPLAY_WIDTH / DISPLAY_CELL_W <= DISPLAY_COLS_MAX, "ecran declare trop large pour la vue");
/* Les lignes de texte couvrent toute la hauteur : sinon un reste de l'ecran ne serait jamais efface. */
_Static_assert(DISPLAY_HEIGHT % DISPLAY_CELL_H == 0, "hauteur declaree qui n'est pas un multiple d'une ligne de texte");
_Static_assert(DISPLAY_WIDTH <= DISPLAY_TRACE_LEN_MAX, "ecran declare plus large que les courbes");

#define DISPLAY_COLS  (DISPLAY_WIDTH / DISPLAY_CELL_W)
#define DISPLAY_ROWS  (DISPLAY_HEIGHT / DISPLAY_CELL_H)
#define DISPLAY_BANDS (DISPLAY_HEIGHT / DISPLAY_CELL_H)
#define DISPLAY_TICK_MS        500    /* relecture de l'etat du boitier */
/* Un echantillon de courbe par DISPLAY_SAMPLE_MS : une fenetre d'ecoute dure 250 ms (radio.c,
 * RX_WINDOW_MS), il y en a donc toujours une nouvelle ; la courbe montre les 48 dernieres secondes. */
#define DISPLAY_SAMPLE_MS      500
#define DISPLAY_TASK_STACK     3072
#define DISPLAY_TASK_PRIO      2      /* sous les volets et la radio : l'ecran attend */
#define DISPLAY_TRANS_WAIT_MS  1000
/* Remise a zero du SSD1351 : impulsion basse puis attente, comme oledc_reset (mikroSDK). */
#define DISPLAY_RESET_PULSE_MS 1
#define DISPLAY_RESET_WAIT_MS  100

/* Commandes du SSD1351 (fiche Solomon Systech, rev. 1.3, section 9). */
enum {
    SSD1351_SET_COLUMN      = 0x15,
    SSD1351_WRITE_RAM       = 0x5C,
    SSD1351_SET_ROW         = 0x75,
    SSD1351_SET_REMAP_CMD   = 0xA0,
    SSD1351_SET_START_LINE_CMD = 0xA1,
    SSD1351_SET_OFFSET_CMD  = 0xA2,
    SSD1351_MODE_NORMAL     = 0xA6,
    SSD1351_SLEEP_ON        = 0xAE,   /* ecran eteint */
    SSD1351_SLEEP_OFF       = 0xAF,   /* ecran allume */
    SSD1351_SET_PRECHARGE_CMD = 0xB1,
    SSD1351_CLOCK_DIV_CMD   = 0xB3,
    SSD1351_SET_VSL         = 0xB4,
    SSD1351_SET_PRECHARGE2_CMD = 0xB6,
    SSD1351_SET_VCOMH       = 0xBE,
    SSD1351_SET_CONTRAST    = 0xC1,
    SSD1351_MASTER_CONTRAST_CMD = 0xC7,
    SSD1351_MUX_RATIO       = 0xCA,
    SSD1351_COMMAND_LOCK    = 0xFD,
};
/* Arguments de COMMAND_LOCK : deverrouiller l'interface, puis rendre accessibles les commandes
 * A2, B1, B3, BB, BE et C1 (fiche, commande FDh ; memes valeurs que le mikroSDK). */
#define SSD1351_UNLOCK_MCU       0x12
#define SSD1351_UNLOCK_COMMANDS  0xB1

static esp_lcd_panel_io_handle_t s_io;
static SemaphoreHandle_t s_trans_done;
static uint8_t *s_band;                  /* une bande : DISPLAY_WIDTH x DISPLAY_CELL_H, DMA */
static TaskHandle_t s_task;
static volatile bool s_enabled;
static bool s_panel_up;                   /* ecran initialise et allume depuis la derniere activation */

/* Le dernier ordre, ecrit par la tache qui l'envoie, lu par celle de l'ecran. */
static portMUX_TYPE s_cmd_lock = portMUX_INITIALIZER_UNLOCKED;
static display_state_t s_cmd;              /* seuls les champs de l'ordre servent */
static volatile uint32_t s_activity_ms;   /* derniere activite : ordre, trame, reseau, activation */
static volatile uint32_t s_shutter_ms;    /* dernier ordre, ou dernier instant ou son volet bougeait */

/* A la tache de l'ecran seule : les courbes, la scene, et l'empreinte de chaque bande envoyee (une
 * bande qui n'a pas change ne repart pas sur le fil). */
static display_traces_t s_traces;
static display_scene_t s_scene;
/* Copie d'ecran (display_capture_png) : elle redessine la scene AFFICHEE, avec le meme code
 * (display_render_band), sous ce verrou que la tache tient pendant l'echantillon des courbes, la
 * construction de la scene et son envoi. s_shown : la scene a ete envoyee en entier ; s_shown_power :
 * l'etat de la dalle (eteinte, la copie est noire). */
static SemaphoreHandle_t s_render_lock;
static bool s_shown;
static display_power_t s_shown_power = DISPLAY_POWER_OFF;
static uint32_t s_band_hash[DISPLAY_BANDS];
static bool s_band_known[DISPLAY_BANDS];

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

bool display_available(void) { return true; }

static bool IRAM_ATTR on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx) {
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_trans_done, &woken);
    return woken == pdTRUE;
}

static esp_err_t cmd(uint8_t c, const uint8_t *args, size_t n) {
    return esp_lcd_panel_io_tx_param(s_io, c, args, n);
}
static esp_err_t cmd1(uint8_t c, uint8_t a) { return cmd(c, &a, 1); }

/* Ce que hw_claim a pris, rendu sur un echec : sinon une nouvelle activation reallouait le tampon et
 * le semaphore (memoire perdue a chaque essai) et retombait sur un bus deja pris, sans plus jamais
 * demarrer avant un redemarrage (revue Codex de la PR #201). bus : le bus SPI a ete initialise. */
static void hw_release(bool bus) {
    if (bus) spi_bus_free(MIKROBUS_SPI_HOST);
    if (s_trans_done) { vSemaphoreDelete(s_trans_done); s_trans_done = NULL; }
    if (s_render_lock) { vSemaphoreDelete(s_render_lock); s_render_lock = NULL; }
    heap_caps_free(s_band);
    s_band = NULL;
}

/* Broches et bus, pris une seule fois, a la premiere activation : jamais tant que l'option est coupee. */
static bool hw_claim(void) {
    if (s_io) return true;
    const gpio_config_t out = {
        .pin_bit_mask = (1ULL << DISPLAY_PIN_RST) | (1ULL << DISPLAY_PIN_ENABLE) | (1ULL << DISPLAY_PIN_RW),
        .mode = GPIO_MODE_OUTPUT,
    };
    /* R/W au niveau du mode serie AVANT tout : la fiche l'exige (voir boards/mikrobus/oled-c.json) */
    gpio_set_level(DISPLAY_PIN_RW, DISPLAY_RW_LEVEL);
    gpio_set_level(DISPLAY_PIN_ENABLE, !DISPLAY_ENABLE_LEVEL);
    gpio_set_level(DISPLAY_PIN_RST, 1);
    if (gpio_config(&out) != ESP_OK) return false;
    gpio_set_level(DISPLAY_PIN_RW, DISPLAY_RW_LEVEL);

    s_band = heap_caps_malloc((size_t)DISPLAY_WIDTH * DISPLAY_CELL_H * 2, MALLOC_CAP_DMA);
    s_trans_done = xSemaphoreCreateBinary();
    s_render_lock = xSemaphoreCreateMutex();
    if (!s_band || !s_trans_done || !s_render_lock) { ESP_LOGE(TAG, "memoire"); hw_release(false); return false; }
    const spi_bus_config_t bus = {
        .sclk_io_num = DISPLAY_PIN_SCK,
        .mosi_io_num = DISPLAY_PIN_MOSI,
        .miso_io_num = -1,                /* le SSD1351 ne repond pas en SPI : MISO reste libre */
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = DISPLAY_WIDTH * DISPLAY_CELL_H * 2,
    };
    esp_err_t e = spi_bus_initialize(MIKROBUS_SPI_HOST, &bus, SPI_DMA_CH_AUTO);
    if (e != ESP_OK) { ESP_LOGE(TAG, "bus SPI du mikroBUS : %s", esp_err_to_name(e)); hw_release(false); return false; }
    const esp_lcd_panel_io_spi_config_t io = {
        .cs_gpio_num = DISPLAY_PIN_CS,
        .dc_gpio_num = DISPLAY_PIN_DC,
        .spi_mode = 0,
        .pclk_hz = DISPLAY_SPI_HZ,
        .trans_queue_depth = 4,
        .on_color_trans_done = on_trans_done,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    e = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)MIKROBUS_SPI_HOST, &io, &s_io);
    if (e != ESP_OK) { ESP_LOGE(TAG, "liaison de l'ecran : %s", esp_err_to_name(e)); s_io = NULL; hw_release(true); return false; }
    return true;
}

/* Mise sous tension, remise a zero et reglage de la dalle : la sequence de oledc_default_cfg. */
static bool panel_init(void) {
    gpio_set_level(DISPLAY_PIN_ENABLE, DISPLAY_ENABLE_LEVEL);
    gpio_set_level(DISPLAY_PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(DISPLAY_RESET_PULSE_MS) + 1);
    gpio_set_level(DISPLAY_PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(DISPLAY_RESET_PULSE_MS) + 1);
    gpio_set_level(DISPLAY_PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(DISPLAY_RESET_WAIT_MS));
    static const uint8_t contrast[3] = SSD1351_CONTRAST, vsl[3] = SSD1351_VSL;
    esp_err_t e = ESP_OK;
    e |= cmd1(SSD1351_COMMAND_LOCK, SSD1351_UNLOCK_MCU);
    e |= cmd1(SSD1351_COMMAND_LOCK, SSD1351_UNLOCK_COMMANDS);
    e |= cmd(SSD1351_SLEEP_ON, NULL, 0);
    e |= cmd1(SSD1351_SET_REMAP_CMD, SSD1351_REMAP);
    e |= cmd1(SSD1351_MUX_RATIO, DISPLAY_HEIGHT - 1);
    e |= cmd1(SSD1351_SET_START_LINE_CMD, SSD1351_START_LINE);
    e |= cmd1(SSD1351_SET_OFFSET_CMD, SSD1351_DISPLAY_OFFSET);
    e |= cmd1(SSD1351_SET_VCOMH, SSD1351_VCOMH);
    e |= cmd1(SSD1351_CLOCK_DIV_CMD, SSD1351_CLOCK_DIV);
    e |= cmd1(SSD1351_SET_PRECHARGE_CMD, SSD1351_PRECHARGE);
    e |= cmd1(SSD1351_SET_PRECHARGE2_CMD, SSD1351_PRECHARGE2);
    e |= cmd1(SSD1351_MASTER_CONTRAST_CMD, SSD1351_MASTER_CONTRAST);
    e |= cmd(SSD1351_SET_CONTRAST, contrast, sizeof contrast);
    e |= cmd(SSD1351_SET_VSL, vsl, sizeof vsl);
    e |= cmd(SSD1351_MODE_NORMAL, NULL, 0);
    if (e != ESP_OK) { ESP_LOGE(TAG, "reglage de l'ecran refuse par la liaison SPI"); return false; }
    return true;
}

/* Empreinte FNV-1a d'une bande : redessiner seulement ce qui change. */
static uint32_t band_hash(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

/* Une bande de la scene : ses pixels calcules par display_render_band, envoyes s'ils ont change. */
static bool draw_band(const display_scene_t *sc, int band) {
    const size_t n = (size_t)DISPLAY_WIDTH * DISPLAY_CELL_H * 2;
    display_render_band(sc, band, s_band);
    uint32_t h = band_hash(s_band, n);
    if (s_band_known[band] && s_band_hash[band] == h) return true;
    const uint8_t col[2] = { DISPLAY_COL_OFFSET, DISPLAY_COL_OFFSET + DISPLAY_WIDTH - 1 };
    const uint8_t rows[2] = { DISPLAY_ROW_OFFSET + band * DISPLAY_CELL_H, DISPLAY_ROW_OFFSET + band * DISPLAY_CELL_H + DISPLAY_CELL_H - 1 };
    if (cmd(SSD1351_SET_COLUMN, col, 2) != ESP_OK || cmd(SSD1351_SET_ROW, rows, 2) != ESP_OK) return false;
    if (esp_lcd_panel_io_tx_color(s_io, SSD1351_WRITE_RAM, s_band, n) != ESP_OK) return false;
    /* La bande est reprise a la suivante : attendre qu'elle soit partie */
    if (xSemaphoreTake(s_trans_done, pdMS_TO_TICKS(DISPLAY_TRANS_WAIT_MS)) != pdTRUE) return false;
    s_band_hash[band] = h; s_band_known[band] = true;
    return true;
}

/* Les courbes des radios declarees, dans l'ordre de leurs bandes (display_traces_init). */
static void traces_setup(void) {
    display_radio_decl_t decl[DISPLAY_TRACES_MAX];
    int n = cc1101_radio_count();
    if (n > DISPLAY_TRACES_MAX) {
        ESP_LOGW(TAG, "%d radios declarees, l'ecran en montre %d", n, DISPLAY_TRACES_MAX);
        n = DISPLAY_TRACES_MAX;
    }
    for (int i = 0; i < n; i++) {
        memset(&decl[i], 0, sizeof decl[i]);
        cc1101_radio_info(i, &decl[i].band, NULL, NULL, &decl[i].low_khz, &decl[i].high_khz, NULL, NULL);
    }
    if (display_traces_init(&s_traces, decl, n, DISPLAY_WIDTH) < 0) ESP_LOGE(TAG, "courbes refusees");
}

/* Un echantillon par courbe : le dernier niveau que l'ecoute a publie (cc1101_rx_level). L'ecran ne
 * lit jamais la puce : voir cc1101.c, s_level. */
static void traces_sample(void) {
    for (int r = 0; r < s_traces.n; r++) {
        int8_t dbm = 0;
        uint32_t seq = cc1101_rx_level(s_traces.t[r].radio, &dbm);
        display_traces_sample(&s_traces, r, seq, dbm);
    }
}

/* Adresse a montrer : celle du reseau de la maison, sinon celle du point d'acces. "" si aucune. */
static void read_ip(char *out, size_t cap) {
    static const char *const IFKEYS[] = { "WIFI_STA_DEF", "WIFI_AP_DEF" };   /* cles d'esp_netif par defaut */
    out[0] = 0;
    for (size_t i = 0; i < sizeof IFKEYS / sizeof IFKEYS[0]; i++) {
        esp_netif_t *n = esp_netif_get_handle_from_ifkey(IFKEYS[i]);
        esp_netif_ip_info_t info;
        if (n && esp_netif_get_ip_info(n, &info) == ESP_OK && info.ip.addr) {
            snprintf(out, cap, IPSTR, IP2STR(&info.ip));
            return;
        }
    }
}

/* L'etat du boitier, tel que l'ecran le montre (display_view_build). */
static void read_state(display_state_t *s) {
    portENTER_CRITICAL(&s_cmd_lock);
    *s = s_cmd;
    portEXIT_CRITICAL(&s_cmd_lock);
    if (wifi_bridge_is_connected())     s->net = DISPLAY_NET_CONNECTED;
    else if (wifi_bridge_in_fallback()) s->net = DISPLAY_NET_FALLBACK;
    else if (wifi_bridge_ap_active())   s->net = DISPLAY_NET_SETUP;
    else                                s->net = DISPLAY_NET_SEARCHING;
    read_ip(s->ip, sizeof s->ip);
    strlcpy(s->host, wifi_bridge_hostname(), sizeof s->host);
}

/* Position et sens du volet du dernier ordre. Prend le LOCK des volets un instant. */
static void read_motion(display_state_t *s) {
    int pct = -1, dir = 0;
    if (shutters_motion(s->cmd_name, &pct, &dir) != 0) return;
    s->shutter.closed_pct = pct;
    s->shutter.move = display_move_from_dir(dir);
}

void display_state(display_state_t *out) {
    read_state(out);
    if (out->has_cmd) read_motion(out);
}

static void apply_power(display_power_t p) {
    if (p == DISPLAY_POWER_OFF) { cmd(SSD1351_SLEEP_ON, NULL, 0); return; }
    cmd1(SSD1351_MASTER_CONTRAST_CMD, p == DISPLAY_POWER_DIM ? SSD1351_MASTER_CONTRAST_DIM : SSD1351_MASTER_CONTRAST);
    cmd(SSD1351_SLEEP_OFF, NULL, 0);
}

static void forget_bands(void) { memset(s_band_known, 0, sizeof s_band_known); }

static void display_task(void *arg) {
    display_power_t power = DISPLAY_POWER_OFF;
    display_net_t last_net = DISPLAY_NET_SETUP;
    char last_ip[DISPLAY_IP_LEN] = "";
    uint32_t net_change_ms = now_ms(), last_sample_ms = now_ms();
    bool stack_logged = false;
    traces_setup();
    for (;;) {
        if (!s_enabled) {
            if (s_panel_up) {   /* option coupee : dalle eteinte, puis hors tension */
                xSemaphoreTake(s_render_lock, portMAX_DELAY);
                s_shown = false;
                xSemaphoreGive(s_render_lock);
                cmd(SSD1351_SLEEP_ON, NULL, 0);
                gpio_set_level(DISPLAY_PIN_ENABLE, !DISPLAY_ENABLE_LEVEL);
                s_panel_up = false;
            }
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (!s_panel_up) {
            if (!panel_init()) { vTaskDelay(pdMS_TO_TICKS(DISPLAY_TRANS_WAIT_MS)); continue; }
            s_panel_up = true;
            forget_bands();   /* tout redessiner */
            power = DISPLAY_POWER_OFF;
            s_activity_ms = net_change_ms = now_ms();
        }
        display_state_t st;
        read_state(&st);
        uint32_t now = now_ms();
        if (st.net != last_net || strcmp(st.ip, last_ip)) {   /* le reseau change : c'est une activite */
            last_net = st.net; strlcpy(last_ip, st.ip, sizeof last_ip);
            s_activity_ms = net_change_ms = now;
        }

        display_pick_t pick = { .net = st.net, .has_cmd = st.has_cmd, .now_ms = now,
                                .shutter_ms = s_shutter_ms, .net_change_ms = net_change_ms };
        /* Position et sens du volet, seulement tant que son ecran est en jeu (le LOCK des volets
         * n'est pris que la) ; s'il bouge encore, il garde la main. */
        if (display_pick_screen(&pick) == DISPLAY_SCREEN_SHUTTER) {
            read_motion(&st);
            pick.moving = st.shutter.move != DISPLAY_MOVE_STILL;
            if (pick.moving) s_shutter_ms = s_activity_ms = now;
        }
        display_screen_t screen = display_pick_screen(&pick);

        display_power_t want = display_power(now, s_activity_ms);
        /* Echantillon des courbes, construction et envoi de la scene : une seule section sous le verrou
         * du rendu. La scene garde un pointeur vers s_traces : un echantillon pris hors de cette section
         * changerait les courbes d'une scene deja affichee, et la copie d'ecran montrerait des courbes
         * que la dalle n'a pas encore recues (revue Codex de la PR #203). L'echantillon reste pris
         * quelle que soit la vue, et meme dalle eteinte : les courbes se mesurent en continu. */
        xSemaphoreTake(s_render_lock, portMAX_DELAY);
        if (now - last_sample_ms >= DISPLAY_SAMPLE_MS) { last_sample_ms = now; traces_sample(); }
        if (want != DISPLAY_POWER_OFF
            && display_scene_build(&st, &s_traces, screen, time(NULL), (uint32_t)(esp_timer_get_time() / 1000000),
                                   DISPLAY_WIDTH, DISPLAY_HEIGHT, &s_scene) == 0) {
            bool ok = true;
            for (int b = 0; b < DISPLAY_BANDS && ok; b++) ok = draw_band(&s_scene, b);
            s_shown = ok;
            if (!ok) { ESP_LOGW(TAG, "ecran : envoi interrompu, nouvel essai"); forget_bands(); }
            else if (!stack_logged) {   /* une fois : la pile reellement prise, pour regler DISPLAY_TASK_STACK */
                stack_logged = true;
                ESP_LOGI(TAG, "pile de l'ecran : %u/%u o utilises", (unsigned)(DISPLAY_TASK_STACK - uxTaskGetStackHighWaterMark(NULL)),
                         (unsigned)DISPLAY_TASK_STACK);
            }
        }
        if (want != power) { apply_power(want); power = want; }
        s_shown_power = power;
        xSemaphoreGive(s_render_lock);
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(DISPLAY_TICK_MS));   /* un ordre ou une trame reveille la tache tout de suite */
    }
}

/* Copie d'ecran : voir display.h. Le tampon de l'image (DISPLAY_WIDTH x DISPLAY_HEIGHT en RGB565,
 * 18 Ko pour la Click) n'existe que le temps de la requete : il n'y a pas de copie permanente de
 * l'ecran (la RAM libre de la Super tourne autour de 61 Ko). Le verrou n'est tenu que pour redessiner
 * la scene, pas pendant l'envoi : l'ecran continue de vivre pendant que le PNG part. */
#define CAPTURE_WORK_LEN 2048   /* tampon d'envoi : une rangee agrandie (1729 octets en x6) par morceau */
int display_capture_png(display_png_write_t write, void *ctx) {
    if (!s_enabled || !s_task || !s_render_lock) return DISPLAY_CAPTURE_OFF;
    const size_t fb_len = (size_t)DISPLAY_WIDTH * DISPLAY_HEIGHT * 2;
    uint8_t *fb = heap_caps_malloc(fb_len, MALLOC_CAP_8BIT);
    uint8_t *work = heap_caps_malloc(CAPTURE_WORK_LEN, MALLOC_CAP_8BIT);
    if (!fb || !work) { heap_caps_free(fb); heap_caps_free(work); return DISPLAY_CAPTURE_NO_MEM; }
    xSemaphoreTake(s_render_lock, portMAX_DELAY);
    bool shown = s_shown;
    if (shown && s_shown_power == DISPLAY_POWER_OFF) memset(fb, 0, fb_len);   /* dalle eteinte : noire */
    else if (shown)   /* le meme code que l'envoi au SSD1351 (draw_band), bande apres bande */
        for (int b = 0; b < DISPLAY_BANDS; b++) display_render_band(&s_scene, b, fb + (size_t)b * DISPLAY_WIDTH * DISPLAY_CELL_H * 2);
    xSemaphoreGive(s_render_lock);
    int rc = DISPLAY_CAPTURE_NOT_YET;
    if (shown)
        rc = display_png_encode(fb, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_CAPTURE_SCALE, work, CAPTURE_WORK_LEN, write, ctx) == 0
             ? DISPLAY_CAPTURE_OK : DISPLAY_CAPTURE_SEND_FAILED;
    heap_caps_free(work);
    heap_caps_free(fb);
    return rc;
}

size_t display_capture_size(void) { return display_png_size(DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_CAPTURE_SCALE); }

void display_set_enabled(bool on) {
    s_enabled = on;
    cc1101_rx_level_enable(on);   /* l'ecoute ne releve le niveau que si l'ecran le montre */
    if (on && !s_task) {
        if (!hw_claim()) {
            s_enabled = false; cc1101_rx_level_enable(false);
            ESP_LOGE(TAG, "ecran du mikroBUS non demarre"); return;
        }
        if (xTaskCreate(display_task, "display", DISPLAY_TASK_STACK, NULL, DISPLAY_TASK_PRIO, &s_task) != pdPASS) {
            s_task = NULL; s_enabled = false; cc1101_rx_level_enable(false);
            ESP_LOGE(TAG, "tache de l'ecran non creee"); return;
        }
        ESP_LOGI(TAG, "ecran du mikroBUS active");
    }
    if (s_task) xTaskNotifyGive(s_task);
}

/* Le volet id prend l'ecran : l'ordre (ou l'appui) retenu, le maintien relance (s_shutter_ms), et
 * l'activite qui rallume la dalle. radio : celle par ou l'ordre est passe ; origin : emis par la
 * carte ou recu d'une telecommande (la fleche a cote de la bande). Commun a l'ordre de la
 * carte et a l'appui d'une telecommande associee : meme vue, meme duree, meme suivi de position. */
static void note_shutter(const char *id, display_action_t a, int value, int radio, display_origin_t origin) {
    time_t t = time(NULL);   /* hors de la section critique : time() prend un verrou */
    uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000);
    portENTER_CRITICAL(&s_cmd_lock);
    strlcpy(s_cmd.cmd_name, id, sizeof s_cmd.cmd_name);
    s_cmd.action = a;
    s_cmd.value = value;
    s_cmd.cmd_time = t;
    s_cmd.cmd_uptime_s = up;
    s_cmd.has_cmd = true;
    s_cmd.shutter.radio = radio;
    s_cmd.shutter.origin = origin;
    s_cmd.shutter.closed_pct = -1;          /* relue par la tache (shutters_motion) */
    s_cmd.shutter.move = DISPLAY_MOVE_STILL;
    portEXIT_CRITICAL(&s_cmd_lock);
    s_shutter_ms = s_activity_ms = now_ms();
    if (s_task) xTaskNotifyGive(s_task);
}

void display_note_command(const char *id, const char *cmd_name, int value) {
    display_action_t a = display_action_from_cmd(cmd_name);
    if (a == DISPLAY_ACTION_NONE || !id) return;
    note_shutter(id, a, value, radio_last_tx_radio(), DISPLAY_ORIGIN_TX);   /* l'ordre vient de partir (shutters_cmd_synced) : sa radio */
}

void display_note_remote(const char *id, display_action_t action) {
    if (!id || !id[0]) return;
    note_shutter(id, action, 0, radio_last_rx_radio(), DISPLAY_ORIGIN_RX);   /* la radio qui vient de recevoir l'appui */
}

void display_note_frame(const display_frame_t *f) {
    if (!f) return;
    time_t t = time(NULL);   /* hors de la section critique : time() prend un verrou */
    uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000);
    portENTER_CRITICAL(&s_cmd_lock);
    s_cmd.frame = *f;
    s_cmd.frame_time = t;
    s_cmd.frame_uptime_s = up;
    portEXIT_CRITICAL(&s_cmd_lock);
    s_activity_ms = now_ms();   /* une trame recue est une activite : l'ecran se rallume */
    if (s_task) xTaskNotifyGive(s_task);
}

#else   /* carte sans mikroBUS : l'option n'existe pas */

bool display_available(void) { return false; }
void display_state(display_state_t *out) { memset(out, 0, sizeof *out); }
void display_set_enabled(bool on) { (void)on; }
void display_note_command(const char *id, const char *cmd, int value) { (void)id; (void)cmd; (void)value; }
void display_note_frame(const display_frame_t *f) { (void)f; }
void display_note_remote(const char *id, display_action_t action) { (void)id; (void)action; }
int display_capture_png(display_png_write_t write, void *ctx) { (void)write; (void)ctx; return DISPLAY_CAPTURE_OFF; }
size_t display_capture_size(void) { return 0; }

#endif
