#include "improv_serial.h"

#include <stdio.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "hardware_config.h"   /* TARGET_NAME : l'identifiant de la carte */
#include "improv_codec.h"
#include "launcher_wifi.h"     /* CFG_NS, CFG_KEY_WIFI_* et les tailles des tampons Wi-Fi */
#include "mdns_name.h"         /* DEVICE_LABEL_DEFAULT */
#include "wifi_bridge.h"

static const char *TAG = "improv";

#define CONSOLE_UART   UART_NUM_0
#define RX_BUFFER      256
#define SCAN_MAX       16      /* reseaux rendus au plus : la page en affiche une liste courte */
#define PASS_MIN       8       /* une clef WPA fait 8 caracteres au moins ; vide = reseau ouvert */

/* « Un Wi-Fi vient d'etre recu par le cable, et la carte a redemarre pour le rejoindre ». Garde
 * en memoire RTC : elle survit au redemarrage logiciel, pas a une coupure de courant, et c'est
 * voulu (apres une coupure, plus personne n'attend la reponse). */
#define PENDING_MAGIC 0x1A9F0B57u
static RTC_NOINIT_ATTR uint32_t s_pending;

static bool s_started;
/* Vrai une fois le reseau initialise (improv_serial_network_ready). L'ecoute du cable commence bien
 * avant : d'ici la, la carte se dit sans reseau et ne liste aucun reseau, sans toucher au pilote. */
static volatile bool s_net_ready;

/* Ecrit un paquet d'un seul tenant. Le verrou de stdout ecarte le journal le temps de l'envoi :
 * une ligne de journal au milieu d'un paquet le rendrait illisible pour la page. */
static void send(const uint8_t *frame, size_t n)
{
    if (n == 0) return;
    flockfile(stdout);
    fflush(stdout);
    uart_write_bytes(CONSOLE_UART, frame, n);
    uart_wait_tx_done(CONSOLE_UART, pdMS_TO_TICKS(200));
    funlockfile(stdout);
}

static void send_state(improv_state_t s)
{
    uint8_t f[IMPROV_FRAME_MAX];
    send(f, improv_frame_state(f, sizeof f, s));
}

static void send_error(improv_error_t e)
{
    uint8_t f[IMPROV_FRAME_MAX];
    send(f, improv_frame_error(f, sizeof f, e));
}

static void send_result(uint8_t cmd, const char *const *strings, size_t count)
{
    uint8_t f[IMPROV_FRAME_MAX];
    send(f, improv_frame_result(f, sizeof f, cmd, strings, count));
}

/* L'adresse de la page de la carte, que la page d'installation propose d'ouvrir. */
static void device_url(char *out, size_t cap)
{
    char ip[20] = "";
    wifi_bridge_get_ip(ip, sizeof ip);
    snprintf(out, cap, "http://%s/", ip);
}

/* Etat courant, et l'adresse si la carte est deja sur le reseau (c'est ce que le protocole
 * demande : une carte provisionnee rend la meme reponse qu'apres un envoi reussi). */
static void reply_state(uint8_t cmd)
{
    if (s_net_ready && wifi_bridge_is_connected()) {
        char url[40];
        device_url(url, sizeof url);
        const char *list[] = { url };
        send_state(IMPROV_STATE_PROVISIONED);
        send_result(cmd, list, 1);
    } else {
        send_state(IMPROV_STATE_READY);
    }
}

static void reply_info(void)
{
    char chip[48];
    snprintf(chip, sizeof chip, "%s/%s", TARGET_NAME, CONFIG_IDF_TARGET);
    const char *host = s_net_ready ? wifi_bridge_hostname() : NULL;
    const char *list[] = {
        DEVICE_LABEL_DEFAULT,                     /* nom du firmware */
        esp_app_get_description()->version,       /* sa version */
        chip,                                     /* carte et puce */
        (host && host[0]) ? host : DEVICE_NAME_DEFAULT,   /* nom de CET appareil */
    };
    send_result(IMPROV_CMD_DEVICE_INFO, list, sizeof list / sizeof list[0]);
}

/* Les reseaux que la carte voit. Un resultat par reseau, puis un resultat vide qui clot la liste.
 * En point d'acces seul la puce ne balaie pas : on lui ajoute la station, qui reste inactive. */
static void reply_scan(void)
{
    /* Reseau pas encore initialise (premier demarrage : la carte formate sa memoire) : liste vide.
     * La page redemande toutes les quelques secondes, la liste se remplit des que la radio est la. */
    if (!s_net_ready) {
        send_result(IMPROV_CMD_SCAN, NULL, 0);
        return;
    }
    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) == ESP_OK && mode == WIFI_MODE_AP) {
        esp_wifi_set_mode(WIFI_MODE_APSTA);
    }
    static wifi_ap_record_t found[SCAN_MAX];
    uint16_t count = SCAN_MAX;
    wifi_scan_config_t cfg = { .show_hidden = false };
    if (esp_wifi_scan_start(&cfg, true) == ESP_OK && esp_wifi_scan_get_ap_records(&count, found) == ESP_OK) {
        for (uint16_t i = 0; i < count; i++) {
            const char *ssid = (const char *)found[i].ssid;
            if (ssid[0] == '\0') continue;
            /* Un meme reseau diffuse par plusieurs bornes : une seule ligne, la plus forte (le
             * balayage est deja trie par force de signal). */
            bool dup = false;
            for (uint16_t k = 0; k < i && !dup; k++) dup = strcmp((const char *)found[k].ssid, ssid) == 0;
            if (dup) continue;
            char rssi[8];
            snprintf(rssi, sizeof rssi, "%d", found[i].rssi);
            const char *list[] = { ssid, rssi, found[i].authmode == WIFI_AUTH_OPEN ? IMPROV_AUTH_NO : IMPROV_AUTH_YES };
            send_result(IMPROV_CMD_SCAN, list, 3);
        }
    } else {
        ESP_LOGW(TAG, "balayage des reseaux impossible pour l'instant");
    }
    send_result(IMPROV_CMD_SCAN, NULL, 0);
}

