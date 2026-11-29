/* Trace persistante des gestes io : voir io_trace.h. */
#include "io_trace.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *TAG = "io_trace";

/* Tampon : un appairage complet (ceremonie + ecoute de la reponse) tient largement dedans. */
#define IO_TRACE_BUF       6144
#define IO_TRACE_LINE      320
/* Taille du fichier courant avant rotation : avec le precedent, ~128 Ko gardes sur 960 Ko de SPIFFS. */
#define IO_TRACE_FILE_MAX  (64 * 1024)
/* En dessous de cette date, l'horloge n'est pas encore reglee par SNTP : on n'ecrit que l'uptime. */
#define IO_TRACE_CLOCK_SET 1700000000

static char s_buf[IO_TRACE_BUF];
static size_t s_len = 0;
static bool s_dropped = false;      /* tampon plein : des lignes ont ete perdues avant le flush */
static bool s_boot_marked = false;  /* la banniere de demarrage est ecrite une fois par demarrage */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static void append(const char *line, size_t n) {
    portENTER_CRITICAL(&s_lock);
    if (s_len + n <= sizeof s_buf) { memcpy(s_buf + s_len, line, n); s_len += n; }
    else s_dropped = true;
    portEXIT_CRITICAL(&s_lock);
}

static size_t stamp(char *out, size_t cap) {
    const long long up_ms = esp_timer_get_time() / 1000;
    const time_t now = time(NULL);
    if (now > IO_TRACE_CLOCK_SET) {
        struct tm tm;
        gmtime_r(&now, &tm);
        return (size_t)snprintf(out, cap, "[%04d-%02d-%02d %02d:%02d:%02dZ +%lld.%03llds] ",
                                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
                                up_ms / 1000, up_ms % 1000);
    }
    return (size_t)snprintf(out, cap, "[+%lld.%03llds] ", up_ms / 1000, up_ms % 1000);
}

void io_trace_event(const char *fmt, ...) {
    char line[IO_TRACE_LINE];
    size_t n = stamp(line, sizeof line);
    if (n >= sizeof line) return;
    if (!s_boot_marked) {
        /* Premiere ligne depuis le demarrage : situe la suite (version qui tourne, cause du reset). */
        s_boot_marked = true;
        static char boot[IO_TRACE_LINE];   /* statique : une seule ecriture par demarrage, hors pile */
        int b = snprintf(boot, sizeof boot, "%.*s===== demarrage : version %s, cause du reset %d =====\n",
                         (int)n, line, esp_app_get_description()->version, (int)esp_reset_reason());
        if (b > 0) append(boot, (size_t)b < sizeof boot ? (size_t)b : sizeof boot - 1);
    }
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(line + n, sizeof line - n - 1, fmt, ap);
    va_end(ap);
    if (k < 0) return;
    n += (size_t)k < sizeof line - n - 1 ? (size_t)k : sizeof line - n - 2;
    line[n++] = '\n';
    append(line, n);
}

void io_trace_flush(void) {
    static char out[IO_TRACE_BUF];   /* copie hors section critique : l'ecriture SPIFFS est lente */
    static portMUX_TYPE s_flush_lock = portMUX_INITIALIZER_UNLOCKED;
    static bool s_flushing = false;
    portENTER_CRITICAL(&s_flush_lock);
    bool busy = s_flushing;
    if (!busy) s_flushing = true;
    portEXIT_CRITICAL(&s_flush_lock);
    if (busy) return;   /* un autre geste ecrit deja : ses lignes et les notres partiront au flush suivant */

    portENTER_CRITICAL(&s_lock);
    size_t n = s_len;
    bool dropped = s_dropped;
    memcpy(out, s_buf, n);
    s_len = 0;
    s_dropped = false;
    portEXIT_CRITICAL(&s_lock);

    if (n > 0) {
        struct stat st;
        if (stat(IO_TRACE_FILE, &st) == 0 && (size_t)st.st_size + n > IO_TRACE_FILE_MAX) {
            unlink(IO_TRACE_OLD_FILE);
            rename(IO_TRACE_FILE, IO_TRACE_OLD_FILE);
        }
        FILE *f = fopen(IO_TRACE_FILE, "a");
        if (!f) ESP_LOGE(TAG, "trace io non ecrite : ouverture de %s impossible", IO_TRACE_FILE);
        else {
            size_t w = fwrite(out, 1, n, f);
            if (dropped) fputs("(tampon plein : des lignes ont ete perdues avant cette ecriture)\n", f);
            if (fclose(f) != 0 || w != n) ESP_LOGE(TAG, "trace io incomplete (%u/%u o)", (unsigned)w, (unsigned)n);
        }
    }
    portENTER_CRITICAL(&s_flush_lock);
    s_flushing = false;
    portEXIT_CRITICAL(&s_flush_lock);
}

/* Ecriture differee : les emissions OOK (Profalux, Somfy RTS, CAME) tracent sous le mutex radio et
 * ne peuvent pas attendre une ecriture SPIFFS entre deux salves (l'apprentissage Profalux les espace
 * de 15 ms). Cette tache vide le tampon dans le fichier toutes les IO_TRACE_AUTOFLUSH_MS. */
#define IO_TRACE_AUTOFLUSH_MS 2000
static void autoflush_task(void *arg) {
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(IO_TRACE_AUTOFLUSH_MS));
        if (s_len > 0) io_trace_flush();
    }
}

void io_trace_start_autoflush(void) {
    static bool started = false;
    if (started) return;
    started = xTaskCreate(autoflush_task, "trace_flush", 4096, NULL, 2, NULL) == pdPASS;
    if (!started) ESP_LOGE(TAG, "tache d'ecriture differee de la trace non creee");
}

int io_trace_clear(void) {
    portENTER_CRITICAL(&s_lock);
    s_len = 0;
    s_dropped = false;
    portEXIT_CRITICAL(&s_lock);
    unlink(IO_TRACE_OLD_FILE);
    struct stat st;
    if (stat(IO_TRACE_FILE, &st) != 0) return 0;   /* deja absent */
    return unlink(IO_TRACE_FILE) == 0 ? 0 : -1;
}
