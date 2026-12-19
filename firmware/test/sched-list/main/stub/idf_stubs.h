/* Le strict necessaire d'ESP-IDF pour compiler sched_task.c sur PC, sans rien de la cible : la NVS accepte tout et
 * ne rend rien, les verrous ne bloquent pas (une seule tache), la tache des horaires n'est pas lancee. Le banc ne
 * teste que le texte de GET /api/sched (sched_status_json), pas ces services. */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;
#define ESP_OK                 0
#define ESP_FAIL              -1
#define ESP_ERR_NO_MEM         0x101
#define ESP_ERR_INVALID_ARG    0x102
#define ESP_ERR_NVS_NOT_FOUND  0x1102
static inline const char *esp_err_to_name(esp_err_t e) { (void)e; return "esp_err"; }

#define RTC_NOINIT_ATTR

#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGE(tag, ...) ((void)(tag))

typedef int nvs_handle_t;
#define NVS_READONLY  0
#define NVS_READWRITE 1
static inline esp_err_t nvs_open(const char *ns, int mode, nvs_handle_t *h) { (void)ns; (void)mode; *h = 1; return ESP_OK; }
static inline void      nvs_close(nvs_handle_t h) { (void)h; }
static inline esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
static inline esp_err_t nvs_erase_key(nvs_handle_t h, const char *k) { (void)h; (void)k; return ESP_OK; }
static inline esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t l) { (void)h; (void)k; (void)v; (void)l; return ESP_OK; }
static inline esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *l) { (void)h; (void)k; (void)v; (void)l; return ESP_ERR_NVS_NOT_FOUND; }
static inline esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *l) { (void)h; (void)k; (void)v; (void)l; return ESP_ERR_NVS_NOT_FOUND; }

#define portMAX_DELAY     0xffffffffu
#define pdPASS            1
#define configASSERT(x)   ((void)(x))
#define pdMS_TO_TICKS(ms) (ms)
typedef void *SemaphoreHandle_t;
typedef void *TaskHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { static int m; return &m; }
static inline int xSemaphoreTake(SemaphoreHandle_t s, uint32_t t) { (void)s; (void)t; return pdPASS; }
static inline int xSemaphoreGive(SemaphoreHandle_t s) { (void)s; return pdPASS; }
static inline int  xTaskCreate(void (*fn)(void *), const char *name, int stack, void *arg, int prio, TaskHandle_t *h) {
    (void)fn; (void)name; (void)stack; (void)arg; (void)prio; (void)h; return pdPASS;
}
static inline void vTaskDelay(uint32_t ticks) { (void)ticks; }
/* Le tirage du demarrage (generation des horaires) : tout pres du haut, pour que le banc voie le passage a zero. */
#define STUB_RANDOM 0xFFFFFFFEu
static inline uint32_t esp_random(void) { return STUB_RANDOM; }
/* La graine de la simulation de presence (load_seed, sched_task.c) : la source d'entropie du demarrage n'a rien a
 * allumer ici, et le tirage rend des octets fixes. Le banc donne lui-meme une graine a chaque liste. */
static inline void bootloader_random_enable(void) {}
static inline void bootloader_random_disable(void) {}
static inline void esp_fill_random(void *buf, size_t len) {
    for (size_t i = 0; i < len; i++) ((uint8_t *)buf)[i] = (uint8_t)(i * 37u + 11u);
}
