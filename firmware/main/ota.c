/**
 * OpenProfalux - OTA (repris d'OpenXtraflame, éprouvé au terrain).
 */
#include <string.h>
#include <stdlib.h>
#include "ota.h"
#include "hardware_config.h"   /* TARGET_NAME -> variante d'asset GitHub */
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_https_ota.h"
#include "tls_pool.h"
#include <esp_heap_caps.h>
#include "memprobe.h"
#include "mqtt_bridge.h"   /* pause du cloud pendant la mise a jour (memoire) */
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_system.h"
#include "nvs.h"
#include "ota_rollback.h"
#include "launcher_update.h"
#include "github_tag.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "github_tag.h"

_Static_assert(ORB_NEW == ESP_OTA_IMG_NEW && ORB_PENDING_VERIFY == ESP_OTA_IMG_PENDING_VERIFY &&
               ORB_VALID == ESP_OTA_IMG_VALID && ORB_INVALID == ESP_OTA_IMG_INVALID &&
               ORB_ABORTED == ESP_OTA_IMG_ABORTED && ORB_UNDEFINED == ESP_OTA_IMG_UNDEFINED,
               "ota_rollback.h doit reprendre les valeurs d'esp_ota_img_states_t");

static const char *TAG = "OTA";

static SemaphoreHandle_t ota_mutex;
static ota_status_t status;
static esp_ota_handle_t update_handle;
static const esp_partition_t *update_partition;

/* Retour automatique (voir ota_rollback.h) : 1 actif, 0 inactif, -1 inconnu. Retenu en NVS
 * (cfg/ota_rb) : on ne le voit qu'au premier demarrage d'une mise a jour. */
static int8_t s_rb_auto = -1;
static char s_discarded[32];          /* version de la derniere image ecartee ("" : aucune) */
static bool s_discarded_auto;         /* ecartee par le bootloader (elle n'a pas demarre) */
/* Bouton Version precedente : une version valide attend-elle dans l'autre partition ?
 * esp_ota_check_rollback_is_possible verifie TOUTE son image (~1,2 Mo relus) : calcule une fois
 * au demarrage, pas a chaque lecture de l'etat. Ne change qu'avec un redemarrage, ou une mise a
 * jour, qui efface l'autre partition (ota_upload_begin, ota_pull_from_url). */
static bool s_rb_possible;
static char s_previous[32];           /* sa version ("" : aucune) */

static void previous_load(void)
{
    esp_app_desc_t d;
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    s_rb_possible = esp_ota_check_rollback_is_possible();
    s_previous[0] = 0;
    if (s_rb_possible && other && esp_ota_get_partition_description(other, &d) == ESP_OK)
        strncpy(s_previous, d.version, sizeof(s_previous) - 1);
}

static void previous_erased(void) { s_rb_possible = false; s_previous[0] = 0; }

/* Une mise a jour en cours : une image est recue, verifiee, appliquee, ou le boitier redemarre. */
static bool state_busy(ota_state_t s)
{
    return s == OTA_STATE_RECEIVING || s == OTA_STATE_VERIFYING || s == OTA_STATE_APPLYING || s == OTA_STATE_REBOOTING;
}

/* Une mise a jour a la fois. L'envoi par fichier (sa tache, voir web_ui.c) et le telechargement depuis
 * une URL (tache ota_pull) ecrivent la meme partition : le premier la reserve, les autres sont refuses.
 * Tant que l'envoi tenait l'unique tache du serveur web, celle-ci les mettait en file ; ce n'est plus le
 * cas. Le test et le passage a RECEIVING se font sous le meme verrou : deux demandes simultanees ne
 * peuvent pas reserver toutes les deux.
 * Le message est vide : l'interface affiche celui d'un echec comme sa raison (« Echec : ... »), celui
 * d'une mise a jour precedente ou un mot d'attente y passerait pour elle. */
static bool ota_claim(void)
{
    xSemaphoreTake(ota_mutex, portMAX_DELAY);
    bool claimed = !state_busy(status.state);
    if (claimed) {
        status.state = OTA_STATE_RECEIVING; status.total_bytes = 0; status.written_bytes = 0;
        status.message[0] = 0;
    }
    xSemaphoreGive(ota_mutex);
    return claimed;
}

/* Rend la reservation d'une mise a jour qui n'a pas pu demarrer (rien n'a ete ecrit) ; la raison est au
 * journal, ecrite par l'appelant. */
