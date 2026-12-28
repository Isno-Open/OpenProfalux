/**
 * OpenProfalux - OTA firmware update (repris d'OpenXtraflame, éprouvé).
 *
 * Écrit le firmware entrant sur la partition OTA inactive puis bascule le boot.
 * Retour automatique a la version precedente si la nouvelle redemarre avant d'etre validee,
 * quand le bootloader a l'option (voir ota_rollback.h et firmware/README.md).
 *  - HTTP POST /api/ota/upload : upload binaire direct depuis l'UI
 *  - URL HTTPS : ota_pull_from_url()
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    OTA_STATE_IDLE      = 0,
    OTA_STATE_RECEIVING = 1,
    OTA_STATE_VERIFYING = 2,
    OTA_STATE_APPLYING  = 3,
    OTA_STATE_REBOOTING = 4,
    OTA_STATE_FAILED    = 99,
} ota_state_t;

typedef struct {
    ota_state_t state;
    uint32_t    total_bytes;
    uint32_t    written_bytes;
    char        message[128];
    char        active_version[64];
    char        pending_version[64];
} ota_status_t;

esp_err_t ota_init(void);
/* Firmware installe par ISNO Launcher : sa table de partitions n'a qu'un emplacement, celui qui tourne, qu'aucune
 * image ne peut remplacer en marche. Les mises a jour viennent alors du launcher (le hub), et tout ce module refuse
 * les siennes : ESP_ERR_NOT_SUPPORTED, ou false pour ota_pull_async. */
bool ota_by_launcher(void);
/* Sur une telle carte : passe la main au launcher, qui met a jour depuis le hub, puis redemarre (dans une tache, la
 * reponse a le temps de partir). false : launcher anterieur, ou demande non ecrite ; rien n'a change. */
bool ota_ask_launcher(void);
void      ota_get_status(ota_status_t *out);
/* ESP_ERR_INVALID_STATE : une autre mise a jour est en cours (une seule a la fois, envoi ou telechargement). */
esp_err_t ota_upload_begin(size_t total_bytes);
esp_err_t ota_upload_data(const void *data, size_t len);
esp_err_t ota_upload_end(void);
esp_err_t ota_upload_abort(void);
/* Suivi du telechargement par URL (ota_pull_from_url) : debut, chaque morceau, echec, et
 * OTA_STATE_REBOOTING juste avant le redemarrage. */
typedef void (*ota_progress_cb_t)(ota_state_t state, uint32_t written, uint32_t total);
void ota_set_progress_cb(ota_progress_cb_t cb);
bool ota_busy(void);   /* une image est en cours de reception, de verification ou d'application */
/* Telechargement + installation dans une tache dediee (a appeler depuis un message MQTT ou le serveur web).
 * false : non lance, parce qu'une mise a jour est deja en cours (ota_busy()) ou faute de memoire. */
bool ota_pull_async(const char *url);
/* Telecharge + flashe une image HTTPS (release GitHub), dans la tache appelante ; ESP_ERR_INVALID_STATE si
 * une mise a jour est deja en cours. */
esp_err_t ota_pull_from_url(const char *url);

/* Interroge GitHub (releases/latest) -> derniere version + URL d'asset de la variante.
 * Renseigne ota_latest_version()/ota_latest_url(). Reseau bloquant (~s), a appeler hors tick. */
esp_err_t   ota_check_github(void);
const char *ota_latest_version(void);   /* "" si pas encore verifie */
const char *ota_latest_url(void);       /* "" si pas encore verifie */
uint32_t    ota_check_count(void);      /* nombre de verifications terminees (reussies ou non) */
esp_err_t ota_rollback(void);
esp_err_t ota_mark_valid(void);

/* Etat du retour automatique, pour l'onglet OTA. */
typedef struct {
    int8_t rb_auto;        /* 1 actif, 0 inactif (bootloader d'avant l'option), -1 inconnu */
    bool   on_trial;       /* version en cours en essai, pas encore validee */
    char   discarded[32];  /* version de la derniere image ecartee ("" : aucune) */
    bool   discarded_auto; /* ecartee par le bootloader : elle n'a pas demarre */
    bool   rb_possible;    /* bouton Version precedente : une version valide attend dans l'autre partition */
    char   previous[32];   /* sa version ("" : aucune) */
} ota_rb_info_t;
void ota_rb_info(ota_rb_info_t *out);
/* Verification complete, au moment du clic (relit l'image de l'autre partition). */
bool ota_rollback_possible(void);
