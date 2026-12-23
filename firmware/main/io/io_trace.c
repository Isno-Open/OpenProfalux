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
#include <stdlib.h>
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

/* Alloue au premier evenement io, avec la tache d'ecriture : un boitier qui n'a jamais fait d'io ne paie ni
 * le tampon ni la pile. Jamais libere. */
static char *s_buf = NULL;
static size_t s_len = 0;
static bool s_dropped = false;      /* tampon plein : des lignes ont ete perdues avant le flush */
static bool s_boot_marked = false;  /* la banniere de demarrage est ecrite une fois par demarrage */
static int64_t s_last_event_us = 0; /* derniere ligne : l'ecriture differee attend un silence */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static io_trace_radio_fn_t s_radio_lock = NULL, s_radio_unlock = NULL;

static void append(const char *line, size_t n) {
    portENTER_CRITICAL(&s_lock);
    if (s_buf && s_len + n <= IO_TRACE_BUF) { memcpy(s_buf + s_len, line, n); s_len += n; }
    else s_dropped = true;
    s_last_event_us = esp_timer_get_time();
    portEXIT_CRITICAL(&s_lock);
}

bool io_trace_active(void) { return s_buf != NULL; }

static void autoflush_task(void *arg);
/* Tampon et tache d'ecriture, une seule fois. */
static bool ensure_started(void) {
    if (s_buf) return true;
    char *buf = malloc(IO_TRACE_BUF);
    if (!buf) return false;
    portENTER_CRITICAL(&s_lock);
    const bool mine = s_buf == NULL;
    if (mine) s_buf = buf;
    portEXIT_CRITICAL(&s_lock);
    if (!mine) { free(buf); return true; }   /* une autre tache vient de le faire */
    if (xTaskCreate(autoflush_task, "trace_flush", 4096, NULL, 2, NULL) != pdPASS)
        ESP_LOGE(TAG, "tache d'ecriture differee de la trace non creee");
    return true;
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
    if (!ensure_started()) return;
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
    if (!s_buf) return;   /* rien trace depuis le demarrage */
    static portMUX_TYPE s_flush_lock = portMUX_INITIALIZER_UNLOCKED;
    static bool s_flushing = false;
    portENTER_CRITICAL(&s_flush_lock);
    bool busy = s_flushing;
    if (!busy) s_flushing = true;
    portEXIT_CRITICAL(&s_flush_lock);
    if (busy) return;   /* un autre geste ecrit deja : ses lignes et les notres partiront au flush suivant */

    /* Copie hors section critique : l'ecriture SPIFFS est lente. Sans memoire, les lignes restent en attente. */
    char *out = malloc(IO_TRACE_BUF);
    size_t n = 0;
    bool dropped = false;
    if (out) {
        portENTER_CRITICAL(&s_lock);
        n = s_len;
        dropped = s_dropped;
        memcpy(out, s_buf, n);
        s_len = 0;
        s_dropped = false;
        portEXIT_CRITICAL(&s_lock);
    }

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
    free(out);
    portENTER_CRITICAL(&s_flush_lock);
    s_flushing = false;
    portEXIT_CRITICAL(&s_flush_lock);
}

/* Ecriture differee. Une ecriture en flash coupe le cache des deux coeurs : pendant une emission OOK cadencee
 * a la main, elle deformerait la trame. Deux gardes : un silence de IO_TRACE_QUIET_US apres la derniere ligne
 * (chaque emission en ecrit une, et l'apprentissage Profalux espace ses salves de 15 ms), puis le verrou de la
 * radio pendant l'ecriture, pour qu'aucune emission ne commence au milieu. */
#define IO_TRACE_AUTOFLUSH_MS 2000
#define IO_TRACE_QUIET_US     (3 * 1000 * 1000)
static void autoflush_task(void *arg) {
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(IO_TRACE_AUTOFLUSH_MS));
        portENTER_CRITICAL(&s_lock);
        const bool due = s_len > 0 && esp_timer_get_time() - s_last_event_us >= IO_TRACE_QUIET_US;
        portEXIT_CRITICAL(&s_lock);
        if (!due) continue;
        if (s_radio_lock) s_radio_lock();
        io_trace_flush();
        if (s_radio_unlock) s_radio_unlock();
    }
}

void io_trace_set_radio_lock(io_trace_radio_fn_t lock, io_trace_radio_fn_t unlock) {
    s_radio_lock = lock;
    s_radio_unlock = unlock;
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