static void ota_release(void)
{
    xSemaphoreTake(ota_mutex, portMAX_DELAY);
    status.state = OTA_STATE_IDLE;
    xSemaphoreGive(ota_mutex);
}

static bool running_state(uint32_t *st)
{
    esp_ota_img_states_t s;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &s) != ESP_OK) return false;
    *st = (uint32_t)s;
    return true;
}

static void validate_if_on_trial(const char *why)
{
    uint32_t st = ORB_UNDEFINED; bool known = running_state(&st);
    if (orb_validate_now(known, st) && esp_ota_mark_app_valid_cancel_rollback() == ESP_OK)
        ESP_LOGI(TAG, "version en essai validee (%s)", why);
}

/* esp_restart() appelle les fonctions d'arret, ce que ne font ni une panique ni une coupure :
 * un redemarrage VOULU (retour du Wi-Fi apres le mode secours, config enregistree, chien de
 * garde Wi-Fi) prouve que la version tourne. Sans cela, il ferait abandonner une bonne
 * version pendant sa minute d'essai. */
static void on_restart(void) { validate_if_on_trial("redemarrage voulu"); }

static void rb_auto_load_and_observe(bool known, uint32_t st)
{
    nvs_handle_t h; uint8_t v = 0xFF;
    int8_t stored = -1;
    if (nvs_open("cfg", NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_get_u8(h, "ota_rb", &v) == ESP_OK && v <= 1) stored = (int8_t)v;
    s_rb_auto = orb_auto_observe(known, st, stored);
    if (s_rb_auto >= 0 && s_rb_auto != stored) { nvs_set_u8(h, "ota_rb", (uint8_t)s_rb_auto); nvs_commit(h); }
    nvs_close(h);
}

/* Un seul emplacement : le « prochain » est celui qui tourne (esp_ota_begin rendrait ESP_ERR_OTA_PARTITION_CONFLICT).
 * La table ne change pas en marche : le calcul se refait sans cout. */
bool ota_by_launcher(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    return run && esp_ota_get_next_update_partition(NULL) == run;
}

/* Le projet au catalogue du hub (depot OpenHub, registry/follow/followed.json, « slug »). */
#define HUB_SLUG "openprofalux"
#define HANDOVER_DELAY_MS 1500
static void handover_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(HANDOVER_DELAY_MS));
    esp_restart();
}
bool ota_ask_launcher(void)
{
    if (!ota_by_launcher() || !ota_claim()) return false;   /* deux clics : une seule demande */
    esp_err_t err = launcher_update_request(HUB_SLUG);
    if (err == ESP_OK && xTaskCreate(handover_task, "vers_launcher", 2560, NULL, 5, NULL) != pdPASS) esp_restart();
    if (err != ESP_OK) { ESP_LOGE(TAG, "launcher non sollicite : %s", esp_err_to_name(err)); ota_release(); return false; }
    ESP_LOGW(TAG, "mise a jour confiee a ISNO Launcher, redemarrage");
    return true;
}

esp_err_t ota_init(void)
{
    if (ota_by_launcher()) ESP_LOGI(TAG, "un seul emplacement (ISNO Launcher) : les mises a jour viennent du launcher");
    ota_mutex = xSemaphoreCreateMutex();
    memset(&status, 0, sizeof(status));
    status.state = OTA_STATE_IDLE;
    const esp_app_desc_t *desc = esp_app_get_description();
    if (desc) strncpy(status.active_version, desc->version, sizeof(status.active_version) - 1);
    /* Ne PAS valider ici : main.c valide l'image apres ~60 s sans plantage (ota_mark_valid),
     * ou plus tot sur un redemarrage voulu ou une nouvelle mise a jour (ci-dessous). */
    uint32_t st = ORB_UNDEFINED; bool known = running_state(&st);
    rb_auto_load_and_observe(known, st);
    if (orb_on_trial(known, st))
        ESP_LOGW(TAG, "version en essai : si elle redemarre avant d'etre validee (~60 s), retour automatique a la precedente");
    else if (known && st == ORB_NEW)
        ESP_LOGW(TAG, "bootloader sans retour automatique (anterieur a l'option) : voir firmware/README.md");
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_ota_img_states_t bs; esp_app_desc_t bd;
    if (bad && esp_ota_get_state_partition(bad, &bs) == ESP_OK && esp_ota_get_partition_description(bad, &bd) == ESP_OK) {
        orb_discard_t k = orb_discarded(true, (uint32_t)bs);
        if (k != ORB_DISCARD_NONE) {
            strncpy(s_discarded, bd.version, sizeof(s_discarded) - 1);
            s_discarded_auto = (k == ORB_DISCARD_AUTO);
            if (s_discarded_auto) ESP_LOGW(TAG, "la mise a jour %s n'a pas demarre : retour automatique a la version precedente", s_discarded);
        }
    }
    previous_load();
    esp_register_shutdown_handler(on_restart);
    return ESP_OK;
}