/* Le Wi-Fi recu : on le range dans le reglage de la carte, on le dit a la page, et on redemarre
 * pour le rejoindre par le chemin habituel. La reponse finale part au demarrage suivant
 * (improv_serial_boot_done). Basculer a chaud du point d'acces a la station sur une seule radio
 * est justement ce que ce firmware evite. */
static void accept_wifi(const improv_command_t *c)
{
    char ssid[WIFI_SSID_BUF], pass[WIFI_PASS_BUF];
    if (!improv_parse_wifi(c, ssid, sizeof ssid, pass, sizeof pass) || ssid[0] == '\0' ||
        (pass[0] != '\0' && strlen(pass) < PASS_MIN)) {
        send_error(IMPROV_ERR_INVALID_RPC);
        return;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(CFG_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        /* La clef avant le nom, comme launcher_wifi.c : le nom marque « la carte a son reseau ». */
        err = nvs_set_str(h, CFG_KEY_WIFI_PASS, pass);
        if (err == ESP_OK) err = nvs_set_str(h, CFG_KEY_WIFI_SSID, ssid);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "reseau recu par le cable mais non range");
        send_error(IMPROV_ERR_UNKNOWN);
        return;
    }
    ESP_LOGW(TAG, "reseau recu par le cable : la carte redemarre pour le rejoindre");   /* ni nom ni clef */
    send_state(IMPROV_STATE_PROVISIONING);
    s_pending = PENDING_MAGIC;
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
}

static void handle(const improv_command_t *c)
{
    /* Toute commande recue remet l'erreur a zero, puis vient sa reponse (regle du protocole). */
    switch (c->cmd) {
    case IMPROV_CMD_GET_STATE:     send_error(IMPROV_ERR_NONE); reply_state(IMPROV_CMD_GET_STATE); break;
    case IMPROV_CMD_DEVICE_INFO:   send_error(IMPROV_ERR_NONE); reply_info(); break;
    case IMPROV_CMD_SCAN:          send_error(IMPROV_ERR_NONE); reply_scan(); break;
    case IMPROV_CMD_WIFI_SETTINGS: send_error(IMPROV_ERR_NONE); accept_wifi(c); break;
    default:                       send_error(IMPROV_ERR_UNKNOWN_RPC); break;
    }
}

static void reader_task(void *arg)
{
    (void)arg;
    static improv_parser_t parser;
    improv_parser_init(&parser);
    for (;;) {
        uint8_t byte;
        if (uart_read_bytes(CONSOLE_UART, &byte, 1, portMAX_DELAY) != 1) continue;
        improv_command_t cmd;
        switch (improv_parser_feed(&parser, byte, &cmd)) {
        case IMPROV_RX_COMMAND: handle(&cmd); break;
        case IMPROV_RX_BAD:     send_error(IMPROV_ERR_INVALID_RPC); break;
        default: break;
        }
    }
}

void improv_serial_start(void)
{
    if (s_started) return;
    /* La console ecrit deja sur ce port sans pilote ; le pilote n'est pose que pour LIRE. */
    if (uart_driver_install(CONSOLE_UART, RX_BUFFER, 0, 0, NULL, 0) != ESP_OK) {
        ESP_LOGW(TAG, "port serie indisponible : pas de configuration du Wi-Fi par le cable");
        return;
    }
    if (xTaskCreate(reader_task, "improv", 4096, NULL, 4, NULL) != pdPASS) {
        uart_driver_delete(CONSOLE_UART);
        return;
    }
    s_started = true;
}

void improv_serial_network_ready(void)
{
    s_net_ready = true;
}

void improv_serial_boot_done(bool connected)
{
    bool pending = (s_pending == PENDING_MAGIC);
    s_pending = 0;
    if (!s_started || !pending) return;
    if (connected) {
        char url[40];
        device_url(url, sizeof url);
        const char *list[] = { url };
        send_state(IMPROV_STATE_PROVISIONED);
        send_result(IMPROV_CMD_WIFI_SETTINGS, list, 1);
    } else {
        /* Le reseau recu n'a pas repondu (mauvaise clef, hors de portee). La page le dit, et un
         * nouvel envoi remplace le reglage. */
        send_error(IMPROV_ERR_UNABLE_TO_CONNECT);
        send_state(IMPROV_STATE_READY);
    }
}