void ota_rb_info(ota_rb_info_t *out)
{
    uint32_t st = ORB_UNDEFINED; bool known = running_state(&st);
    out->rb_auto = s_rb_auto;
    out->on_trial = orb_on_trial(known, st);
    strncpy(out->discarded, s_discarded, sizeof(out->discarded) - 1);
    out->discarded[sizeof(out->discarded) - 1] = 0;
    out->discarded_auto = s_discarded_auto;
    out->rb_possible = s_rb_possible;
    strncpy(out->previous, s_previous, sizeof(out->previous) - 1);
    out->previous[sizeof(out->previous) - 1] = 0;
}

bool ota_rollback_possible(void) { return esp_ota_check_rollback_is_possible(); }

void ota_get_status(ota_status_t *out)
{
    if (xSemaphoreTake(ota_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        memcpy(out, &status, sizeof(status));
        xSemaphoreGive(ota_mutex);
    }
}

/* La pause du cloud tenue par LA mise a jour en cours (une seule a la fois, ota_claim) : rendue une fois, et seulement
 * si elle a ete prise, pour ne pas rendre celle d'une verification GitHub ou d'un telechargement Click. */
static bool s_cloud_held = false;
static void cloud_hold(void) { if (!s_cloud_held) s_cloud_held = mqtt_cloud_pause(); }
static void cloud_let_go(void) {
    if (!s_cloud_held) return;
    s_cloud_held = false;
    mqtt_cloud_resume();
}

esp_err_t ota_upload_begin(size_t total_bytes)
{
    if (ota_by_launcher()) return ESP_ERR_NOT_SUPPORTED;
    if (!ota_claim()) return ESP_ERR_INVALID_STATE;   /* une autre mise a jour est en cours */
    /* En essai, esp_ota_begin refuse toute ecriture (ESP_ERR_OTA_ROLLBACK_INVALID_STATE) :
     * qui envoie une mise a jour a montre que la version actuelle tourne, on la valide. */
    validate_if_on_trial("nouvelle mise a jour");
    cloud_hold();   /* ~25 Ko rendus : sinon l'envoi s'interrompait (voir mqtt_bridge.c) */
    previous_erased();   /* esp_ota_begin efface l'autre partition */
    update_partition = esp_ota_get_next_update_partition(NULL);
    if (!update_partition) { ESP_LOGE(TAG, "aucune partition de mise a jour"); cloud_let_go(); ota_release(); return ESP_FAIL; }
    esp_err_t err = esp_ota_begin(update_partition, total_bytes, &update_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(err)); cloud_let_go(); ota_release();
        /* ESP_ERR_INVALID_STATE est reserve au refus d'ota_claim (« une mise a jour est deja en cours ») :
         * un echec d'esp_ota_begin qui le rendrait ne doit pas se faire passer pour lui. */
        return err == ESP_ERR_INVALID_STATE ? ESP_FAIL : err;
    }
    xSemaphoreTake(ota_mutex, portMAX_DELAY);
    status.total_bytes = total_bytes; status.written_bytes = 0;   /* RECEIVING depuis ota_claim */
    strncpy(status.message, "receiving", sizeof(status.message) - 1);
    xSemaphoreGive(ota_mutex);
    return ESP_OK;
}

esp_err_t ota_upload_data(const void *data, size_t len)
{
    esp_err_t err = esp_ota_write(update_handle, data, len);
    if (err != ESP_OK) return err;
    xSemaphoreTake(ota_mutex, portMAX_DELAY);
    status.written_bytes += len;
    xSemaphoreGive(ota_mutex);
    return ESP_OK;
}

esp_err_t ota_upload_end(void)
{
    xSemaphoreTake(ota_mutex, portMAX_DELAY);
    status.state = OTA_STATE_VERIFYING;
    strncpy(status.message, "verifying", sizeof(status.message) - 1);
    xSemaphoreGive(ota_mutex);

    esp_err_t err = esp_ota_end(update_handle);
    if (err != ESP_OK) { ESP_LOGE(TAG, "esp_ota_end: %s", esp_err_to_name(err)); goto fail; }
    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK) { ESP_LOGE(TAG, "set_boot: %s", esp_err_to_name(err)); goto fail; }

    xSemaphoreTake(ota_mutex, portMAX_DELAY);
    status.state = OTA_STATE_REBOOTING;
    strncpy(status.message, "rebooting", sizeof(status.message) - 1);
    xSemaphoreGive(ota_mutex);
    ESP_LOGI(TAG, "OTA ok, reboot 3s...");
    vTaskDelay(pdMS_TO_TICKS(3000));
    esp_restart();
    return ESP_OK;
fail:
    xSemaphoreTake(ota_mutex, portMAX_DELAY);
    status.state = OTA_STATE_FAILED;
    strncpy(status.message, esp_err_to_name(err), sizeof(status.message) - 1);
    xSemaphoreGive(ota_mutex);
    cloud_let_go();
    return err;
}

esp_err_t ota_upload_abort(void)
{
    esp_ota_abort(update_handle);
    cloud_let_go();
    xSemaphoreTake(ota_mutex, portMAX_DELAY);
    status.state = OTA_STATE_IDLE;
    strncpy(status.message, "aborted", sizeof(status.message) - 1);
    xSemaphoreGive(ota_mutex);
    return ESP_OK;
}

/* Suivi du telechargement depuis une URL (bouton de HA, « Installer depuis GitHub ») : appele a
 * chaque morceau, au debut et a l'echec. Le suiveur decide seul de ce qu'il publie. */
static ota_progress_cb_t s_progress_cb = NULL;
void ota_set_progress_cb(ota_progress_cb_t cb) { s_progress_cb = cb; }
static void progress(void) {
    if (s_progress_cb) s_progress_cb(status.state, status.written_bytes, status.total_bytes);
}
bool ota_busy(void) {
    ota_status_t st = {0}; ota_get_status(&st);
    return state_busy(st.state);
}

/* Telechargement dans sa PROPRE tache : appele depuis un message MQTT, il tournait dans la tache du
 * client ; mettre le cloud en pause (mqtt_cloud_pause) depuis la tache meme du client cloud l'aurait
 * bloque (l'arret attend la fin de cette tache). */
#define OTA_PULL_STACK 8192
#define OTA_PULL_PRIO  5
static esp_err_t pull_claimed(const char *url);
static void ota_pull_task(void *arg) {
    char *url = (char *)arg;
    esp_err_t err = pull_claimed(url);   /* reservee par ota_pull_async */
    if (err != ESP_OK) ESP_LOGE(TAG, "ota_pull_from_url(%s) KO: %s", url, esp_err_to_name(err));
    free(url);
    vTaskDelete(NULL);
}
bool ota_pull_async(const char *url) {
    if (ota_by_launcher()) { ESP_LOGW(TAG, "telechargement refuse : les mises a jour viennent d'ISNO Launcher"); return false; }
    /* Reservee ici, avant la tache : l'appelant (serveur web, MQTT, entite de HA) sait tout de suite si le
     * telechargement part, et rien ne peut s'intercaler entre sa reponse et le debut de la tache. */
    if (!url || !ota_claim()) {
        if (url) ESP_LOGW(TAG, "telechargement refuse : une mise a jour est deja en cours");
        return false;
    }
    char *dup = strdup(url);
    if (dup && xTaskCreate(ota_pull_task, "ota_pull", OTA_PULL_STACK, dup, OTA_PULL_PRIO, NULL) == pdPASS) return true;
    free(dup);
    ESP_LOGE(TAG, "telechargement non lance : memoire");
    ota_release();
    return false;
}

/* Taille d'un morceau du telechargement (requete Range). Assez petit pour que le serveur ne
 * puisse pas l'envoyer en un enregistrement TLS de 16 Ko ; assez grand pour que les ~320
 * requetes d'une image de 1,3 Mo restent rapides sur une connexion gardee ouverte. */
#define OTA_RANGE_BYTES 4096

esp_err_t ota_pull_from_url(const char *url)
{
    if (ota_by_launcher()) return ESP_ERR_NOT_SUPPORTED;
    if (!ota_claim()) return ESP_ERR_INVALID_STATE;   /* une autre mise a jour est en cours */
    return pull_claimed(url);
}

/* Le telechargement lui-meme, la mise a jour deja reservee (ota_claim) : chaque sortie en echec passe a
 * OTA_STATE_FAILED, ce qui rend la reservation. */
static esp_err_t pull_claimed(const char *url)
{
    /* buffer_size par defaut (512) trop petit pour les en-tetes GitHub (302) + CDN
     * -> "HTTP_CLIENT: Out of buffer". On agrandit le buffer RX d'en-tetes. */
    esp_http_client_config_t http_cfg = { .url = url, .crt_bundle_attach = esp_crt_bundle_attach,
                                          .timeout_ms = 15000, .keep_alive_enable = true,
                                          .buffer_size = 4096, .buffer_size_tx = 1024 };
    /* Telechargement PAR MORCEAUX (issue #163). Le serveur de fichiers de GitHub envoie des
     * enregistrements TLS de 16 400 octets et ignore l'extension max_fragment_length : avec les
     * tampons dynamiques de mbedTLS, chacun demande ~16,7 Ko d'un seul tenant, que l'ESP32 de
     * l'ATOM Lite ne trouve plus au bout de quelques enregistrements (mesure du 2026-12-01 :
     * calloc de 16 749 o refuse, la mise a jour s'arretait a 62 980 o, sans message). Une requete
     * Range de OTA_RANGE_BYTES arrive en enregistrements de 1 395 o au plus (trace du meme jour). */
    esp_https_ota_config_t ota_cfg = { .http_config = &http_cfg,
                                       .partial_http_download = true, .max_http_request_size = OTA_RANGE_BYTES };
    esp_https_ota_handle_t handle = NULL;
    validate_if_on_trial("nouvelle mise a jour");   /* comme ota_upload_begin */
    cloud_hold();   /* comme ota_upload_begin : la memoire du telechargement TLS */
    previous_erased();
    /* Tour de poignee de main (tls_pool.h), tenu tout le telechargement : en cas de succes, le
     * boitier redemarre ; chaque sortie en echec le rend. */
    bool turn = tls_turn_take(TLS_TURN_WAIT_MS);
    esp_err_t err = esp_https_ota_begin(&ota_cfg, &handle);
    if (err != ESP_OK) { if (turn) tls_turn_give(); status.state = OTA_STATE_FAILED; progress(); cloud_let_go(); return err; }
    status.state = OTA_STATE_RECEIVING;
    status.total_bytes = esp_https_ota_get_image_size(handle);
    status.written_bytes = 0;
    progress();
    while ((err = esp_https_ota_perform(handle)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        status.written_bytes = esp_https_ota_get_image_len_read(handle);
        progress();   /* le suiveur ne publie qu'a chaque pas (ha_update.h) */
    }
    if (!esp_https_ota_is_complete_data_received(handle)) {
        /* La memoire au moment de l'arret : c'est elle qui a donne la cause de l'issue #163. */
        tls_pool_stats_t ps; tls_pool_stats(&ps);
        ESP_LOGE(TAG, "telechargement interrompu a %d o : err %s, libre interne %u, plus grand bloc %u, reserve %u/%u (min %u), debordements %u",
                 esp_https_ota_get_image_len_read(handle), esp_err_to_name(err),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)ps.free_now, (unsigned)ps.size, (unsigned)ps.free_min, (unsigned)ps.spills);
        esp_https_ota_abort(handle); if (turn) tls_turn_give(); status.state = OTA_STATE_FAILED; progress(); cloud_let_go(); return err; }
    err = esp_https_ota_finish(handle);
    if (err != ESP_OK) { if (turn) tls_turn_give(); status.state = OTA_STATE_FAILED; progress(); cloud_let_go(); return err; }
    status.state = OTA_STATE_REBOOTING;
    progress();   /* fin de l'installation, publiee AVANT le redemarrage (voir on_ota_progress) */
    vTaskDelay(pdMS_TO_TICKS(3000));
    esp_restart();
    return ESP_OK;
}

/* ── Check GitHub : derniere version + URL d'asset de la variante ── */
static char s_latest_ver[24] = "";
static char s_latest_url[192] = "";
const char *ota_latest_version(void) { return s_latest_ver; }
const char *ota_latest_url(void)     { return s_latest_url; }
static volatile uint32_t s_check_n = 0;   /* l'UI y voit la fin d'une verification demandee */
uint32_t ota_check_count(void)       { return s_check_n; }

/* Au-dela, "tag_name" n'est plus attendu : la reponse est jugee mauvaise. Il arrive dans les
 * premiers centaines d'octets de la reponse de l'API. */
#define GITHUB_READ_MAX 8192

esp_err_t ota_check_github(void)
{
    /* ⚠️ L'adresse doit être la définitive : cette fonction lit la réponse avec
     * esp_http_client_open + fetch_headers + read, qui NE SUIVENT PAS les redirections
     * (seul esp_http_client_perform le fait). Constaté le 2026-09-20 après le passage du
     * dépôt sous Isno-Open : l'ancienne adresse Shad107 répond 301 sans tag_name, la
     * vérification échouait en silence et l'entité de mise à jour côté HA ne voyait plus
     * jamais de nouvelle version. Le téléchargement lui-même (esp_https_ota) suit les
     * redirections, y compris celle de GitHub vers objects.githubusercontent.com. */
    /* Lecture par petits morceaux : on ne cherche que "tag_name", qui arrive tot dans le JSON.
     * Avant, 4 Ko de tampon de reception + 6 Ko pour la reponse, pris d'un coup 30 s apres le
     * demarrage : sur l'ATOM, ces ~11 Ko manquaient au reste (mesure le 2026-11-13). */
    esp_http_client_config_t cfg = {
        .url = "https://api.github.com/repos/Isno-Open/OpenProfalux/releases/latest",
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000, .buffer_size = 1024, .buffer_size_tx = 512,
        .user_agent = "OpenProfalux-OTA",   /* l'API GitHub exige un User-Agent */
    };
    memtrace_window("github", 6000, false);   /* build de diagnostic seulement (memprobe.h) */
    /* Le tour et la memoire du cloud (tls_guest_begin), tenus toute la verification (quelques secondes). */
    const tls_guest_t guest = tls_guest_begin();
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) { tls_guest_end(guest); s_check_n++; return ESP_FAIL; }
    esp_err_t err = esp_http_client_open(c, 0);
    if (err != ESP_OK) { esp_http_client_cleanup(c); tls_guest_end(guest); s_check_n++; return err; }
    esp_http_client_fetch_headers(c);
    github_tag_t st; github_tag_init(&st);
    char chunk[256];
    size_t total = 0;
    while (total < GITHUB_READ_MAX) {
        int r = esp_http_client_read(c, chunk, sizeof(chunk));
        if (r <= 0) break;
        total += (size_t)r;
        if (github_tag_feed(&st, chunk, (size_t)r)) break;
    }
    const char *tag = st.tag;
    esp_http_client_close(c); esp_http_client_cleanup(c);
    tls_guest_end(guest);
    esp_err_t rc = ESP_FAIL;
    if (tag[0]) {
        {   /* bloc garde tel quel : meme construction de l'adresse qu'avant */
            strlcpy(s_latest_ver, tag[0] == 'v' ? tag + 1 : tag, sizeof(s_latest_ver));
            /* Asset de CETTE carte : scripts/release.sh nomme chaque binaire
             * openprofalux-<carte>-ota.bin, <carte> etant l'id de boards/<carte>.json,
             * le meme que TARGET_NAME. L'ancienne table (m5stack_atom -> atom,
             * external -> devkit) datait d'avant ces fichiers : plus aucune carte n'y
             * correspondait, et la mise a jour depuis GitHub etait impossible. */
            snprintf(s_latest_url, sizeof(s_latest_url),
                "https://github.com/Isno-Open/OpenProfalux/releases/download/%s/openprofalux-%s-ota.bin", tag, TARGET_NAME);
            rc = ESP_OK;
        }
    }
    ESP_LOGI(TAG, "GitHub latest=%s url=%s", s_latest_ver, s_latest_url[0] ? s_latest_url : "(?)");
    s_check_n++;
    return rc;
}

esp_err_t ota_rollback(void)   { return esp_ota_mark_app_invalid_rollback_and_reboot(); }
esp_err_t ota_mark_valid(void) { return esp_ota_mark_app_valid_cancel_rollback(); }
