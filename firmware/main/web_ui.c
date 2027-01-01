/*
 * web_ui.c : serveur HTTP OpenProfalux, sert l'UI embarquee + endpoints sous /api.
 */
#include "web_ui.h"
#include "click.h"
#include "shutters.h"
#include "cfg_model.h"   /* tx_override_t (TXOVR_*) : tri-etat des options d'emission par appareil */
#include "pfx_enrol.h"
#include "pfx_keys.h"   /* pfx_key_for_serial : refuser une adresse Somfy = identite 0x067 */
#include "somfy_rts.h"  /* SOMFY_RTS_ADDR_MAX */
#include <ctype.h>
#include <errno.h>
#include "enrol_gate.h"
#include "enrol_tx.h"
#include "enrol_remote.h"   /* telecommande d'origine entendue pendant l'enrolement */
#include "radio.h"
#include "io/io_pair.h"
#include "io/io_trace.h"
#include "esp_random.h"
#include "io/io_radio.h"   /* io_radio_set_freq_offset */
#include "rx_decoders.h"
#include "rf_capture.h"   /* capture OOK brute + rejeu (issue #95) */
#include "ota.h"
#include "sched_task.h"
#include "mqtt_bridge.h"       /* mqtt_cert_write / mqtt_cert_len (certificats TLS en NVS) */
#include "cloud_enroll.h"      /* cloud_bundle_ok : validation du bundle d'appairage (testée) */
#include "wifi_bridge.h"
#include "hardware_config.h"   /* TARGET_NAME (expose la variante a l'UI OTA) */
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "mdns.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "log_ring.h"
#include "crash_trace.h"
#include "cloud_grant.h"
#include "cc1101.h"
#include "radio_profile.h"   /* profil radio (frequence par marque) */
#include "esp_random.h"
#include "esp_system.h"      /* esp_reset_reason, tas libre (/api/health) */
#include "esp_heap_caps.h"
#include "esp_spiffs.h"
#include "launcher_update.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_http_client.h" /* POST du rapport vers le relais www.isno.fr */
#include "esp_crt_bundle.h"  /* verification TLS du relais */
#include "esp_mac.h"         /* chip-id (MAC eFuse) : cle stable qui survit au flash */
#include "cfg_store.h"       /* place des volets en NVS */
#include "req_guard.h"       /* envois venus d'un autre site (CSRF) */
#include <inttypes.h>

#ifndef MIN
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#endif

static const char *TAG = "web_ui";

/* ── Authentification par SESSION (cookie) ──────────────────────────────────
 * MODELE : tant qu'AUCUN mot de passe n'est enregistre (cle NVS cfg/ui_pass vide
 * ou absente), l'UI est OUVERTE : c'est l'etat du 1er demarrage, celui des
 * boitiers deja deployes : aucune regression, aucun mot de passe par defaut a
 * deviner. Des que l'utilisateur en definit un, TOUTES les routes "/api/" l'exigent.
 * La desactivation se fait par un bouton dedie de l'UI (envoie ui_pass vide).
 *
 * POURQUOI PAS HTTP Basic : la popup native du navigateur ne permet ni de se
 * deconnecter, ni d'expliquer quoi que ce soit, et le navigateur rejoue les
 * identifiants indefiniment. On utilise donc une page de login servie par l'UI :
 * POST /api/login verifie le mot de passe et pose un cookie de session.
 *
 * JETONS EN RAM UNIQUEMENT : ils ne sont jamais ecrits en flash (pas d'usure NVS,
 * rien a lire sur une flash extraite). Consequence assumee : un reboot du boitier
 * invalide les sessions ouvertes -> il faut se reconnecter. Un boitier reboote
 * rarement, et c'est le comportement le plus sur.
 *
 * PORTEE : seul le HTTP est concerne. Home Assistant pilote le boitier par MQTT
 * (cover/set, listen/set, update/install...) et n'appelle jamais ces routes :
 * activer l'auth n'a AUCUN impact sur l'integration HA, OTA par HA comprise.
 *
 * Le cookie transite en clair (pas de TLS sur l'UI) : cela protege d'un acces
 * opportuniste sur le LAN, pas d'une ecoute du reseau. C'est le niveau adapte
 * a la menace reelle ici ; le point dur restant est /api/ota/upload, qui permet
 * sinon de pousser un firmware arbitraire depuis n'importe quel appareil. */
#define UI_PASS_MAX   64
#define UI_SESS_MAX    4     /* sessions simultanees (navigateurs/appareils) */
#define UI_TOKEN_LEN  32     /* longueur du jeton en caracteres hex */
#define UI_SESS_TTL_S (7 * 24 * 3600)   /* validite d'une session : 7 jours */

/* Mot de passe courant en cache RAM (evite un acces NVS a chaque requete).
 * Vide = authentification desactivee. Recharge par ui_auth_reload(). */
static char s_ui_pass[UI_PASS_MAX] = "";

/* Table des sessions actives (RAM). exp = date d'expiration (s depuis boot). */
typedef struct { char tok[UI_TOKEN_LEN + 1]; int64_t exp; } uisess_t;
static uisess_t s_sess[UI_SESS_MAX];

static void ui_auth_reload(void) {
    nvs_handle_t h;
    s_ui_pass[0] = 0;
    if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(s_ui_pass);
        if (nvs_get_str(h, "ui_pass", s_ui_pass, &sz) != ESP_OK) s_ui_pass[0] = 0;
        nvs_close(h);
    }
}

/* Comparaison a TEMPS CONSTANT : un strcmp sort au 1er caractere different et
 * laisse fuir la longueur du prefixe correct, ce qui permet de reconstruire le
 * secret caractere par caractere. On compare toujours tout le buffer. Utilise
 * pour le mot de passe ET pour les jetons de session. */
static bool ui_secret_equal(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    unsigned char diff = (unsigned char)(la ^ lb);
    for (size_t i = 0; i < la; i++) diff |= (unsigned char)(a[i] ^ b[i < lb ? i : (lb ? lb - 1 : 0)]);
    return diff == 0;
}

static int64_t ui_now_s(void) { return esp_timer_get_time() / 1000000; }

/* Cree une session et ecrit son jeton dans out (UI_TOKEN_LEN+1 octets).
 * Jeton tire d'esp_random() (RNG materiel). Si la table est pleine, recycle
 * l'entree la plus proche de l'expiration. */
static void ui_sess_create(char *out) {
    uint32_t r[UI_TOKEN_LEN / 8];
    for (size_t i = 0; i < sizeof(r) / sizeof(r[0]); i++) r[i] = esp_random();
    for (size_t i = 0; i < sizeof(r) / sizeof(r[0]); i++)
        snprintf(out + i * 8, 9, "%08" PRIx32, r[i]);
    out[UI_TOKEN_LEN] = 0;

    int slot = 0; int64_t oldest = INT64_MAX; int64_t now = ui_now_s();
    for (int i = 0; i < UI_SESS_MAX; i++) {
        if (!s_sess[i].tok[0] || s_sess[i].exp <= now) { slot = i; break; }   /* libre/expire */
        if (s_sess[i].exp < oldest) { oldest = s_sess[i].exp; slot = i; }
    }
    strlcpy(s_sess[slot].tok, out, sizeof(s_sess[slot].tok));
    s_sess[slot].exp = now + UI_SESS_TTL_S;
}

static void ui_sess_drop(const char *tok) {
    for (int i = 0; i < UI_SESS_MAX; i++)
        if (s_sess[i].tok[0] && ui_secret_equal(s_sess[i].tok, tok)) { memset(&s_sess[i], 0, sizeof(s_sess[i])); return; }
}
static void ui_sess_drop_all(void) { memset(s_sess, 0, sizeof(s_sess)); }

static bool ui_sess_valid(const char *tok) {
    int64_t now = ui_now_s();
    for (int i = 0; i < UI_SESS_MAX; i++)
        if (s_sess[i].tok[0] && s_sess[i].exp > now && ui_secret_equal(s_sess[i].tok, tok)) return true;
    return false;
}

/* Extrait la valeur du cookie de session de la requete. false si absent. */
static bool ui_cookie_get(httpd_req_t *r, char *out, size_t cap) {
    char c[256];
    size_t n = sizeof(c);
    if (httpd_req_get_cookie_val(r, "opfx_sess", c, &n) != ESP_OK) return false;
    strlcpy(out, c, cap);
    return true;
}

/* true si la requete est autorisee. Repond 401 (JSON) sinon, SANS en-tete
 * WWW-Authenticate : c'est precisement lui qui declencherait la popup native
 * du navigateur. L'UI intercepte le 401 et affiche sa propre page de login. */
static bool ui_auth_ok(httpd_req_t *r) {
    if (!s_ui_pass[0]) return true;   /* pas de mot de passe defini -> UI ouverte */

    char tok[UI_TOKEN_LEN + 1] = "";
    if (ui_cookie_get(r, tok, sizeof(tok)) && ui_sess_valid(tok)) return true;

    httpd_resp_set_status(r, "401 Unauthorized");
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"auth\"}");
    return false;
}

/* Valeur d'un en-tete, NULL s'il est absent (tronquee si trop longue : elle reste presente). */
static const char *hdr_or_null(httpd_req_t *r, const char *name, char *buf, size_t cap) {
    esp_err_t e = httpd_req_get_hdr_value_str(r, name, buf, cap);
    return (e == ESP_OK || e == ESP_ERR_HTTPD_RESULT_TRUNC) ? buf : NULL;
}

/* true si l'envoi est accepte. Un POST lance depuis la page d'un AUTRE site (CSRF : sans mot de
 * passe, une page piegee pouvait piloter le boitier) recoit 403 ; l'interface, une iframe dans Home
 * Assistant, Home Assistant en REST et les scripts passent comme avant. Regles : req_guard.h. */
static bool req_guard_ok(httpd_req_t *r) {
    if (r->method != HTTP_POST) return true;   /* une autre page ne peut pas lire les reponses */
    char sfs[24], origin[96], host[96];
    const char *f = hdr_or_null(r, "Sec-Fetch-Site", sfs, sizeof(sfs));
    const char *o = hdr_or_null(r, "Origin", origin, sizeof(origin));
    const char *h = hdr_or_null(r, "Host", host, sizeof(host));
    if (rg_write_ok(f, o, h)) return true;
    ESP_LOGW(TAG, "envoi refuse (autre site) : %s, Sec-Fetch-Site=%s Origin=%s Host=%s",
             r->uri, f ? f : "-", o ? o : "-", h ? h : "-");
    httpd_resp_set_status(r, "403 Forbidden");
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"origine\"}");
    return false;
}

/* Fichiers UI embarques COMPRESSES (tools/gzip_web.py, voir EMBED_FILES du CMakeLists). index.html, app.js et
 * style.css sont construits depuis ui/ (Vue, tools/build_ui.sh) : un seul fichier JavaScript, qui contient aussi
 * la detection de profil (pyramid-detect.js) et le QR de l'appairage cloud (qrcode-generator, MIT). */
extern const uint8_t index_html_start[] asm("_binary_index_html_gz_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_gz_end");
extern const uint8_t style_css_start[]  asm("_binary_style_css_gz_start");
extern const uint8_t style_css_end[]    asm("_binary_style_css_gz_end");
extern const uint8_t app_js_start[]     asm("_binary_app_js_gz_start");
extern const uint8_t app_js_end[]       asm("_binary_app_js_gz_end");
/* Ecran d'accueil du telephone : manifeste (compresse) et icone (PNG, deja compressee). */
extern const uint8_t manifest_start[]   asm("_binary_manifest_webmanifest_gz_start");
extern const uint8_t manifest_end[]     asm("_binary_manifest_webmanifest_gz_end");
extern const uint8_t profiles_json_start[] asm("_binary_profiles_json_gz_start");   /* table de profils de l'ecran "Ajouter un appareil" */
extern const uint8_t profiles_json_end[]   asm("_binary_profiles_json_gz_end");
extern const uint8_t icon_png_start[]   asm("_binary_icon_192_png_start");
extern const uint8_t icon_png_end[]     asm("_binary_icon_192_png_end");

/* ── Etat apprentissage ── */
static char           s_lbits[SH_BITS_LEN];
static uint32_t       s_lserial;
static uint8_t        s_lbtn;
static int8_t         s_lrssi;
static volatile bool  s_lready;
static volatile bool  s_lactive;

/* ── Capture télécommande pour enrôlement PFX (appui télécommande -> serial -> identité) ── */
static volatile bool     s_pcap_active, s_pcap_done;
static volatile int      s_pcap_rc, s_pcap_new, s_pcap_model;
static volatile uint32_t s_pcap_khz;   /* porteuse d'ecoute de la capture (enrol_tx_listen_khz), 0 = celle de la radio */
static volatile uint32_t s_pcap_remote;

static uint32_t bits_lsb(const char *b, int from, int len) {
    uint32_t v = 0;
    for (int i = 0; i < len; i++) if (b[from + i] == '1') v |= (1u << i);
    return v;
}

static int req_radio_idx(httpd_req_t *r);   /* ?radio=N (defini plus bas) */
static int s_learn_radio = 0;               /* radio ciblee par /api/learn/start (issue #95) */
static uint32_t s_learn_freq = 0;           /* frequence d'ecoute (0 = porteuse de la radio) : capture a la freq du profil de marque */

static void learn_task(void *arg) {
    (void)arg;
    char bits[SH_BITS_LEN];
    /* Ecoute dediee 15 s : on garde la PREMIERE trame confirmee, quel que soit le bouton.
     * C'est l'action choisie dans l'UI + le bouton physique presse qui determinent la
     * commande. Filtrer par valeur de bouton etait une erreur (codes reels differents de
     * ce qu'on supposait) : ca empechait d'apprendre stop et descente.
     * Confirmee par une 2e trame identique et complete (66 bits) : une trame isolee a bits
     * faux donnait un volet au serial ou a la commande corrompus (issue #39). */
    int n = radio_listen_confirmed_on_freq(s_learn_radio, s_learn_freq, 15000, bits, SH_BITS_LEN, true);
    if (n >= 66) {
        s_lrssi   = cc1101_get_rssi();
        strlcpy(s_lbits, bits, SH_BITS_LEN);
        s_lserial = bits_lsb(bits, 32, 28);
        s_lbtn    = (uint8_t)bits_lsb(bits, 60, 4);
        s_lready  = true;
        /* fait aussi apparaitre la trame captee dans le journal RF debug */
        shutters_on_rx(bits, s_lserial, s_lbtn, s_lrssi, bits_lsb(bits, 0, 32));
    }
    s_lactive = false;
    vTaskDelete(NULL);
}

/* ── Helpers HTTP ── */
/* Le boitier n'a rien a faire dans un moteur de recherche. Publie derriere un reverse-proxy, son
 * interface se fait indexer comme n'importe quel site (constate le 2026-12-09). L'en-tete est pose
 * sur chaque fichier de l'interface. Surtout PAS de robots.txt qui interdit l'exploration : un robot
 * qui ne lit plus la page ne voit plus cet en-tete, et une adresse deja indexee resterait dans les
 * resultats (documentation Google, « Block Search indexing with noindex »). */
#define NOINDEX_HEADER "X-Robots-Tag"
#define NOINDEX_VALUE  "noindex, nofollow"
/* Interface embarquee en gzip, envoyee telle quelle : le navigateur decompresse. ETag =
 * empreinte du firmware (app_elf_sha256) : tant qu'il ne change pas, la revalidation
 * (no-cache) recoit un 304 sans corps au lieu de toute l'interface ; apres une OTA,
 * l'empreinte change et la nouvelle interface arrive. */
static esp_err_t send_asset(httpd_req_t *r, const char *type, const uint8_t *s, const uint8_t *e, bool gz) {
    char etag[19], inm[24];
    const uint8_t *h = esp_app_get_description()->app_elf_sha256;
    etag[0] = '"';
    for (int i = 0; i < 8; i++) snprintf(etag + 1 + 2 * i, 3, "%02x", h[i]);
    etag[17] = '"'; etag[18] = 0;
    httpd_resp_set_hdr(r, "Cache-Control", "no-cache");   /* toujours revalider : pas d'UI perimee apres MAJ */
    httpd_resp_set_hdr(r, NOINDEX_HEADER, NOINDEX_VALUE);
    httpd_resp_set_hdr(r, "ETag", etag);
    if (httpd_req_get_hdr_value_str(r, "If-None-Match", inm, sizeof(inm)) == ESP_OK && !strcmp(inm, etag)) {
        httpd_resp_set_status(r, "304 Not Modified");
        return httpd_resp_send(r, NULL, 0);
    }
    httpd_resp_set_type(r, type);
    if (gz) httpd_resp_set_hdr(r, "Content-Encoding", "gzip");
    /* Un fichier envoye ferme sa connexion, et la fermeture attend que les donnees soient
     * parties (enable_so_linger, web_ui_start). Sans cela, httpd_resp_send rend la main des que
     * la reponse est DEPOSEE dans le tampon d'envoi TCP, et le serveur remplit aussitot celui de
     * la connexion suivante : un navigateur qui charge l'interface en ouvre 6, et plusieurs
     * tampons pleins (jusqu'a CONFIG_LWIP_TCP_SND_BUF_DEFAULT chacun, plus les tampons Wi-Fi
     * d'emission) coexistaient. Mesure du 2026-11-17 sur l'ATOM, cloud actif : les memes
     * fichiers creusaient le libre de 5 Ko demandes un par un, de 10 Ko demandes six a la fois. */
    httpd_resp_set_hdr(r, "Connection", "close");
    esp_err_t err = httpd_resp_send(r, (const char *)s, e - s);
    httpd_sess_trigger_close(r->handle, httpd_req_to_sockfd(r));
    return err;
}
static char *read_body_max(httpd_req_t *r, int max) {
    int len = r->content_len;
    if (len <= 0 || len > max) return NULL;
    char *buf = malloc(len + 1);
    if (!buf) return NULL;
    int got = 0;
    while (got < len) {
        int k = httpd_req_recv(r, buf + got, len - got);
        if (k <= 0) { free(buf); return NULL; }
        got += k;
    }
    buf[len] = 0;
    return buf;
}
static char *read_body(httpd_req_t *r) { return read_body_max(r, 8192); }
static const char *jstr(cJSON *o, const char *k) {
    cJSON *i = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(i) ? i->valuestring : NULL;
}
/* Parse une liste d'octets hexa tolerante aux espaces et a un prefixe 0x par octet ("00 01 BF", "0x02",
 * "01 43 00 00 80 D3"), telle que l'expose le status json. Sert a RELIRE un profil io edite dans le
 * panneau avance. Rend le nombre d'octets, -1 si invalide ou > max. */
static int hex_bytes(const char *s, uint8_t *out, int max) {
    if (!s) return -1;
    int n = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == ',') s++;
        if (!*s) break;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        if (!isxdigit((unsigned char)s[0])) return -1;
        char tok[3] = { s[0], 0, 0 };
        s++;
        if (isxdigit((unsigned char)*s)) { tok[1] = *s; s++; }
        if (n >= max) return -1;
        unsigned b; if (sscanf(tok, "%2x", &b) != 1) return -1;
        out[n++] = (uint8_t)b;
    }
    return n;
}

/* ── Handlers statiques ── */
static esp_err_t h_index(httpd_req_t *r) { return send_asset(r, "text/html",       index_html_start, index_html_end, true); }
static esp_err_t h_css  (httpd_req_t *r) { return send_asset(r, "text/css",        style_css_start,  style_css_end,  true); }
static esp_err_t h_js   (httpd_req_t *r) { return send_asset(r, "application/javascript", app_js_start, app_js_end, true); }
static esp_err_t h_manifest(httpd_req_t *r) { return send_asset(r, "application/manifest+json", manifest_start, manifest_end, true); }
static esp_err_t h_profiles(httpd_req_t *r) { return send_asset(r, "application/json", profiles_json_start, profiles_json_end, true); }
static esp_err_t h_icon (httpd_req_t *r) { return send_asset(r, "image/png",       icon_png_start,   icon_png_end,   false); }

/* Une reponse construite d'un bloc (cJSON) peut tomber pendant un pic de memoire passager :
 * on reessaie (SH_BUILD_RETRIES, shutters.h). */
static char *build_with_retry(char *(*build)(void)) {
    char *js = build();
    for (int t = 0; !js && t < SH_BUILD_RETRIES; t++) {
        vTaskDelay(pdMS_TO_TICKS(SH_BUILD_RETRY_MS));
        js = build();
    }
    return js;
}

/* ── /api/status ── */
static esp_err_t status_emit(const char *buf, size_t len, void *ctx) {
    return httpd_resp_send_chunk((httpd_req_t *)ctx, buf, (ssize_t)len);
}
static esp_err_t h_status(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = shutters_status_stream(status_emit, r);
    /* En echec, pas de morceau final : la connexion tombe, et l'UI voit une requete en echec,
     * pas un JSON tronque qui aurait l'air complet. */
    if (e != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(r, NULL, 0);
}

/* ── /api/shutter ── */
static esp_err_t h_shutter(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *id = jstr(j, "id"), *cmd = jstr(j, "cmd");
    cJSON *val = cJSON_GetObjectItem(j, "value");
    int rc = (id && cmd) ? shutters_cmd_synced(id, cmd, val ? (int)val->valuedouble : 0) : -1;
    cJSON_Delete(j);
    char resp[56];
    snprintf(resp, sizeof(resp), "{\"ok\":%d,\"busy\":%d,\"tx_marc\":%d}", rc == 0 ? 1 : 0, rc == SH_CMD_BUSY ? 1 : 0, g_tx_marc);
    httpd_resp_sendstr(r, resp);
    return ESP_OK;
}

/* ── /api/volet/delete : supprime un volet (permet de reapprendre proprement) ── */
static esp_err_t h_volet_delete(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    int rc = shutters_delete_volet(jstr(j, "id"));
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}

/* ── /api/volet/rename : {"id":"ancien","name":"nouveau"} -> change l'id + met a jour les references.
 * -4 = nom deja pris (on le signale pour un message clair cote UI). ── */
static esp_err_t h_volet_rename(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    int rc = shutters_rename_volet(jstr(j, "id"), jstr(j, "name"));
    cJSON_Delete(j);
    if (rc == -4) { httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"exists\"}"); return ESP_OK; }
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}

/* ── /api/volet/type : {"id":"...","type":N} -> corrige le dev_type d'un appareil existant.
 * Repare un type mal attribue (volet/portail) sans reenroler : identite, compteur, captures conserves. */
static esp_err_t h_volet_type(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    cJSON *ty = cJSON_GetObjectItem(j, "type");
    int rc = shutters_set_type(jstr(j, "id"), ty ? (uint8_t)cJSON_GetNumberValue(ty) : 0);
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}

/* ── /api/learn/start + /poll ── */
static esp_err_t h_learn_start(httpd_req_t *r) {
    char *body = read_body(r); if (body) free(body);   /* le corps {action} n'est plus utilise cote firmware */
    if (!s_lactive) {
        s_learn_radio = req_radio_idx(r);
        s_learn_freq = 0;   /* ?freq_khz=N : ecouter a la frequence de l'appareil/profil (Eveno 868330 vs Profalux 868425) */
        char q[96], v[12];
        if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK &&
            httpd_query_key_value(q, "freq_khz", v, sizeof v) == ESP_OK)
            s_learn_freq = (uint32_t)strtoul(v, NULL, 10);
        s_lready = false; s_lactive = true;
        xTaskCreate(learn_task, "learn", 4096, NULL, 6, NULL);
    }
    httpd_resp_sendstr(r, "{\"ok\":1}");
    return ESP_OK;
}
static esp_err_t h_learn_poll(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    if (!s_lready) { httpd_resp_sendstr(r, "{}"); return ESP_OK; }
    char out[SH_BITS_LEN + 96];
    snprintf(out, sizeof(out), "{\"bits\":\"%s\",\"serial\":\"0x%07X\",\"button\":\"%X\",\"rssi\":%d}",
             s_lbits, (unsigned)s_lserial, s_lbtn, s_lrssi);
    httpd_resp_sendstr(r, out);
    return ESP_OK;
}
static esp_err_t h_learn_assign(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    int rc = shutters_learn_assign(jstr(j, "id"), jstr(j, "action"), jstr(j, "bits"));
    cJSON_Delete(j); s_lready = false;
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}
static esp_err_t h_learn_reassign(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    int rc = shutters_reassign(jstr(j, "id"), jstr(j, "from"), jstr(j, "to"));
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}
static esp_err_t h_learn_adopt(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *hs = jstr(j, "hop");
    uint32_t hop = hs ? (uint32_t)strtoul(hs, NULL, 16) : 0;
    int rc = shutters_adopt(jstr(j, "id"), jstr(j, "action"), jstr(j, "serial"), hop);
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}

static esp_err_t h_rf_replay(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *hs = jstr(j, "hop");
    uint32_t hop = hs ? (uint32_t)strtoul(hs, NULL, 16) : 0;
    int rc = shutters_replay_frame(jstr(j, "serial"), hop);
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}

/* ── /api/calibrate + /api/remote ── */
static esp_err_t h_calibrate(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    int rc = shutters_calibrate(jstr(j, "id"),
        (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "travel_up_ms")),
        (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "travel_down_ms")));
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}
static esp_err_t h_orientation(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    cJSON *ori = cJSON_GetObjectItem(j, "orientation");
    int rc = shutters_set_orientation(jstr(j, "id"), ori ? (int)cJSON_GetNumberValue(ori) : -1);
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}
/* /api/volet/txparams : edition PAR APPAREIL de la porteuse, du TE, du bit de repetition et du RMT
 * (etage 2, issue #111 ; panneau avance). freq_khz/te_us a 0 = heriter du defaut ; tx_rpt/tx_rmt =
 * tri-etat (0 heriter, 1 off, 2 on). Chaque appareil garde SES valeurs : en regler un ne touche aucun
 * autre, meme sur la meme radio (c'est le correctif du bug "ajouter de l'Eveno casse le Profalux"). */
static esp_err_t h_volet_txparams(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    cJSON *fk = cJSON_GetObjectItem(j, "freq_khz");
    cJSON *tu = cJSON_GetObjectItem(j, "te_us");
    cJSON *xp = cJSON_GetObjectItem(j, "tx_rpt");
    cJSON *xm = cJSON_GetObjectItem(j, "tx_rmt");
    cJSON *fb = cJSON_GetObjectItem(j, "frame_bits");
    int rc = shutters_set_tx_params(jstr(j, "id"),
        cJSON_IsNumber(fk) ? (uint32_t)fk->valuedouble : 0,
        cJSON_IsNumber(tu) ? (uint32_t)tu->valuedouble : 0,
        cJSON_IsNumber(xp) ? (int)xp->valuedouble : -1,
        cJSON_IsNumber(xm) ? (int)xm->valuedouble : -1,
        cJSON_IsNumber(fb) ? (int)fb->valuedouble : 0,
        jstr(j, "marque"));
    /* Edition du profil io capte (panneau avance : voir ET modifier). Applique seulement si des champs io
     * sont presents (reconnu par io_target, que seul un volet io expose). Tout vient des champs hexa edites,
     * rien en dur ; io_store_set valide les longueurs et conserve cle + compteur. */
    const char *iot = jstr(j, "io_target");
    if (rc == 0 && iot) {
        io_profile_t p; memset(&p, 0, sizeof p);
        static const struct { const char *k; io_action_t a; } pay[IO_ACTION_COUNT] = {
            { "io_payload_up", IO_ACTION_UP }, { "io_payload_stop", IO_ACTION_STOP }, { "io_payload_down", IO_ACTION_DOWN } };
        uint8_t tmp[IO_PROFILE_PAYLOAD_MAX]; int k;
        bool ok = hex_bytes(iot, p.cmd_target, 3) == 3
               && hex_bytes(jstr(j, "io_enroll"), p.enroll_target, 3) == 3;
        for (int i = 0; ok && i < IO_ACTION_COUNT; i++) {
            k = hex_bytes(jstr(j, pay[i].k), tmp, IO_PROFILE_PAYLOAD_MAX);
            if (k <= 0) { ok = false; break; }
            memcpy(p.payload[pay[i].a], tmp, (size_t)k);
            p.payload_len[pay[i].a] = (uint8_t)k;
        }
        if (ok && (ok = hex_bytes(jstr(j, "io_low_power"),   tmp, 1) == 1)) p.low_power   = tmp[0];
        if (ok && (ok = hex_bytes(jstr(j, "io_man_id"),      tmp, 1) == 1)) p.man_id      = tmp[0];
        if (ok && (ok = hex_bytes(jstr(j, "io_pair_status"), tmp, 1) == 1)) p.pair_status = tmp[0];
        if (!ok || shutters_set_io_profile(jstr(j, "id"), &p) != 0) rc = -1;
    }
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}
/* /api/volet/order : {"ids":["id1","id2",...]} dans l'ordre d'affichage voulu.
 * Purement cosmetique : ne touche ni la radio, ni le pilotage, ni les topics HA. */
static esp_err_t h_volet_order(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    /* Tous les volets : un tampon de 384 octets (l'ancien SH_MEMBERS_LEN)
     * tronquait la liste en silence au-dela, et les volets coupes repassaient
     * a order = -1 (renvoyes en fin d'affichage). */
    char csv[SH_MAX_VOLETS * SH_ID_LEN + 1] = ""; int p = 0;
    cJSON *ids = cJSON_GetObjectItem(j, "ids"), *it;
    if (cJSON_IsArray(ids)) cJSON_ArrayForEach(it, ids) {
        const char *s = cJSON_GetStringValue(it);
        if (s && *s && p < (int)sizeof(csv) - 1)
            p += snprintf(csv + p, sizeof(csv) - p, "%s%s", p ? "," : "", s);
    }
    int rc = shutters_set_order(csv);
    cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
}

static esp_err_t h_remote(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    int rc = shutters_remote_name(jstr(j, "serial"), jstr(j, "name") ?: "");
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0,\"err\":\"liste des telecommandes pleine\"}");
    return ESP_OK;
}
/* ── /api/remote/ignore et /api/remote/unignore : {"serial":"0x..."} ── */
static esp_err_t h_remote_ignore(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *why = NULL;
    int rc = shutters_ignore_remote(jstr(j, "serial"), &why);
    cJSON_Delete(j);
    if (rc != 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, why ? why : "refus");
    httpd_resp_sendstr(r, "{\"ok\":1}");
    return ESP_OK;
}
static esp_err_t h_remote_unignore(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    int rc = shutters_unignore_remote(jstr(j, "serial"));
    cJSON_Delete(j);
    httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
    return ESP_OK;
}
/* ── /api/remote/create_volet : {"serial":"0x...","name":"..."} -> {"ok":1,"learned":"up,stop,down"} ── */
static esp_err_t h_remote_create_volet(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    char learned[24]; const char *why = NULL;
    int rc = shutters_create_volet_from_remote(jstr(j, "name"), jstr(j, "serial"), learned, sizeof(learned), &why);
    cJSON_Delete(j);
    if (rc != 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, why ? why : "refus");
    char out[64]; snprintf(out, sizeof(out), "{\"ok\":1,\"learned\":\"%s\"}", learned);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, out);
    return ESP_OK;
}
/* ── /api/remote/attach : {"serial":"0x...","id":"..."} -> {"ok":1,"learned":"up,stop,down"} ──
 * Associe une telecommande captee a un volet enrole EXISTANT, pour suivre sa position (issue #159). */
static esp_err_t h_remote_attach(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    char learned[24]; const char *why = NULL;
    int rc = shutters_attach_remote(jstr(j, "id"), jstr(j, "serial"), learned, sizeof(learned), &why);
    cJSON_Delete(j);
    if (rc != 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, why ? why : "refus");
    char out[64]; snprintf(out, sizeof(out), "{\"ok\":1,\"learned\":\"%s\"}", learned);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, out);
    return ESP_OK;
}
/* ── /api/remote/delete : {"serial":"0x..."} ; refuse (400 + raison) si un volet s'en sert ── */
static esp_err_t h_remote_delete(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *why = NULL;
    int rc = shutters_delete_remote(jstr(j, "serial"), &why);
    cJSON_Delete(j);
    if (rc != 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, why ? why : "refus");
    httpd_resp_sendstr(r, "{\"ok\":1}");
    return ESP_OK;
}

/* ── /api/config : Wi-Fi + MQTT + nom (namespace NVS "cfg", lu par main.c) ── */
static void cfg_get(nvs_handle_t h, const char *k, char *out, size_t cap) {
    size_t sz = cap; out[0] = 0; nvs_get_str(h, k, out, &sz);
}
/* Champ absent accepte ; les valeurs presentes doivent etre des entiers bornes. */
static bool json_integer(const cJSON *v, double low, double high) {
    return !v || (cJSON_IsNumber(v) && v->valuedouble >= low && v->valuedouble <= high &&
                  v->valuedouble == (int64_t)v->valuedouble);
}
static esp_err_t h_config_get(httpd_req_t *r) {
    char dev[32] = "", ssid[33] = "", uri[160] = "", user[128] = "", pass[256] = "";
    uint8_t logf = 0, dbg = 0, rg = 0x27, obey = 1;
    uint32_t txte = TX_TE_DEFAULT_US;
    uint8_t rprof = RADIO_PROFILE_DEFAULT;
    uint32_t fcustom = 0;
    int32_t io_offset = 0;
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
        cfg_get(h, "device", dev, sizeof(dev)); cfg_get(h, "wifi_ssid", ssid, sizeof(ssid));
        cfg_get(h, "mqtt_uri", uri, sizeof(uri)); cfg_get(h, "mqtt_user", user, sizeof(user));
        cfg_get(h, "mqtt_pass", pass, sizeof(pass));   /* longueur seulement, JAMAIS renvoye en clair */
        nvs_get_u8(h, "log_frames", &logf);
        nvs_get_u8(h, "mqtt_obey", &obey);
        nvs_get_u8(h, "debug", &dbg);
        uint8_t tmp; if (nvs_get_u8(h, "rx_gain", &tmp) == ESP_OK && tmp) rg = tmp;
        uint32_t t; if (nvs_get_u32(h, "te_tx", &t) == ESP_OK && t) txte = t;
        nvs_get_u8(h, "radio_prof", &rprof);
        nvs_get_u32(h, "freq_khz", &fcustom);
        nvs_get_i32(h, "io_offset", &io_offset);
        nvs_close(h);
    }
    char out[960];   /* 900 jusqu'a l'option de l'ecran : 60 octets de plus pour elle */
    /* ui_auth : etat de la protection (jamais le mot de passe lui-meme, meme tronque).
     * Certificats TLS : on ne renvoie que leur longueur, jamais le contenu (surtout la cle). */
    snprintf(out, sizeof(out),
             "{\"device\":\"%s\",\"wifi_ssid\":\"%s\",\"mqtt_uri\":\"%s\",\"mqtt_user\":\"%s\","
             "\"mqtt_user_len\":%d,\"mqtt_pass_len\":%d,\"log_frames\":%d,\"mqtt_obey\":%d,\"debug\":%d,\"rx_gain\":%d,\"tx_te\":%u,"
             "\"mqtt_ca_len\":%u,\"mqtt_cert_len\":%u,\"mqtt_key_len\":%u,\"ui_auth\":%d,"
             "\"radio_profile\":\"%s\",\"freq_custom_khz\":%u,\"freq_khz\":%u,\"band_low_khz\":%u,\"band_high_khz\":%u,\"io_freq_offset_khz\":%ld}",
             dev, ssid, uri, user, (int)strlen(user), (int)strlen(pass), logf ? 1 : 0, obey ? 1 : 0, dbg ? 1 : 0, rg, (unsigned)txte,
             (unsigned)mqtt_cert_len("ca"), (unsigned)mqtt_cert_len("cert"), (unsigned)mqtt_cert_len("key"),
             s_ui_pass[0] ? 1 : 0,
             radio_profile_name((radio_profile_t)rprof), (unsigned)fcustom, (unsigned)cc1101_get_freq_khz(),
             (unsigned)CC1101_BAND_LOW_KHZ, (unsigned)CC1101_BAND_HIGH_KHZ, (long)io_offset);
    memset(pass, 0, sizeof(pass));   /* on n'oublie pas d'effacer le mdp de la pile */
    {   /* nom mDNS du boitier (<nom>.local) : affiche avant le redemarrage sur le reseau domestique */
        size_t k = strlen(out);
        char dflt[33] = ""; size_t dsz = sizeof(dflt); nvs_handle_t hh;   /* nom fige au 1er demarrage */
        if (nvs_open("cfg", NVS_READONLY, &hh) == ESP_OK) { nvs_get_str(hh, "mdns_host", dflt, &dsz); nvs_close(hh); }
        if (k > 0 && k + 96 < sizeof(out)) snprintf(out + k - 1, sizeof(out) - k + 1, ",\"mdns_host\":\"%s\",\"mdns_default\":\"%s\"}",
                                                     wifi_bridge_hostname(), dflt);
    }
    {   /* la carte a un mikroBUS : l'interface ne montre le choix d'une Click que la */
        size_t k = strlen(out);
        if (k > 0 && k + 24 < sizeof(out)) snprintf(out + k - 1, sizeof(out) - k + 1, ",\"display_available\":%d}", BOARD_HAS_MIKROBUS);
    }
    {   /* verification de mise a jour automatique : ajoutee en fin d'objet */
        size_t k = strlen(out);
        if (k > 0 && k + 24 < sizeof(out)) snprintf(out + k - 1, sizeof(out) - k + 1, ",\"update_auto\":%d}", shutters_get_update_auto() ? 1 : 0);
    }
    /* Bit de repetition et RMT ne sont plus des reglages GLOBAUX (issue #111) : ils vivent PAR
     * APPAREIL (fiche du volet, panneau avance). Plus exposes ici. */
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, out);
    return ESP_OK;
}
static void cfg_set_if(nvs_handle_t h, cJSON *j, const char *field, const char *key) {
    const char *v = jstr(j, field);
    if (v) nvs_set_str(h, key, v);
}
/* La config peut porter les 3 certificats TLS (jusqu'a 2 Ko chacun) : le corps depasse alors
 * la limite par defaut de read_body. On prend une limite dediee plus large, sinon la requete
 * est rejetee avant d'ecrire quoi que ce soit. */
#define CONFIG_MAX_BODY (16 * 1024)
static esp_err_t h_config_post(httpd_req_t *r) {
    char *body = read_body_max(r, CONFIG_MAX_BODY); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    cJSON *io_offset = cJSON_GetObjectItem(j, "io_freq_offset_khz");
    if (!json_integer(io_offset, -100, 100)) {
        cJSON_Delete(j);
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "io_freq_offset_khz : entier de -100 a 100");
    }
    /* Reglages d'une radio SECONDAIRE (issue #95) : champ "radio" >= 1. Chemin dedie, cles NVS
     * indexees (rprofN, rfreqN, rxgN, rteN, rrptN, rrmtN), applique a CETTE puce. La radio 0 garde
     * le chemin historique (cles plates) ci-dessous. Chaque frequence est bornee par la bande de SA
     * radio. */
    cJSON *radj = cJSON_GetObjectItem(j, "radio");
    if (cJSON_IsNumber(radj) && radj->valuedouble >= 1) {
        if (io_offset) {
            cJSON_Delete(j);
            return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "io_freq_offset_khz est un reglage systeme : sans champ radio");
        }
        int idx = (int)radj->valuedouble;
        if (idx >= cc1101_radio_count()) { cJSON_Delete(j); return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "radio inconnue"); }
        uint32_t low = 0, high = 0; cc1101_radio_info(idx, NULL, NULL, NULL, &low, &high, NULL, NULL);
        nvs_handle_t rh;
        if (nvs_open("cfg", NVS_READWRITE, &rh) != ESP_OK) { cJSON_Delete(j); return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "nvs"); }
        char k[24];
        uint32_t khz = 0; const uint32_t *pkhz = NULL;
        const char *rpname = jstr(j, "radio_profile");
        if (rpname) {
            int prof = radio_profile_from_name(rpname);
            uint32_t fcustom = 0; cJSON *fj = cJSON_GetObjectItem(j, "freq_khz");
            if (prof == RADIO_PROFILE_CUSTOM && cJSON_IsNumber(fj) && fj->valuedouble > 0) fcustom = (uint32_t)fj->valuedouble;
            if (!radio_profile_resolve(prof, fcustom, low, high, &khz)) {
                nvs_close(rh); cJSON_Delete(j);
                return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, prof < 0 ? "radio_profile inconnu" : "freq_khz hors de la plage de cette radio");
            }
            snprintf(k, sizeof k, "rprof%d", idx); nvs_set_u8(rh, k, (uint8_t)prof);
            if (prof == RADIO_PROFILE_CUSTOM) { snprintf(k, sizeof k, "rfreq%d", idx); nvs_set_u32(rh, k, fcustom); }
            pkhz = &khz;
        }
        uint8_t rxg = 0; const uint8_t *prxg = NULL; cJSON *rgj = cJSON_GetObjectItem(j, "rx_gain");
        if (cJSON_IsNumber(rgj)) { rxg = (uint8_t)rgj->valuedouble; snprintf(k, sizeof k, "rxg%d", idx); nvs_set_u8(rh, k, rxg); prxg = &rxg; }
        uint32_t te = 0; const uint32_t *pte = NULL; cJSON *tj = cJSON_GetObjectItem(j, "tx_te");
        if (cJSON_IsNumber(tj)) { te = (uint32_t)tj->valuedouble; snprintf(k, sizeof k, "rte%d", idx); nvs_set_u32(rh, k, te); pte = &te; }
        int rpt = 0; const int *prpt = NULL; cJSON *rpj = cJSON_GetObjectItem(j, "tx_repeat_bit");
        if (cJSON_IsBool(rpj) || cJSON_IsNumber(rpj)) { rpt = (cJSON_IsTrue(rpj) || (cJSON_IsNumber(rpj) && rpj->valuedouble != 0)); snprintf(k, sizeof k, "rrpt%d", idx); nvs_set_u8(rh, k, (uint8_t)rpt); prpt = &rpt; }
        int rmt = 0; const int *prmt = NULL; cJSON *rmj = cJSON_GetObjectItem(j, "tx_rmt");
        if (cJSON_IsBool(rmj) || cJSON_IsNumber(rmj)) { rmt = (cJSON_IsTrue(rmj) || (cJSON_IsNumber(rmj) && rmj->valuedouble != 0)); snprintf(k, sizeof k, "rrmt%d", idx); nvs_set_u8(rh, k, (uint8_t)rmt); prmt = &rmt; }
        nvs_commit(rh); nvs_close(rh);
        int ap = radio_apply(idx, pkhz, prxg, pte, prpt, prmt);
        bool rb = cJSON_IsTrue(cJSON_GetObjectItem(j, "reboot"));
        cJSON_Delete(j);
        char resp[80];
        snprintf(resp, sizeof resp, "{\"ok\":1,\"radio\":%d,\"radio_applied\":%d}", idx, ap == 0 ? 1 : 0);
        httpd_resp_set_type(r, "application/json"); httpd_resp_sendstr(r, resp);
        if (rb) { vTaskDelay(pdMS_TO_TICKS(500)); esp_restart(); }
        return ESP_OK;
    }
    nvs_handle_t h;
    /* Profil radio : valide AVANT toute ecriture, pour qu'une requete refusee ne change rien.
     * radio_profile = "profalux" | "eveno" | "custom" ; freq_khz n'est lu que pour "custom". */
    int rprof = -1; uint32_t rcustom = 0, rkhz = 0;
    const char *rpname = jstr(j, "radio_profile");
    if (rpname) {
        rprof = radio_profile_from_name(rpname);
        cJSON *fj = cJSON_GetObjectItem(j, "freq_khz");
        if (rprof == RADIO_PROFILE_CUSTOM && cJSON_IsNumber(fj) && fj->valuedouble > 0) rcustom = (uint32_t)fj->valuedouble;
        if (!radio_profile_resolve(rprof, rcustom, CC1101_BAND_LOW_KHZ, CC1101_BAND_HIGH_KHZ, &rkhz)) {
            cJSON_Delete(j);
            return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST,   /* l'enum, pas 400 : 400 litteral sort en 500 */
                                       rprof < 0 ? "radio_profile inconnu" : "freq_khz hors de la plage de la carte");
        }
    }
    int radio_ok = -2;   /* -2 = profil non demande, 0 = applique, -1 = non pris par la radio */
    cloud_certs_result_t certs = CLOUD_CERTS_SAVED;   /* certificats MQTT locaux : autre chose = pas de redemarrage */
    if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) {
        if (io_offset) {
            esp_err_t e = nvs_set_i32(h, "io_offset", (int32_t)io_offset->valuedouble);
            if (e == ESP_OK) e = nvs_commit(h);
            if (e == ESP_OK) io_radio_set_freq_offset((int32_t)io_offset->valuedouble);
            if (e != ESP_OK) {
                nvs_close(h); cJSON_Delete(j);
                return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "io_freq_offset_khz non enregistre (NVS)");
            }
        }
        cfg_set_if(h, j, "device", "device");
        cfg_set_if(h, j, "wifi_ssid", "wifi_ssid"); cfg_set_if(h, j, "wifi_pass", "wifi_pass");
        /* Certificats TLS mqtts : ecrits en NVS (namespace dedie). Champ absent = inchange,
         * chaine vide = efface (l'UI n'envoie que ce qui change, comme le mot de passe).
         * ⚠️ En tout ou rien (certs_replace) : par-dessus l'ancien, une NVS presque pleine refusait
         * le nouveau sans bruit et la reponse disait ok (mesure du 2026-12-01 sur l'ATOM). */
        { static const char *const FIELD[MQTT_LOCAL_CERT_SLOTS] = {
              [MQTT_LOCAL_CA] = "mqtt_ca", [MQTT_LOCAL_CERT] = "mqtt_cert", [MQTT_LOCAL_KEY] = "mqtt_key" };
          const char *slots[MQTT_LOCAL_CERT_SLOTS], *pems[MQTT_LOCAL_CERT_SLOTS], *v; int n = 0;
          for (int i = 0; i < MQTT_LOCAL_CERT_SLOTS; i++)
              if ((v = jstr(j, FIELD[i]))) { slots[n] = MQTT_LOCAL_CERT_SLOT[i]; pems[n++] = v; }
          if (n) certs = certs_replace(nvs_cert_store(), slots, pems, n); }
        /* Le reste du MQTT ne s'enregistre qu'avec ses certificats : un refus laisse la configuration
         * MQTT d'avant entiere, adresse et certificats compris (revue Codex #165). */
        if (certs == CLOUD_CERTS_SAVED) {
            cfg_set_if(h, j, "mqtt_uri", "mqtt_uri"); cfg_set_if(h, j, "mqtt_user", "mqtt_user");
            cfg_set_if(h, j, "mqtt_pass", "mqtt_pass");
            { char uri[160] = ""; size_t sz = sizeof uri;   /* l'URI retenue, changee ou non par cette requete */
              if (nvs_get_str(h, "mqtt_uri", uri, &sz) != ESP_OK) uri[0] = 0;
              mqtt_local_certs_drop_if_unused(uri); }
        }
        cJSON *lf = cJSON_GetObjectItem(j, "log_frames");
        if (cJSON_IsBool(lf) || cJSON_IsNumber(lf)) {
            uint8_t on = cJSON_IsTrue(lf) || (cJSON_IsNumber(lf) && lf->valuedouble != 0);
            nvs_set_u8(h, "log_frames", on);
            shutters_set_log_frames(on);   /* prise en compte immediate (le RX permanent s'active au reboot) */
        }
        cJSON *mo = cJSON_GetObjectItem(j, "mqtt_obey");
        if (cJSON_IsBool(mo) || cJSON_IsNumber(mo)) {
            uint8_t on = cJSON_IsTrue(mo) || (cJSON_IsNumber(mo) && mo->valuedouble != 0);
            nvs_set_u8(h, "mqtt_obey", on);
            shutters_set_mqtt_obey(on);   /* prise en compte immediate */
        }
        cJSON *dbg = cJSON_GetObjectItem(j, "debug");
        if (cJSON_IsBool(dbg) || cJSON_IsNumber(dbg)) {
            uint8_t on = cJSON_IsTrue(dbg) || (cJSON_IsNumber(dbg) && dbg->valuedouble != 0);
            nvs_set_u8(h, "debug", on);
            cc1101_set_rx_debug(on);   /* switch DEBUG console : prise en compte immediate */
        }
        cJSON *ckj = cJSON_GetObjectItem(j, CLICK_NVS_KEY);
        if (cJSON_IsString(ckj) && oic_choice_ok(ckj->valuestring)) {
            nvs_set_str(h, CLICK_NVS_KEY, ckj->valuestring);
            click_apply(ckj->valuestring);
        }
        cJSON *uaj = cJSON_GetObjectItem(j, "update_auto");
        if (cJSON_IsBool(uaj) || cJSON_IsNumber(uaj)) {
            uint8_t on = cJSON_IsTrue(uaj) || (cJSON_IsNumber(uaj) && uaj->valuedouble != 0);
            nvs_set_u8(h, "upd_auto", on);
            shutters_set_update_auto(on);   /* prise en compte au prochain cycle */
        }
        /* Bit de repetition et RMT : retires d'ici (issue #111). Ces options vivent PAR APPAREIL
         * (fiche du volet), posees a l'enrolement depuis le profil et editables au panneau avance.
         * L'ancien global NVS tx_rpt/tx_rmt n'est plus ecrit ici ; il reste lu une fois par la
         * migration (shutters.c migrate_tx_overrides) pour que les appareils deja enroles gardent
         * leur comportement, puis il n'a plus d'effet. */
        cJSON *rgj = cJSON_GetObjectItem(j, "rx_gain");
        if (cJSON_IsNumber(rgj)) {
            uint8_t rg = (uint8_t)rgj->valuedouble;   /* AGCCTRL2 : plafond de gain RX */
            nvs_set_u8(h, "rx_gain", rg);
            cc1101_set_rx_gain(rg);    /* pris en compte a la prochaine fenetre d'ecoute */
        }
        cJSON *tj = cJSON_GetObjectItem(j, "tx_te");
        if (cJSON_IsNumber(tj)) {
            uint32_t te = (uint32_t)tj->valuedouble;  /* TE d'emission (us) */
            nvs_set_u32(h, "te_tx", te);
            cc1101_set_tx_te(te);      /* pris en compte a la prochaine emission */
        }
        if (rprof >= 0) {
            nvs_set_u8(h, "radio_prof", (uint8_t)rprof);
            if (rprof == RADIO_PROFILE_CUSTOM) nvs_set_u32(h, "freq_khz", rcustom);
            radio_ok = radio_set_freq_khz(rkhz);   /* immediat, sans reboot */
            ESP_LOGI(TAG, "profil radio %s : %u kHz%s", radio_profile_name((radio_profile_t)rprof),
                     (unsigned)rkhz, radio_ok == 0 ? "" : " (NON pris par la radio)");
        }
        /* Mot de passe de l'UI. Trois cas DISTINCTS, d'ou le test sur cJSON_IsString
         * plutot que sur jstr() : champ ABSENT = on ne touche a rien (tout POST de
         * config ne doit pas effacer le mot de passe) ; chaine VIDE = desactivation
         * explicite demandee depuis l'UI ; sinon = nouveau mot de passe. */
        cJSON *up = cJSON_GetObjectItem(j, "ui_pass");
        if (cJSON_IsString(up)) {
            const char *v = up->valuestring;
            if (!v[0]) {
                nvs_erase_key(h, "ui_pass");   /* vide -> protection desactivee */
                ESP_LOGW(TAG, "mot de passe UI EFFACE : interface de nouveau ouverte");
            } else if (strlen(v) < UI_PASS_MAX) {
                nvs_set_str(h, "ui_pass", v);
                ESP_LOGW(TAG, "mot de passe UI defini : /api/* protege");
            }
            nvs_commit(h);
            ui_auth_reload();   /* prise en compte immediate, sans reboot */
            /* Tout changement de mot de passe invalide les sessions ouvertes :
             * sinon un navigateur deja connecte garderait l'acces alors que le
             * mot de passe qui l'avait autorise n'existe plus. */
            ui_sess_drop_all();
        }
        nvs_commit(h); nvs_close(h);
    } else if (io_offset) {
        cJSON_Delete(j);
        return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "nvs");
    }
    bool reboot = cJSON_IsTrue(cJSON_GetObjectItem(j, "reboot"));
    cJSON_Delete(j);
    /* ⚠️ Refus et perte ne se confondent pas : apres une perte, les anciens certificats ne sont plus
     * la, l'interface doit le dire pour qu'on les recolle (revue Codex #165). */
    if (certs != CLOUD_CERTS_SAVED) {
        char e[64]; snprintf(e, sizeof e, "{\"ok\":0,\"err\":\"%s\"}", cloud_certs_word(certs));
        return httpd_resp_sendstr(r, e);
    }
    if (radio_ok == -2) httpd_resp_sendstr(r, "{\"ok\":1}");
    else {
        char resp[64];
        snprintf(resp, sizeof(resp), "{\"ok\":1,\"radio_applied\":%d,\"freq_khz\":%u}",
                 radio_ok == 0 ? 1 : 0, (unsigned)cc1101_get_freq_khz());
        httpd_resp_sendstr(r, resp);
    }
    if (reboot) { vTaskDelay(pdMS_TO_TICKS(500)); esp_restart(); }
    return ESP_OK;
}

/* ── /api/frames : export du dataset slide (par telecommande : {hop, button, t} par trame), chunke.
 * hop = ciphertext C (brut) ; button + t (ordre = compteur) permettent de reconstruire le plaintext P. ── */
/* Par tranches de FRAMES_CHUNK : un tampon de tout le dataset d'une telecommande
 * (1024 trames, 12 Ko) restait reserve en permanence pour cet export manuel. */
#define FRAMES_CHUNK 64
static esp_err_t h_frames(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    httpd_resp_set_hdr(r, "Content-Disposition", "attachment; filename=openprofalux-trames.json");
    dframe_t fbuf[FRAMES_CHUNK];
    char serial[SH_SERIAL_LEN], name[SH_ID_LEN], line[600];
    httpd_resp_sendstr_chunk(r, "{\"trames\":{");
    int nr = shutters_remote_count();
    for (int i = 0; i < nr; i++) {
        int nh = shutters_remote_dump(i, 0, serial, sizeof(serial), name, sizeof(name), fbuf, FRAMES_CHUNK);
        if (nh < 0) continue;
        int p = snprintf(line, sizeof(line), "%s\"%s\":{\"name\":\"%s\",\"count\":%d,\"frames\":[",
                         i ? "," : "", serial, name, nh);
        httpd_resp_send_chunk(r, line, p);
        for (int from = 0; from < nh; from += FRAMES_CHUNK) {
            int tot = from ? shutters_remote_dump(i, from, serial, sizeof(serial), name, sizeof(name), fbuf, FRAMES_CHUNK) : nh;
            int m = (tot < nh ? tot : nh) - from; if (m > FRAMES_CHUNK) m = FRAMES_CHUNK;
            if (m <= 0) break;   /* dataset vide entre-temps (restauration) */
            for (int k = 0; k < m; ) {
                p = 0;
                while (k < m && p < (int)sizeof(line) - 64) {
                    p += snprintf(line + p, sizeof(line) - p, "%s{\"hop\":\"0x%08X\",\"button\":\"0x%X\",\"t\":%u}",
                                  from + k ? "," : "", (unsigned)fbuf[k].hop, fbuf[k].button, (unsigned)fbuf[k].t);
                    k++;
                }
                httpd_resp_send_chunk(r, line, p);
            }
        }
        httpd_resp_sendstr_chunk(r, "]}");
    }
    httpd_resp_sendstr_chunk(r, "}}");
    httpd_resp_send_chunk(r, NULL, 0);
    return ESP_OK;
}

/* ── /api/rf?offset=&limit= : trames du ring triees par date (recentes d'abord), paginees ── */
static esp_err_t h_rf(httpd_req_t *req) {
    int offset = 0, limit = 50;
    char q[80], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "offset", v, sizeof(v)) == ESP_OK) offset = atoi(v);
        if (httpd_query_key_value(q, "limit", v, sizeof(v)) == ESP_OK) limit = atoi(v);
    }
    if (limit < 1) limit = 1;
    if (limit > 100) limit = 100;
    if (offset < 0) offset = 0;
    /* Tri par date de tout le ring (il peut etre desordonne apres repeuplement MQTT), mais
     * seule la page demandee est copiee : shutters_rf_page. Plus de tableau statique de
     * 24 Ko pour les 1000 trames, dont 100 au plus etaient renvoyees. */
    shutters_rf_item_t *items = malloc((size_t)limit * sizeof(*items));
    for (int t = 0; !items && t < SH_BUILD_RETRIES; t++) {   /* meme pic passager que /api/status */
        vTaskDelay(pdMS_TO_TICKS(SH_BUILD_RETRY_MS));
        items = malloc((size_t)limit * sizeof(*items));
    }
    int c = 0, n = items ? shutters_rf_page(offset, limit, items, &c) : -1;
    if (n < 0) { free(items); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "mem"); }
    httpd_resp_set_type(req, "application/json");
    char line[176];
    int p = snprintf(line, sizeof(line), "{\"total\":%d,\"offset\":%d,\"frames\":[", n, offset);
    httpd_resp_send_chunk(req, line, p);
    for (int i = 0; i < c; i++) {
        shutters_rf_item_t *it = &items[i];
        const rx_decoder_desc_t *dec = rx_decoder(it->proto);   /* nom du catalogue (rx.decoder) */
        p = snprintf(line, sizeof(line),
            "%s{\"serial\":\"%s\",\"button\":\"%X\",\"hop\":\"%08X\",\"rssi\":%d,\"t\":%u,\"proto\":\"%s\",\"radio\":%d}",
            i ? "," : "", it->serial, it->button, (unsigned)it->hop, it->rssi, (unsigned)it->t, dec ? dec->name : "", it->radio);
        httpd_resp_send_chunk(req, line, p);
    }
    free(items);
    httpd_resp_sendstr_chunk(req, "]}");
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

/* ── /api/log : journal du firmware (Systeme > Journal), texte brut ──
 * Envoye par morceaux depuis l'anneau, avec un tampon sur la pile. Une copie entiere
 * (LOG_RING_SIZE = 8 Ko d'un bloc) a chaque lecture, soit toutes les 2 s quand la page suit le
 * journal, morcelait le tas : mesure le 2026-11-13 sur l'ATOM, 135 refus de 8 Ko en 10 min, et
 * le Wi-Fi ne trouvait plus ses tampons de reception (1 937 refus de 1 696 o), reseau mort. */
#define LOG_CHUNK 512
static esp_err_t h_log(httpd_req_t *r) {
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    uint32_t pos, end = log_ring_span(&pos);
    char chunk[LOG_CHUNK];
    size_t n;
    while ((n = log_ring_read(&pos, end, chunk, sizeof(chunk))) > 0)
        if (httpd_resp_send_chunk(r, chunk, (ssize_t)n) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(r, NULL, 0);
}

/* ── /api/backup (export) + /api/restore (import) : telecommandes + trames de reference ── */
static esp_err_t h_backup(httpd_req_t *r) {
    char *js = build_with_retry(shutters_export_json);
    if (!js) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "mem");
    httpd_resp_set_type(r, "application/json");
    httpd_resp_set_hdr(r, "Content-Disposition", "attachment; filename=openprofalux-backup.json");
    esp_err_t e = httpd_resp_send(r, js, HTTPD_RESP_USE_STRLEN);
    free(js);
    return e;
}
/* Une sauvegarde peut depasser les 8 Ko des autres requetes : jusqu'a 24 volets,
 * dont des centrales a longue liste de membres. */
#define RESTORE_MAX_BODY (24 * 1024)
/* Mauvais fichier ou copie absente : 400 ; copie ou NVS en echec cote boitier : 500 (#33).
 * La raison part dans le corps, l'UI l'affiche en clair. */
static esp_err_t restore_reply(httpd_req_t *r, int rc, const char *err) {
    httpd_resp_set_type(r, "application/json");
    if (rc == 0) {
        char done[56];
        snprintf(done, sizeof(done), "{\"ok\":1,\"io_missing\":%d,\"mqtt\":%s}", shutters_io_without_key(), shutters_restored_mqtt() ? "true" : "false");
        return httpd_resp_sendstr(r, done);
    }
    bool client = !strcmp(err, "format") || !strcmp(err, "absente");
    httpd_resp_set_status(r, client ? "400 Bad Request" : "500 Internal Server Error");
    char out[40]; snprintf(out, sizeof(out), "{\"ok\":0,\"err\":\"%s\"}", err);
    return httpd_resp_sendstr(r, out);
}
static esp_err_t h_restore(httpd_req_t *r) {
    char *body = read_body_max(r, RESTORE_MAX_BODY); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    const char *err = NULL;
    int rc = shutters_import_json(body, &err);   /* body libere la */
    return restore_reply(r, rc, err);
}
/* ── /api/restore/undo : la config d'avant la derniere restauration (GET : existe-t-elle,
 * de quand ; POST : y revenir, la config remplacee devient la copie) ── */
static esp_err_t h_restore_undo_get(httpd_req_t *r) {
    time_t t = 0; bool ok = shutters_prev_cfg_time(&t);
    char out[48]; snprintf(out, sizeof(out), "{\"available\":%s,\"t\":%lld}", ok ? "true" : "false", (long long)t);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}
static esp_err_t h_restore_undo(httpd_req_t *r) {
    const char *err = NULL;
    int rc = shutters_restore_undo(&err);
    return restore_reply(r, rc, err);
}

/* ── /api/mqtt/discover : cherche un broker MQTT en mDNS (_mqtt._tcp) ── */
static esp_err_t h_mqtt_discover(httpd_req_t *r) {
    mdns_result_t *res = NULL;
    char out[128] = "{}";
    bool found = false;
    if (mdns_query_ptr("_mqtt", "_tcp", 3000, 5, &res) == ESP_OK) {
        for (mdns_result_t *cur = res; cur && !found; cur = cur->next) {
            for (mdns_ip_addr_t *a = cur->addr; a && !found; a = a->next) {
                if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                    char ip[16]; esp_ip4addr_ntoa(&a->addr.u_addr.ip4, ip, sizeof(ip));
                    snprintf(out, sizeof(out), "{\"uri\":\"mqtt://%s:%u\"}", ip, cur->port);
                    found = true;
                }
            }
        }
    }
    if (res) mdns_query_results_free(res);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, out);
    return ESP_OK;
}

/* ── /api/ota/status + /api/ota/upload ── */
/* Demande au boitier de verifier GitHub tout de suite (en tache de fond). L'UI suit la fin
 * par le compteur checks de /api/ota/status. */
static esp_err_t h_ota_check(httpd_req_t *r) {
    shutters_update_check_now();
    httpd_resp_set_type(r, "application/json");
    char out[48]; snprintf(out, sizeof(out), "{\"ok\":1,\"checks\":%u}", (unsigned)ota_check_count());
    return httpd_resp_sendstr(r, out);
}
static esp_err_t h_ota_status(httpd_req_t *r) {
    ota_status_t st; ota_get_status(&st);
    ota_rb_info_t rb; ota_rb_info(&rb);
    char out[832];   /* message[128] + version[64] + target + derniere version + son URL[192] + versions ecartee et precedente[2x32] + JSON (~250 o de clefs) */
    /* latest / latest_url / checks : resultat de la derniere verification GitHub faite PAR LE
     * BOITIER (automatique ou demandee par /api/ota/check) ; checks avance a chaque fin.
     * checking / check_waiting : une verification tourne, et attend encore le cloud (shutters.h).
     * img / rb_auto / annulee : retour automatique (ota_rollback.h). */
    snprintf(out, sizeof(out), "{\"state\":%d,\"total\":%u,\"written\":%u,\"msg\":\"%s\",\"version\":\"%s\",\"target\":\"" TARGET_NAME "\","
             "\"latest\":\"%s\",\"latest_url\":\"%s\",\"checks\":%u,\"checking\":%d,\"check_waiting\":%d,"
             "\"img\":\"%s\",\"rb_auto\":%d,\"annulee\":\"%s\",\"annulee_auto\":%d,"
             "\"rb_possible\":%d,\"precedente\":\"%s\",\"launcher\":%d,\"launcher_update\":%d}",
             st.state, (unsigned)st.total_bytes, (unsigned)st.written_bytes, st.message, st.active_version,
             ota_latest_version(), ota_latest_url(), (unsigned)ota_check_count(),
             shutters_update_checking() ? 1 : 0, shutters_update_waiting() ? 1 : 0,
             rb.on_trial ? "essai" : "validee", rb.rb_auto, rb.discarded, rb.discarded_auto ? 1 : 0,
             rb.rb_possible ? 1 : 0, rb.previous, ota_by_launcher() ? 1 : 0, launcher_update_offered() ? 1 : 0);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, out);
    return ESP_OK;
}
/* ── /api/ota/upload : mise a jour par fichier, recue dans sa propre tache ──
 * Recu dans l'unique tache du serveur web, l'envoi la tenait jusqu'au bout : personne d'autre n'etait
 * servi. Les pages ouvertes (l'interface abandonne une requete au bout de 4 s et en rouvre une)
 * accumulaient des connexions jamais lues, jusqu'a etrangler l'envoi : mesure du 2026-12-18 sur l'ATOM,
 * l'envoi d'une image de 1,3 Mo reussit en 9 s avec une page ouverte, et cale a 92 % avec deux ; il
 * reussit avec deux clients qui attendent leur reponse au lieu d'abandonner. Confiee a une tache
 * (requete asynchrone d'ESP-IDF), la connexion de l'envoi est mise a part (ni surveillee ni purgee par
 * le serveur) et le serveur continue de repondre aux autres. Seul le debut (ota_upload_begin, qui efface
 * l'autre partition : ~2 s) reste dans la tache du serveur. */
#define OTA_UPLOAD_STACK 6144   /* esp_ota_end() consomme la pile en fin d'envoi */
#define OTA_UPLOAD_PRIO  5
#define OTA_UPLOAD_CHUNK 1460
#define OTA_UPLOAD_IDLE_MAX 3   /* delais de reception (5 s chacun) sans un octet avant d'abandonner */
/* Refus d'une mise a jour quand une autre est en cours (ota_claim) : la raison s'affiche apres « Echec : ». */
static const char OTA_BUSY_REPLY[] = "{\"ok\":0,\"err\":\"une mise à jour est déjà en cours\"}";

static const char OTA_LAUNCHER_REPLY[] = "{\"ok\":0,\"err\":\"les mises à jour de cette carte viennent d'ISNO Launcher\"}";

static void ota_upload_task(void *arg) {
    httpd_req_t *r = arg;
    int total = r->content_len;
    wifi_ps_type_t ps = WIFI_PS_MIN_MODEM; esp_wifi_get_ps(&ps); esp_wifi_set_ps(WIFI_PS_NONE);
    char *buf = malloc(OTA_UPLOAD_CHUNK);
    /* Un client qui disparait sans fermer la connexion (portable en veille, telephone hors de
     * portee) ne doit pas garder la mise a jour reservee pour toujours. OTA_UPLOAD_IDLE_MAX delais de
     * reception (5 s chacun) sans un octet -> on abandonne ; chaque octet recu remet le compte a zero
     * (envoi lent mais vivant). */
    int rem = total, cc = 0, idle = 0, k = 0; esp_err_t res = buf ? ESP_OK : ESP_ERR_NO_MEM;
    while (buf && rem > 0) {
        k = httpd_req_recv(r, buf, MIN(rem, OTA_UPLOAD_CHUNK));
        if (k == HTTPD_SOCK_ERR_TIMEOUT && ++idle < OTA_UPLOAD_IDLE_MAX) continue;
        if (k <= 0 || ota_upload_data(buf, k) != ESP_OK) { res = ESP_FAIL; break; }
        idle = 0; rem -= k;
        if ((++cc & 0x0F) == 0) vTaskDelay(1);
    }
    esp_wifi_set_ps(ps); free(buf);
    if (res != ESP_OK) {
        ESP_LOGW(TAG, "mise a jour interrompue a %d o sur %d : %s", total - rem, total,
                 res == ESP_ERR_NO_MEM ? "memoire" : k == HTTPD_SOCK_ERR_TIMEOUT ? "rien recu depuis 15 s"
                 : k <= 0 ? "connexion fermee" : "image refusee");
        ota_upload_abort();
        if (k == HTTPD_SOCK_ERR_TIMEOUT) httpd_resp_send_err(r, HTTPD_408_REQ_TIMEOUT, NULL);
        else httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, res == ESP_ERR_NO_MEM ? "malloc" : "upload");
        /* Comme le retour ESP_FAIL d'un gestionnaire ordinaire : la connexion est fermee, le reste de
         * l'envoi n'est pas lu. La fermeture est demandee AVANT de rendre la requete : le serveur la
         * fait dans sa tache, sur CETTE session ; demandee apres, la socket aurait pu etre deja
         * fermee et son numero repris par un autre client. */
        httpd_sess_trigger_close(r->handle, httpd_req_to_sockfd(r));
        httpd_req_async_handler_complete(r);
        vTaskDelete(NULL);
    }
    httpd_resp_sendstr(r, "{\"ok\":1}");
    httpd_req_async_handler_complete(r);
    ota_upload_end();   /* verifie + reboot ; un echec (image refusee) passe l'etat a FAILED, lu par /api/ota/status */
    vTaskDelete(NULL);
}

static esp_err_t h_ota_upload(httpd_req_t *r) {
    int total = r->content_len;
    if (total <= 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "empty");
    esp_err_t err = ota_upload_begin(total);
    if (err == ESP_ERR_INVALID_STATE || err == ESP_ERR_NOT_SUPPORTED) {   /* une autre est en cours, ou carte du launcher */
        httpd_resp_set_status(r, "409 Conflict");
        httpd_resp_set_type(r, "application/json");
        httpd_resp_sendstr(r, err == ESP_ERR_NOT_SUPPORTED ? OTA_LAUNCHER_REPLY : OTA_BUSY_REPLY);
        return ESP_FAIL;   /* le corps de l'envoi refuse n'est pas lu : connexion fermee */
    }
    if (err != ESP_OK) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "ota begin");
    httpd_req_t *copy = NULL;
    if (httpd_req_async_handler_begin(r, &copy) != ESP_OK) {
        ota_upload_abort();
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "async");
        return ESP_FAIL;   /* le corps de l'envoi n'est pas lu : connexion fermee */
    }
    if (xTaskCreate(ota_upload_task, "ota_upload", OTA_UPLOAD_STACK, copy, OTA_UPLOAD_PRIO, NULL) != pdPASS) {
        ota_upload_abort();
        httpd_resp_send_err(copy, HTTPD_500_INTERNAL_SERVER_ERROR, "task");
        httpd_req_async_handler_complete(copy);
        return ESP_FAIL;   /* le corps de l'envoi n'est pas lu : connexion fermee */
    }
    return ESP_OK;   /* la tache repond et termine la requete */
}
/* ── /api/sched : programmation horaire (sched_task.c) ── */
static esp_err_t h_sched_get(httpd_req_t *r) {
    char *js = sched_status_json();
    /* Sans memoire, une erreur : un {} ferait croire a l'interface qu'il n'y a aucun programme, et
     * l'enregistrer effacerait les horaires. */
    if (!js) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "memoire");
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js);
    free(js);
    return e;
}
static esp_err_t h_sched_post(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    char err[128] = "";
    sched_set_rc_t rc = sched_set_json(body, err, sizeof(err));
    free(body);
    httpd_resp_set_type(r, "application/json");
    if (rc == SCHED_SET_OK) return httpd_resp_sendstr(r, "{\"ok\":1}");
    httpd_resp_set_status(r, rc == SCHED_SET_REFUSED ? "400 Bad Request" : "500 Internal Server Error");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "ok", 0);
    cJSON_AddStringToObject(o, "err", err);
    char *js = cJSON_PrintUnformatted(o); cJSON_Delete(o);
    esp_err_t e = httpd_resp_sendstr(r, js ? js : "{\"ok\":0}");
    free(js);
    return e;
}
/* ── /api/ota/rollback : rebascule sur la partition precedente (comme OpenXtraflame) ── */
static esp_err_t h_ota_rollback(httpd_req_t *r) {
    /* Sans version valide dans l'autre partition (premiere installation, mise a jour annulee),
     * ota_rollback() echouait en silence apres un "ok" : on le dit, sans redemarrer. */
    if (!ota_rollback_possible()) {
        httpd_resp_set_status(r, "409 Conflict");
        httpd_resp_set_type(r, "application/json");
        return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"Pas de version précédente valide sur ce boîtier.\"}");
    }
    /* On repond AVANT : ota_rollback() reboote immediatement si l'etat le permet. */
    httpd_resp_sendstr(r, "{\"ok\":1}");
    vTaskDelay(pdMS_TO_TICKS(300));
    ota_rollback();   /* esp_ota_mark_app_invalid_rollback_and_reboot : reboote, ou echoue si pas d'image precedente valide */
    return ESP_OK;
}

/* ── /api/ota/pull : telecharge + flashe une image depuis une URL HTTPS (release GitHub) ── */
static esp_err_t h_ota_pull(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    const char *url = j ? cJSON_GetStringValue(cJSON_GetObjectItem(j, "url")) : NULL;
    bool https = url && !strncmp(url, "https://", 8);   /* HTTPS uniquement */
    bool ok = https && ota_pull_async(url);
    if (j) cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    if (!ok && https && ota_by_launcher()) return httpd_resp_sendstr(r, OTA_LAUNCHER_REPLY);
    /* Refuse parce qu'une mise a jour est deja en cours (ota_claim) : on le dit. */
    if (!ok && https && ota_busy()) return httpd_resp_sendstr(r, OTA_BUSY_REPLY);
    return httpd_resp_sendstr(r, ok ? "{\"ok\":1}" : "{\"ok\":0}");
}

/* Carte installee par ISNO Launcher : lui confier la mise a jour (ota_ask_launcher). La carte redemarre ensuite. */
static esp_err_t h_ota_launcher(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, ota_ask_launcher() ? "{\"ok\":1}" : OTA_LAUNCHER_REPLY);
}

/* ── /api/rx/calibrate : auto-calibrage du gain RX ──
 * POST lance le balayage (l'utilisateur appuie sur sa telecommande), GET renvoie l'etat. */
static int req_radio_idx(httpd_req_t *r);   /* defini plus bas (parametre ?radio=N) */
static esp_err_t h_rx_calibrate(httpd_req_t *r) {
    int rc = radio_calibrate_start_on(req_radio_idx(r));   /* ?radio=N : calibre cette radio (issue #95) */
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : (rc == 1 ? "{\"ok\":1,\"busy\":1}" : "{\"ok\":0}"));
}
static esp_err_t h_rx_calibrate_status(httpd_req_t *r) {
    int st = 0; uint8_t testing = 0, result = 0;
    radio_calibrate_status(&st, &testing, &result);
    char out[96];
    snprintf(out, sizeof(out), "{\"state\":%d,\"testing\":%d,\"result\":%d}", st, testing, result);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}

/* ── /api/rx/sweep : porteuse de la telecommande par balayage RSSI (issue #51) ──
 * POST lance (l'utilisateur met le commutateur P de sa telecommande), GET rend l'etat et,
 * une fois fini, la porteuse trouvee et la courbe [[kHz, RSSI demi-dB], ...]. */
static esp_err_t h_rx_sweep(httpd_req_t *r) {
    int rc = radio_sweep_start_on(req_radio_idx(r));   /* ?radio=N : balaie cette radio (issue #95) */
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : (rc == 1 ? "{\"ok\":1,\"busy\":1}" : "{\"ok\":0}"));
}
static esp_err_t h_rx_sweep_status(httpd_req_t *r) {
    int status, n; uint32_t from, center; int16_t peak, floor_; const uint32_t *khz; const int16_t *hdb;
    int st = radio_sweep_status(&status, &from, &khz, &hdb, &n, &center, &peak, &floor_);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "state", st);
    if (st == 2) {
        cJSON_AddNumberToObject(o, "status", status);
        cJSON_AddNumberToObject(o, "from_khz", from);
        if (status == 0) cJSON_AddNumberToObject(o, "center_khz", center);
        cJSON_AddNumberToObject(o, "peak_dbm", peak / 2.0);
        cJSON_AddNumberToObject(o, "floor_dbm", floor_ / 2.0);
        cJSON_AddNumberToObject(o, "band_low_khz", CC1101_BAND_LOW_KHZ);
        cJSON_AddNumberToObject(o, "band_high_khz", CC1101_BAND_HIGH_KHZ);
        cJSON *pts = cJSON_AddArrayToObject(o, "points");
        for (int i = 0; i < n; i++) {
            cJSON *p = cJSON_CreateArray();
            cJSON_AddItemToArray(p, cJSON_CreateNumber(khz[i]));
            cJSON_AddItemToArray(p, cJSON_CreateNumber(hdb[i]));
            cJSON_AddItemToArray(pts, p);
        }
    }
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js ? js : "{\"state\":0}");
    free(js);
    return e;
}

/* ── /api/capture : capture OOK BRUTE + rejeu (issue #95) ──
 * start (POST ?radio=N) : ecoute ~15 s, l'utilisateur presse sa telecommande (portail CAME,
 * capteur...) ; aucun decodeur, on enregistre la forme du signal. last (GET) : derniere capture
 * en JSON (impulsions [[lvl,us]]). replay (POST) : rejoue la derniere capture. Code FIXE : un code
 * tournant (Somfy RTS, Profalux) ne se rejoue pas ainsi, c'est l'affaire des decodeurs dedies. */
static esp_err_t h_capture_start(httpd_req_t *r) {
    /* ?radio=N (quelle radio), + profil RX OPTIONNEL ?datarate_baud=&bandwidth_khz= : regle la
     * demodulation pour le protocole capte (ces valeurs viennent du profil profiles.json, pas du
     * code). Absents = config courante (capture agnostique de decouverte). Un seul parse (buffer
     * assez grand), sinon req_radio_idx tronquerait la query et retomberait sur la 868. */
    char q[112], v[12];
    int radio = 0; uint32_t drate = 0, bw = 0; bool has_rx = false;
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "radio", v, sizeof v) == ESP_OK) { int i = atoi(v); if (i > 0) radio = i; }
        if (httpd_query_key_value(q, "datarate_baud", v, sizeof v) == ESP_OK) { drate = (uint32_t)strtoul(v, NULL, 10); has_rx = true; }
        if (httpd_query_key_value(q, "bandwidth_khz", v, sizeof v) == ESP_OK) { bw = (uint32_t)strtoul(v, NULL, 10); has_rx = true; }
    }
    /* Profil RX persistant : on ne le (re)pose QUE s'il est fourni. Un clic UI sans params
     * (le "Capture brute" de Pascal) n'efface donc pas le reglage pose par l'API juste avant.
     * Mettre datarate_baud=0 pour effacer (revenir a l'agnostique). */
    if (has_rx) cc1101_set_capture_rx(drate, bw);
    int n = rfcap_capture(radio, 15000);   /* bloquant : capture dediee, comme l'enrolement */
    char out[48];
    snprintf(out, sizeof(out), "{\"n\":%d}", n);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}
/* Capture MULTI-trames pour le rapport (POST /api/capture/multi?radio=N) : sur 15 s, collecte CHAQUE
 * pression distincte (plusieurs hoppings d'un code tournant, une seule trame pour un code fixe repete).
 * Rend {"nframes":K}. Le lot est garde pour l'envoi du rapport (/api/report via rfcap_frames_json). */
static esp_err_t h_capture_multi(httpd_req_t *r) {
    char q[64], v[12];
    int radio = 0;
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK
        && httpd_query_key_value(q, "radio", v, sizeof v) == ESP_OK) { int i = atoi(v); if (i > 0) radio = i; }
    int k = rfcap_capture_multi(radio, 15000);
    char out[48];
    snprintf(out, sizeof(out), "{\"nframes\":%d}", k);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}
static esp_err_t h_capture_last(httpd_req_t *r) {
    char *buf = malloc(6144);
    if (!buf) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "mem");
    rfcap_last_json(buf, 6144);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, buf);
    free(buf);
    return e;
}
static esp_err_t h_capture_replay(httpd_req_t *r) {
    int rc = rfcap_replay(5);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
}

/* ── /api/diag : diagnostic radio (puce + self-test TX) pour l'UI ── */
static esp_err_t h_diag(httpd_req_t *r) {
    int tx_ok = -1; uint8_t partnum = 0xFF, version = 0xFF;
    cc1101_get_diag(&tx_ok, &partnum, &version);
    uint32_t retries = 0, fails = 0;
    cc1101_spi_stats(&retries, &fails);
    int gdo0_lvl = -1, gdo0 = cc1101_gdo0_state(&gdo0_lvl);
    uint32_t phy_checks = 0, phy_bad = 0;
    cc1101_phy_stats(&phy_checks, &phy_bad);
    char out[256];
    snprintf(out, sizeof(out), "{\"tx_ok\":%d,\"partnum\":%d,\"version\":%d,\"spi_retries\":%u,\"spi_fails\":%u,\"phy_checks\":%u,\"phy_bad\":%u,\"gdo0\":%d,\"gdo0_lvl\":%d}",
             tx_ok, partnum, version, (unsigned)retries, (unsigned)fails, (unsigned)phy_checks, (unsigned)phy_bad, gdo0, gdo0_lvl);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}

/* Reglages persistes d'une radio (issue #95). La radio 0 garde les cles plates historiques ;
 * les radios i>0 ont des cles indexees. Valeurs par defaut si absentes. */
static void radio_cfg_read(int idx, uint8_t *prof, uint32_t *fcustom, uint8_t *rxg,
                           uint32_t *te, uint8_t *rpt, uint8_t *rmt) {
    *prof = (idx == 0) ? RADIO_PROFILE_DEFAULT : RADIO_PROFILE_CUSTOM;
    *fcustom = 0; *rxg = 0x27; *te = TX_TE_DEFAULT_US; *rpt = 0; *rmt = 0;
    nvs_handle_t h; if (nvs_open("cfg", NVS_READONLY, &h) != ESP_OK) return;
    if (idx == 0) {
        nvs_get_u8(h, "radio_prof", prof); nvs_get_u32(h, "freq_khz", fcustom);
        { uint8_t v = 0;  if (nvs_get_u8(h, "rx_gain", &v) == ESP_OK && v) *rxg = v; }
        { uint32_t v = 0; if (nvs_get_u32(h, "te_tx", &v) == ESP_OK && v) *te = v; }
        nvs_get_u8(h, "tx_rpt", rpt); nvs_get_u8(h, "tx_rmt", rmt);
    } else {
        char k[24];
        snprintf(k, sizeof k, "rprof%d", idx); nvs_get_u8(h, k, prof);
        snprintf(k, sizeof k, "rfreq%d", idx); nvs_get_u32(h, k, fcustom);
        snprintf(k, sizeof k, "rxg%d", idx);   { uint8_t v = 0;  if (nvs_get_u8(h, k, &v) == ESP_OK && v) *rxg = v; }
        snprintf(k, sizeof k, "rte%d", idx);   { uint32_t v = 0; if (nvs_get_u32(h, k, &v) == ESP_OK && v) *te = v; }
        snprintf(k, sizeof k, "rrpt%d", idx);  nvs_get_u8(h, k, rpt);
        snprintf(k, sizeof k, "rrmt%d", idx);  nvs_get_u8(h, k, rmt);
    }
    nvs_close(h);
}
/* Index de radio passe en parametre d'URL (?radio=N), 0 par defaut (radio active/primaire). */
static int req_radio_idx(httpd_req_t *r) {
    char q[32], v[8];
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK &&
        httpd_query_key_value(q, "radio", v, sizeof v) == ESP_OK) {
        int i = atoi(v); if (i > 0) return i;
    }
    return 0;
}

/* ── /api/radios : les radios CC1101 declarees par la carte (issue #95). L'UI genere une carte
 * complete par radio (bande, diagnostic, et les memes reglages : profil, frequence, gain, TE,
 * options). Chaque radio est un CC1101 a part entiere. Lecture seule. ── */
static esp_err_t h_radios(httpd_req_t *r) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "active", cc1101_active_radio());
    cJSON *arr = cJSON_AddArrayToObject(o, "radios");
    int n = cc1101_radio_count();
    for (int i = 0; i < n; i++) {
        const char *band = ""; uint32_t carrier = 0, cur = 0, low = 0, high = 0; uint8_t pn = 0xFF, ver = 0xFF;
        cc1101_radio_info(i, &band, &carrier, &cur, &low, &high, &pn, &ver);
        uint8_t prof = 0, rxg = 0, rpt = 0, rmt = 0; uint32_t fcustom = 0, te = 0;
        radio_cfg_read(i, &prof, &fcustom, &rxg, &te, &rpt, &rmt);
        cJSON *e = cJSON_CreateObject();
        cJSON_AddNumberToObject(e, "idx", i);
        cJSON_AddStringToObject(e, "band", band ? band : "");
        cJSON_AddNumberToObject(e, "carrier_khz", carrier);
        cJSON_AddNumberToObject(e, "freq_khz", cur);
        cJSON_AddNumberToObject(e, "band_low_khz", low);
        cJSON_AddNumberToObject(e, "band_high_khz", high);
        cJSON_AddNumberToObject(e, "partnum", pn);
        cJSON_AddNumberToObject(e, "version", ver);
        cJSON_AddBoolToObject(e, "present", pn == 0x00 && ver != 0x00 && ver != 0xFF);
        cJSON_AddBoolToObject(e, "primary", i == 0);
        cJSON_AddStringToObject(e, "radio_profile", radio_profile_name((radio_profile_t)prof));
        cJSON_AddNumberToObject(e, "freq_custom_khz", fcustom);
        cJSON_AddNumberToObject(e, "rx_gain", rxg);
        cJSON_AddNumberToObject(e, "tx_te", te);
        cJSON_AddBoolToObject(e, "tx_repeat_bit", rpt);
        cJSON_AddBoolToObject(e, "tx_rmt", rmt);
        /* Profils valides pour CETTE bande : un profil nomme n'est propose que si sa frequence
         * tombe dans la plage de la radio ; "custom" l'est toujours. L'UI ne devine pas. */
        cJSON *profs = cJSON_AddArrayToObject(e, "profiles");
        for (int p = 0; p < RADIO_PROFILE_COUNT; p++) {
            uint32_t pf = radio_profile_freq_khz((radio_profile_t)p, 0);
            if (p == RADIO_PROFILE_CUSTOM || radio_freq_in_band(pf, low, high))
                cJSON_AddItemToArray(profs, cJSON_CreateString(radio_profile_name((radio_profile_t)p)));
        }
        cJSON_AddItemToArray(arr, e);
    }
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_type(r, "application/json");
    esp_err_t res = httpd_resp_sendstr(r, js ? js : "{\"radios\":[]}");
    free(js);
    return res;
}

/* ── /api/health : sante du boitier (Systeme > Etat), sans cable USB. Le reste (Wi-Fi,
 * MQTT, temps de fonctionnement, version) est deja dans /api/status et /api/ota/status.
 * Cause du dernier redemarrage en numero (esp_reset_reason_t), le texte est dans l'UI.
 * La version y est aussi : elle n'est plus dans l'en-tete de l'interface.
 * NVS : available = libre hors page reservee ; l'UI en tire "environ N volets de plus"
 * avec la taille reelle des volets enregistres (banc firmware/test/cfg_store, T13). ── */
/* Occupation de la NVS par espace de noms : {"cfg":31,"shutters":138,...} (entrees, en-tetes
 * compris). Les espaces sont decouverts en parcourant les entrees, y compris ceux d'ESP-IDF
 * (pile Wi-Fi, calibration radio) : la NVS de 16 Ko est partagee, et c'est elle qui sature. */
static void nvs_ns_usage(char *out, size_t cap) {
    char names[16][16]; int nn = 0;
    nvs_iterator_t it = NULL;
    esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, NULL, NVS_TYPE_ANY, &it);
    while (e == ESP_OK && it) {
        nvs_entry_info_t info;
        if (nvs_entry_info(it, &info) == ESP_OK) {
            bool seen = false;
            for (int i = 0; i < nn; i++) if (!strcmp(names[i], info.namespace_name)) { seen = true; break; }
            if (!seen && nn < 16) strlcpy(names[nn++], info.namespace_name, sizeof(names[0]));
        }
        e = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    int p = snprintf(out, cap, "{");
    for (int i = 0; i < nn && p < (int)cap - 32; i++) {
        size_t used = 0; nvs_handle_t h;
        if (nvs_open(names[i], NVS_READONLY, &h) == ESP_OK) { nvs_get_used_entry_count(h, &used); nvs_close(h); }
        p += snprintf(out + p, cap - p, "%s\"%s\":%u", i ? "," : "", names[i], (unsigned)used);
    }
    snprintf(out + p, cap - p, "}");
}

static esp_err_t h_health(httpd_req_t *r) {
    nvs_stats_t nv = {0}; nvs_get_stats(NULL, &nv);
    char ns[400]; nvs_ns_usage(ns, sizeof(ns));
    int nvol = 0; size_t vent = cfg_store_volet_entries(&nvol);
    size_t sp_total = 0, sp_used = 0; esp_spiffs_info(shutters_spiffs_label(), &sp_total, &sp_used);
    const esp_partition_t *run = esp_ota_get_running_partition();
    char crash[CRASH_JSON_MAX]; crash_trace_json(crash, sizeof(crash));
    char out[760 + CRASH_JSON_MAX];
    snprintf(out, sizeof(out),
             "{\"reset\":%d,\"heap\":%u,\"heap_min\":%u,\"heap_blk\":%u,"
             "\"nvs_free\":%u,\"nvs_avail\":%u,\"nvs_total\":%u,\"nvs_used\":%u,\"nvs_ns\":%s,"
             "\"volets\":%d,\"volet_entries\":%u,"
             "\"spiffs_used\":%u,\"spiffs_total\":%u,\"part\":\"%s\",\"version\":\"%s\",\"crash\":%s,\"net_reboots\":%u}",
             (int)esp_reset_reason(), (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
             (unsigned)nv.free_entries, (unsigned)nv.available_entries, (unsigned)nv.total_entries,
             (unsigned)nv.used_entries, ns, nvol, (unsigned)vent,
             (unsigned)sp_used, (unsigned)sp_total, run ? run->label : "?", esp_app_get_description()->version, crash, wifi_bridge_net_reboots());
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}
static esp_err_t h_diag_tx(httpd_req_t *r) {   /* re-lance le self-test TX a la demande */
    int rc = radio_tx_selftest();
    int tx_ok = -1; cc1101_get_diag(&tx_ok, NULL, NULL);
    char out[48];
    snprintf(out, sizeof(out), "{\"ok\":%d,\"tx_ok\":%d}", rc == 0 ? 1 : 0, tx_ok);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}

/* ── /api/pfx : enrôlement d'une identité virtuelle 0x067 ── */
/* Capture RX de la vraie télécommande -> alloue/rappelle l'identité du moteur (tâche dédiée). */
/* Porte d'apprentissage (issue #53) : l'emission d'apprentissage n'est permise qu'apres une
 * capture REUSSIE dans la tentative en cours. Une capture ratee ne laisse plus l'identite de la
 * capture precedente selectionnee : elle partait avec, et finissait sur le mauvais moteur.
 * Etat initial (zero) = EG_IDLE : au demarrage, une identite restee en NVS n'est pas apprenable. */
static enrol_gate_t s_egate;

/* La telecommande d'origine pendant la session d'enrolement (enrol_remote.h). Ouverte a chaque capture,
 * elle retient la telecommande captee et ce que l'ecoute du suivi entend ; l'enregistrement du volet la lit
 * et associe la telecommande au volet (follow_original_remote).
 *
 * Trois taches y touchent : le serveur web (ouverture, lecture, fermeture), la tache radio (observateur) et
 * la minuterie de l'echeance. Tout passe par un seul verrou (un mutex, pas un portMUX : on y pose et retire
 * l'observateur, qui journalise). L'echeance (s_eremote_until_ms) se relit sous ce verrou : une minuterie
 * partie avant une nouvelle ouverture voit l'echeance repoussee et ne coupe rien. Le verrou nait au premier
 * appel, qui vient toujours du serveur web (ouverture, lecture ou fermeture d'une session). */
static void eremote_heard(uint32_t serial, uint8_t button);   /* observateur de l'ecoute (plus bas) */
static enrol_remote_t      s_eremote;
static int64_t             s_eremote_until_ms;   /* fin de l'ecoute forcee ; 0 = pas d'ecoute forcee */
static esp_timer_handle_t  s_eremote_timer;
static SemaphoreHandle_t   s_eremote_lock;
static StaticSemaphore_t   s_eremote_lock_buf;
static int64_t eremote_now_ms(void) { return esp_timer_get_time() / 1000; }
static void eremote_take(void) {
    if (!s_eremote_lock) s_eremote_lock = xSemaphoreCreateMutexStatic(&s_eremote_lock_buf);
    xSemaphoreTake(s_eremote_lock, portMAX_DELAY);
}
static void eremote_give(void) { xSemaphoreGive(s_eremote_lock); }
static enrol_remote_t eremote_snapshot(void) {
    eremote_take();
    enrol_remote_t t = s_eremote;
    eremote_give();
    return t;
}
/* Rend l'ecoute a l'option « capture » et oublie la session. Sous le verrou. */
static void eremote_release_locked(void) {
    er_close(&s_eremote);
    s_eremote_until_ms = 0;
    shutters_observe_air(NULL);
}
/* Echeance de l'ecoute forcee (tache de la minuterie). Repoussee entre-temps (nouvelle capture, volet
 * enregistre) : rien. */
static void eremote_deadline(void *arg) {
    (void)arg;
    eremote_take();
    bool due = s_eremote_until_ms && eremote_now_ms() >= s_eremote_until_ms;
    if (due) eremote_release_locked();
    eremote_give();
    if (due) ESP_LOGI(TAG, "enrolement : ecoute de la telecommande d'origine rendue a l'option « capture »");
}
/* Ecoute forcee pendant ms : observateur pose et echeance armee, ou rien du tout. Sans minuterie, pas
 * d'ecoute forcee (elle ne s'arreterait plus). Sous le verrou ; false si la minuterie manque. */
static bool eremote_listen_for_locked(int64_t ms) {
    if (!s_eremote_timer) {
        const esp_timer_create_args_t a = { .callback = eremote_deadline, .name = "enrol_remote" };
        if (esp_timer_create(&a, &s_eremote_timer) != ESP_OK) s_eremote_timer = NULL;
    }
    if (s_eremote_timer) {
        esp_timer_stop(s_eremote_timer);   /* rien a arreter : sans effet */
        if (esp_timer_start_once(s_eremote_timer, (uint64_t)ms * 1000) == ESP_OK) {
            s_eremote_until_ms = eremote_now_ms() + ms;
            shutters_observe_air(eremote_heard);
            return true;
        }
    }
    ESP_LOGE(TAG, "enrolement : pas de minuterie, l'ecoute n'est pas forcee (option « capture » requise)");
    s_eremote_until_ms = 0;
    shutters_observe_air(NULL);
    return false;
}
/* Fin de session (deselection) : l'ecoute revient tout de suite a l'option « capture ». */
static void eremote_close(void) {
    eremote_take();
    if (s_eremote_timer) esp_timer_stop(s_eremote_timer);
    eremote_release_locked();
    eremote_give();
}
/* Observateur de l'ecoute permanente (tache radio) : les trames que le suivi entendra. */
static void eremote_heard(uint32_t serial, uint8_t button) {
    eremote_take();
    er_heard(&s_eremote, serial, button, eremote_now_ms());
    eremote_give();
}
/* Nouvelle tentative (capture) : ce qui a ete entendu avant ne compte plus, et l'ecoute reste allumee
 * pour entendre les gestes, meme option « capture » coupee, jusqu'a ER_SESSION_MS.
 * Choix : l'ecoute des gestes reste sur la porteuse de la radio, pas sur celle de la session (la capture,
 * elle, ecoute a celle de la session). C'est la porteuse du suivi de position : ce que la session entend
 * est exactement ce que le suivi entendra ensuite. Ecouter ailleurs montrerait comme associee une
 * telecommande dont aucun appui ne mettrait jamais la position a jour. Pour la meme raison, la trame de
 * la capture ne compte pas comme entendue (er_captured) : elle dit quelle telecommande est la bonne, pas
 * que le suivi l'entend. Rien d'entendu : l'ecran renvoie au reglage de la radio (Systeme > Appareil). */
static void eremote_open(void) {
    eremote_take();
    er_open(&s_eremote, eremote_now_ms());
    eremote_listen_for_locked(ER_SESSION_MS);
    eremote_give();
}
/* La capture a reconnu la telecommande du moteur (tache de capture). */
static void eremote_captured(uint32_t serial) {
    eremote_take();
    er_captured(&s_eremote, serial, eremote_now_ms());
    eremote_give();
}
/* Volet enregistre : la session ne retient plus rien, mais l'ecoute reste allumee ER_FOLLOW_UP_MS pour
 * que les commandes manquantes, pressees maintenant, entrent au journal RF (« Completer le suivi »).
 * Rend la duree reellement accordee, en secondes (0 : pas d'ecoute forcee). */
static int eremote_follow_up(void) {
    eremote_take();
    er_close(&s_eremote);
    bool on = eremote_listen_for_locked(ER_FOLLOW_UP_MS);
    eremote_give();
    return on ? (int)(ER_FOLLOW_UP_MS / 1000) : 0;
}
/* Ne comptent pas : nos propres identites virtuelles (celle de la session, celles des volets) et les
 * telecommandes que l'utilisateur a ignorees (celle d'un voisin, le plus souvent ; la captee aussi). */
static bool eremote_excluded(uint32_t serial, void *ctx) {
    const pfx_ident_t *id = ctx;
    return (id && serial == id->serial) || shutters_virt_serial_used(serial) || shutters_remote_ignored(serial);
}
/* Telecommandes entendues : [{serial, moves:"up,stop,down", captured:0|1}], captured = celle de la capture. */
static void eremote_add_list(cJSON *o, const char *key, const enrol_remote_t *t, const pfx_ident_t *id) {
    cJSON *arr = cJSON_AddArrayToObject(o, key);
    for (int i = 0; arr && i < t->n; i++) {
        const er_remote_t *r = &t->remotes[i];
        if (eremote_excluded(r->serial, (void *)id)) continue;
        char hex[SH_SERIAL_LEN], moves[24];
        snprintf(hex, sizeof(hex), "0x%07X", (unsigned)r->serial);
        er_moves_csv(r->moves, moves, sizeof(moves));
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "serial", hex);
        cJSON_AddStringToObject(e, "moves", moves);
        cJSON_AddNumberToObject(e, "captured", t->captured && r->serial == t->captured ? 1 : 0);
        cJSON_AddItemToArray(arr, e);
    }
}
/* A l'enregistrement du volet enrole `device` (l'identifiant tel que cree) : la telecommande captee, seule
 * entendue par l'ecoute du suivi, lui est associee (shutters_attach_remote, la meme association que
 * « Associer a un volet »), pour que le boitier suive sa position quand on la manie. Une autre entendue :
 * la liste part dans la reponse, l'utilisateur choisit. La session se ferme ici ; l'ecoute reste le temps
 * de completer (listen_s dans la reponse). */
static void follow_original_remote(const char *device, const pfx_ident_t *id, cJSON *o) {
    enrol_remote_t t = eremote_snapshot();
    int listen_s = eremote_follow_up();
    uint32_t serial = 0;
    er_follow_t f = er_decide(&t, eremote_now_ms(), eremote_excluded, (void *)id, &serial);
    if (f == ER_FOLLOW_ATTACHED) {
        char hex[SH_SERIAL_LEN], learned[24]; const char *why = NULL;
        snprintf(hex, sizeof(hex), "0x%07X", (unsigned)serial);
        cJSON_AddStringToObject(o, "remote", hex);
        if (shutters_attach_remote(device, hex, learned, sizeof(learned), &why) == 0) {
            cJSON_AddStringToObject(o, "learned", learned);
        } else {
            f = ER_FOLLOW_FAILED;
            cJSON_AddStringToObject(o, "why", why ? why : "refus");
        }
    } else if (f == ER_FOLLOW_CHOOSE) {
        eremote_add_list(o, "candidates", &t, id);
    }
    cJSON_AddStringToObject(o, "follow", er_follow_name(f));
    cJSON_AddNumberToObject(o, "listen_s", listen_s);
    ESP_LOGW(TAG, "volet enrole '%s' : telecommande d'origine %s (0x%07X)", device, er_follow_name(f), (unsigned)serial);
}

static void pfx_capture_task(void *arg) {
    (void)arg;
    char bits[SH_BITS_LEN];
    ESP_LOGW(TAG, "PFX CAPTURE: ecoute RX 15s a %u kHz (0 = porteuse de la radio), appuie sur la telecommande...", (unsigned)s_pcap_khz);
    /* Ecoute a la porteuse de la session (calee sur la telecommande), sur la radio dont la bande la
     * contient ; sans porteuse de session, sur celle du boitier, comme avant. */
    uint32_t khz = s_pcap_khz;
    int idx = khz ? cc1101_radio_for_khz(khz) : -1;
    int n = idx >= 0 ? radio_listen_confirmed_on_freq(idx, khz, 15000, bits, SH_BITS_LEN, false)
                     : radio_listen_confirmed(15000, bits, SH_BITS_LEN, false);   /* 15 s pour appuyer ; seul le serial sert */
    ESP_LOGW(TAG, "PFX CAPTURE: radio_listen_confirmed -> n=%d bits", n);
    if (n >= 64) {
        uint32_t rem = bits_lsb(bits, 32, 28);                 /* serial de la télécommande */
        /* La session retient QUELLE telecommande est celle du moteur. La trame n'entre ni au journal RF ni
         * parmi les entendues : prise a la porteuse de la session, peut-etre sur l'autre radio, elle ne dit
         * pas que le suivi l'entendra (voir eremote_open). */
        eremote_captured(rem);
        bool isnew = false;
        s_pcap_rc     = pfx_enrol_capture(rem, s_pcap_model, &isnew);
        s_pcap_remote = rem;
        s_pcap_new    = isnew ? 1 : 0;
        ESP_LOGW(TAG, "PFX CAPTURE: trame captee serial=0x%07X -> rc=%d new=%d", (unsigned)rem, s_pcap_rc, s_pcap_new);
    } else {
        s_pcap_rc = -3;   /* aucune trame captée */
        s_pcap_remote = 0;
        ESP_LOGW(TAG, "PFX CAPTURE: aucune trame captee (n=%d)", n);
    }
    eg_capture_result(&s_egate, n >= 64, s_pcap_rc, s_pcap_remote);   /* trame confirmee (#39) */
    s_pcap_done = true; s_pcap_active = false;
    vTaskDelete(NULL);
}
/* Params d'emission resolus depuis le PROFIL choisi dans la pyramide (porteuse de la marque, TE, bit
 * de repetition, RMT), recus a la capture d'enrolement, poses pour l'emission d'apprentissage, puis
 * graves dans la fiche du volet au save (issue #111). Tri-etat tx_override_t pour rpt/rmt. */
static enrol_tx_t s_enrol_tx = { 0, 0, TXOVR_INHERIT, TXOVR_INHERIT };   /* regles dans enrol_tx.h (issue #159) */
static char      s_enrol_marque[SH_ID_LEN] = "";
/* cJSON bool/number -> tri-etat tx_override_t (absent = heriter). */
static uint8_t txovr_of(cJSON *j, const char *key) {
    cJSON *x = cJSON_GetObjectItem(j, key);
    if (!cJSON_IsBool(x) && !cJSON_IsNumber(x)) return TXOVR_INHERIT;
    return (cJSON_IsTrue(x) || (cJSON_IsNumber(x) && x->valuedouble != 0)) ? TXOVR_ON : TXOVR_OFF;
}
/* Reglages du panneau avance portes par une requete (capture ET apprentissage) : une cle absente vaut
 * « heriter ». Un seul lecteur, pour que les deux requetes ne divergent pas. */
static enrol_tx_t enrol_tx_request(cJSON *j) {
    cJSON *fk = cJSON_GetObjectItem(j, "freq_khz"), *tu = cJSON_GetObjectItem(j, "te_us");
    return (enrol_tx_t){ .freq_khz = cJSON_IsNumber(fk) ? (uint32_t)fk->valuedouble : 0,
                         .te_us    = cJSON_IsNumber(tu) ? (uint32_t)tu->valuedouble : 0,
                         .rpt = txovr_of(j, "tx_repeat_bit"), .rmt = txovr_of(j, "tx_rmt") };
}
/* Pose les reglages de la session sur la radio de l'enrolement (pfx_enrol). */
static void enrol_tx_apply(void) {
    tx_params_t tp = enrol_tx_params(&s_enrol_tx);
    pfx_enrol_set_tx_params(&tp);
}
/* Fin de session (identite deselectionnee, ou migree dans un volet) : le prochain enrolement repart du profil. */
static void enrol_tx_end(void) {
    enrol_tx_clear(&s_enrol_tx); s_enrol_marque[0] = 0;
    enrol_tx_apply();
}
static esp_err_t h_pfx_capture(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    cJSON *mo = cJSON_GetObjectItem(j, "model");
    s_pcap_model = cJSON_IsNumber(mo) ? (int)mo->valuedouble : -1;
    /* Reglages du profil (facultatifs) : memorises pour la fiche, et poses pour l'apprentissage. */
    enrol_tx_t request = enrol_tx_request(j);
    enrol_tx_capture(&s_enrol_tx, &request);
    s_pcap_khz = enrol_tx_listen_khz(&s_enrol_tx);
    strlcpy(s_enrol_marque, jstr(j, "marque") ?: "", SH_ID_LEN);
    enrol_tx_apply();
    cJSON_Delete(j);
    ESP_LOGW(TAG, "PFX CAPTURE: requete recue (model=%d, active=%d)", s_pcap_model, s_pcap_active);
    if (!s_pcap_active) {
        s_pcap_done = false; s_pcap_rc = 0; s_pcap_remote = 0; s_pcap_new = 0; s_pcap_active = true;
        /* Nouvelle tentative : l'identite d'avant est deselectionnee TOUT DE SUITE (compteur conserve
         * dans la table). Une capture ratee ne la remet pas : rien ne doit partir avec elle. */
        eg_capture_start(&s_egate);
        eremote_open();
        pfx_enrol_forget();
        BaseType_t ok = xTaskCreate(pfx_capture_task, "pfxcap", 4096, NULL, 6, NULL);
        if (ok != pdPASS) {
            s_pcap_active = false; eg_capture_result(&s_egate, false, -1, 0);
            ESP_LOGE(TAG, "PFX CAPTURE: xTaskCreate ECHEC");
        }
    }
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}
static esp_err_t h_pfx_capture_poll(httpd_req_t *r) {
    pfx_ident_t id; pfx_enrol_get(&id);
    char hex[12];
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "active", s_pcap_active ? 1 : 0);
    cJSON_AddNumberToObject(o, "done", s_pcap_done ? 1 : 0);
    cJSON_AddNumberToObject(o, "rc", s_pcap_rc);
    cJSON_AddNumberToObject(o, "new", s_pcap_new);
    snprintf(hex, sizeof(hex), "0x%07X", (unsigned)s_pcap_remote); cJSON_AddStringToObject(o, "remote", hex);
    snprintf(hex, sizeof(hex), "0x%07X", (unsigned)id.serial);     cJSON_AddStringToObject(o, "serial", hex);
    cJSON_AddNumberToObject(o, "counter", id.counter);
    /* Identite reprise et deja portee par un volet virtuel : l'UI le signale et propose une
     * identite neuve (issue #53, une identite partagee fait bouger plusieurs moteurs). */
    char used[SH_ID_LEN];
    if (s_pcap_done && s_pcap_rc == 0 && !s_pcap_new && shutters_virt_name_for_serial(id.serial, used, sizeof(used)))
        cJSON_AddStringToObject(o, "used_by", used);
    char *js = cJSON_PrintUnformatted(o); cJSON_Delete(o);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js ? js : "{}");
    free(js);
    return e;
}
/* Identite neuve a la place de celle reprise, juste apres une capture reussie (issue #53). */
static esp_err_t h_pfx_renew(httpd_req_t *r) {
    pfx_ident_t id; pfx_enrol_get(&id);
    int rc = -2;
    if (eg_learn_allowed(&s_egate) && s_egate.remote == id.remote) rc = pfx_enrol_renew();
    if (rc == 0) pfx_enrol_get(&id);
    char out[96];
    snprintf(out, sizeof(out), "{\"ok\":%d,\"rc\":%d,\"serial\":\"0x%07X\"}", rc == 0 ? 1 : 0, rc, (unsigned)id.serial);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}
/* /api/pfx : l'identite en cours, les modeles, et les reglages d'emission de la session (`tx`, memes noms et
 * memes tri-etats que la fiche d'un volet). L'ecran les affiche tels quels : ce qu'il montre est ce que le
 * boitier emettra (issue #159). */
static esp_err_t h_pfx_get(httpd_req_t *r) {
    pfx_ident_t id; bool active = pfx_enrol_get(&id);
    char serial[SH_SERIAL_LEN], remote[SH_SERIAL_LEN];
    snprintf(serial, sizeof(serial), "0x%07X", (unsigned)id.serial);
    snprintf(remote, sizeof(remote), "0x%07X", (unsigned)id.remote);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "active", active ? 1 : 0);
    cJSON_AddNumberToObject(o, "learn_ok", eg_learn_allowed(&s_egate) ? 1 : 0);
    cJSON_AddNumberToObject(o, "model", id.model);
    cJSON_AddStringToObject(o, "serial", serial);
    cJSON_AddNumberToObject(o, "idx", id.idx);
    cJSON_AddNumberToObject(o, "counter", id.counter);
    cJSON_AddStringToObject(o, "remote", remote);
    cJSON_AddStringToObject(o, "marque", s_enrol_marque);
    /* Telecommandes entendues depuis la capture : l'ecran dit avant l'enregistrement laquelle sera
     * associee, et quelles commandes manquent encore. */
    enrol_remote_t heard = eremote_snapshot();
    if (er_is_open(&heard, eremote_now_ms())) eremote_add_list(o, "heard", &heard, &id);
    cJSON *tx = cJSON_AddObjectToObject(o, "tx");
    cJSON_AddNumberToObject(tx, "freq_khz", s_enrol_tx.freq_khz);
    cJSON_AddNumberToObject(tx, "te_us", s_enrol_tx.te_us);
    cJSON_AddNumberToObject(tx, "tx_rpt", s_enrol_tx.rpt);
    cJSON_AddNumberToObject(tx, "tx_rmt", s_enrol_tx.rmt);
    cJSON *models = cJSON_AddArrayToObject(o, "models");
    int nm = pfx_enrol_model_count();
    for (int i = 0; i < nm; i++) {
        const pfx_model_t *m = pfx_enrol_model(i);
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "name", m->name);
        cJSON_AddStringToObject(e, "routine", m->routine);
        cJSON_AddItemToArray(models, e);
    }
    char *js = cJSON_PrintUnformatted(o); cJSON_Delete(o);
    if (!js) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "memoire");
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js);
    free(js);
    return e;
}
static esp_err_t h_pfx_learn(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    const char *why = eg_refusal(&s_egate);
    if (why) {   /* pas de capture reussie dans cette tentative : on n'emet RIEN */
        ESP_LOGW(TAG, "PFX APPRENTISSAGE refuse : %s", why);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "ok", 0);
        cJSON_AddStringToObject(o, "err", why);
        char *js = cJSON_PrintUnformatted(o); cJSON_Delete(o);
        esp_err_t e = httpd_resp_sendstr(r, js ? js : "{\"ok\":0}");
        free(js);
        return e;
    }
    /* Reglages du panneau avance, relus a l'emission (issue #159) : une valeur changee apres la capture
     * part bien dans la trame d'apprentissage. Sans corps (ancien client), ceux de la capture restent. */
    char *body = read_body(r);
    cJSON *j = body ? cJSON_Parse(body) : NULL; free(body);
    bool given = cJSON_IsObject(j) && j->child;
    enrol_tx_t request = enrol_tx_request(j);
    enrol_tx_learn(&s_enrol_tx, &request, given);
    if (given && jstr(j, "marque")) strlcpy(s_enrol_marque, jstr(j, "marque"), SH_ID_LEN);
    enrol_tx_apply();
    cJSON_Delete(j);
    int rc = pfx_enrol_emit_learn();
    return httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
}
static esp_err_t h_pfx_cmd(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    int rc = pfx_enrol_cmd(jstr(j, "cmd"));
    cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
}
static esp_err_t h_pfx_forget(httpd_req_t *r) {
    pfx_enrol_forget();
    eg_reset(&s_egate);
    eremote_close();
    enrol_tx_end();
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}
/* Enregistre l'identite virtuelle enrolee comme volet (onglet Volets + cover HA). */
/* members:[id1,id2,...] -> CSV (SH_MEMBERS_LEN). Une liste qui ne tient pas est
 * refusee, pas tronquee : les membres coupes seraient oublies sans que rien ne le
 * dise. Une liste de volets existants tient toujours. Renvoie la raison d'un refus,
 * NULL si la liste est bonne. */
static const char *members_csv(cJSON *j, char csv[SH_MEMBERS_LEN]) {
    int p = 0;
    csv[0] = 0;
    cJSON *mem = cJSON_GetObjectItem(j, "members"), *m;
    if (cJSON_IsArray(mem)) cJSON_ArrayForEach(m, mem) {
        const char *s = cJSON_GetStringValue(m);
        if (!s || !*s) continue;
        /* Un nom avec une virgule serait coupe en deux dans la liste : ce membre
         * ne recevrait rien. Refuse, avec la raison. */
        if (strchr(s, ',')) return "un volet membre a une virgule dans son nom";
        int n = snprintf(csv + p, SH_MEMBERS_LEN - p, "%s%s", p ? "," : "", s);
        if (n >= SH_MEMBERS_LEN - p) return "trop de membres";
        p += n;
    }
    return NULL;
}
/* Cree une centrale : {id, members:[id1,id2,...]} -> diffuse aux volets membres. */
static esp_err_t h_central(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *id = jstr(j, "id");
    char csv[SH_MEMBERS_LEN];
    const char *err = members_csv(j, csv);
    int rc = (id && *id && !err) ? shutters_create_central(id, csv) : -1;
    if (rc != 0 && !err && id && strchr(id, ',')) err = "virgule dans le nom";
    if (err) ESP_LOGW(TAG, "centrale '%s' refusee : %s", id ? id : "", err);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "ok", rc == 0 ? 1 : 0);
    if (err) cJSON_AddStringToObject(o, "err", err);
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o); cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js ? js : "{\"ok\":0}");
    free(js);
    return e;
}
/* Zone : {id, members:[id1,...]} -> les volets qui suivent ses mouvements ([] = aucun). */
static esp_err_t h_followers(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *id = jstr(j, "id");
    char csv[SH_MEMBERS_LEN];
    const char *err = members_csv(j, csv);
    int rc = (id && *id && !err) ? shutters_set_followers(id, csv, &err) : -1;
    if (err) ESP_LOGW(TAG, "suiveurs de '%s' refuses : %s", id ? id : "", err);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "ok", rc == 0 ? 1 : 0);
    if (err) cJSON_AddStringToObject(o, "err", err);
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o); cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js ? js : "{\"ok\":0}");
    free(js);
    return e;
}
/* Cree un volet Somfy RTS : {id, address} -> adresse 24 bits (chaine "0x..." / decimale, ou
 * nombre). Pas de capture d'identite (contrairement au Profalux) : on choisit l'adresse, puis
 * on appaire depuis l'UI (commande "prog"). */
/* Adresse Somfy lue EN ENTIER : une chaine (hexa "0x..." ou decimale) sans reste ni signe, ou un
 * nombre entier, et dans 1..SOMFY_RTS_ADDR_MAX. Avant, strtoul s'arretait au premier caractere
 * inattendu ("1junk" -> 1) et le masque 24 bits changeait l'adresse en silence ("0x1234567" ->
 * 0x234567, "-1" -> 0xFFFFFF) : le volet etait cree sous une autre adresse que celle saisie. */
static bool somfy_address_parse(const cJSON *a, uint32_t *out) {
    double v;
    if (cJSON_IsString(a) && a->valuestring) {
        const char *s = a->valuestring;
        if (!isxdigit((unsigned char)s[0])) return false;   /* ni vide, ni signe, ni espace */
        char *end = NULL;
        errno = 0;
        unsigned long u = strtoul(s, &end, 0);
        if (errno || !end || *end) return false;
        v = (double)u;
    } else if (cJSON_IsNumber(a)) {
        v = a->valuedouble;
        if (v != (double)(uint32_t)v) return false;   /* negatif, fractionnaire ou trop grand */
    } else return false;
    if (v < 1 || v > SOMFY_RTS_ADDR_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

/* Le refus d'une creation de volet virtuel, en clair. NULL si le volet est cree. */
static const char *create_refusal(sh_create_t rc) {
    switch (rc) {
        case SH_CREATED:              return NULL;
        case SH_CREATE_NAME_TOO_LONG: return "nom trop long (accents comptes double)";
        case SH_CREATE_NAME_TAKEN:    return "un appareil porte deja ce nom";
        case SH_CREATE_NO_RADIO:      return "aucune radio de cette carte ne couvre cette frequence";
        case SH_CREATE_NOT_SAVED:     return "enregistrement impossible";
        case SH_CREATE_INVALID:       break;
    }
    return "creation impossible";
}

static esp_err_t h_somfy_create(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *id = jstr(j, "id");
    uint32_t address = 0;
    const char *err = NULL;
    if (!id || !*id) err = "nom manquant";
    else if (strchr(id, ',')) err = "virgule dans le nom";
    else if (!somfy_address_parse(cJSON_GetObjectItem(j, "address"), &address))
        err = "adresse invalide : un nombre de 1 a 0xFFFFFF (24 bits)";
    else if (pfx_key_for_serial(address, NULL, NULL))
        err = "adresse reservee (ressemble a une identite Profalux 0x067), choisis-en une autre";
    sh_create_t rc = err ? SH_CREATE_INVALID : shutters_create_virtual_somfy(id, address);
    if (!err) err = create_refusal(rc);
    if (err) ESP_LOGW(TAG, "volet Somfy '%s' refuse : %s", id ? id : "", err);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "ok", rc == SH_CREATED ? 1 : 0);
    if (err) cJSON_AddStringToObject(o, "err", err);
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o); cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js ? js : "{\"ok\":0}");
    free(js);
    return e;
}
/* Cree un volet Bubendorff : {id}. Le boitier tire l'identite et la graine ; l'enrolement suit, commande "prog". */
static esp_err_t h_bubendorff_create(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *id = jstr(j, "id");
    const char *err = !id || !*id ? "nom manquant" : strchr(id, ',') ? "virgule dans le nom" : NULL;
    if (!err) err = create_refusal(shutters_create_virtual_bubendorff(id));
    if (err) ESP_LOGW(TAG, "volet Bubendorff '%s' refuse : %s", id ? id : "", err);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "ok", err ? 0 : 1);
    if (err) cJSON_AddStringToObject(o, "err", err);
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o); cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js ? js : "{\"ok\":0}");
    free(js);
    return e;
}
static esp_err_t h_rejeu_create(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *id = jstr(j, "id");
    int type = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "type"));   /* dev_type_t */
    const char *err = NULL;
    if (!id || !*id) err = "nom manquant";
    else if (strchr(id, ',')) err = "virgule dans le nom";
    int rc = err ? -1 : shutters_create_rejeu(id, (uint8_t)type);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "ok", rc == 0 ? 1 : 0);
    if (err) cJSON_AddStringToObject(o, "err", err);
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o); cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js ? js : "{\"ok\":0}");
    free(js);
    return e;
}
static esp_err_t h_rejeu_capture(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    const char *id = jstr(j, "id"), *cmd = jstr(j, "cmd");
    int radio = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "radio"));
    uint32_t freq_khz = (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItem(j, "freq_khz"));   /* freq du profil de marque (0 = porteuse de la radio) */
    /* Profil RX du protocole (depuis profiles.json, porte par l'UI pyramide) : (re)pose debit et
     * bande passante de demodulation AVANT la capture, exactement comme h_capture_start. Re-applique
     * a CHAQUE capture de rejeu -> l'etat au boot (s_cap_drate_baud init 0) ne recasse plus le rejeu
     * (E4). Absent = config courante (agnostique). */
    cJSON *drj = cJSON_GetObjectItem(j, "datarate_baud");
    cJSON *bwj = cJSON_GetObjectItem(j, "bandwidth_khz");
    if (cJSON_IsNumber(drj) && cJSON_IsNumber(bwj))
        cc1101_set_capture_rx((uint32_t)drj->valuedouble, (uint32_t)bwj->valuedouble);
    int n = (id && cmd) ? shutters_rejeu_capture(id, cmd, radio, freq_khz) : -1;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "n", n);
    char *js = cJSON_PrintUnformatted(o);
    cJSON_Delete(o); cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js ? js : "{\"n\":-1}");
    free(js);
    return e;
}
/* ── io-homecontrol (2-FSK 868, experimental #87) : capture/ecoute pour l'enrolement io.
 * EXCLUSIF de l'ecoute PFX (un seul protocole radio a la fois). Pilotent le backend radio_io_*. ── */
static int hex_to_frame(const char *hex, uint8_t *frame, int max) {
    if (!hex) return -1;
    size_t len = strlen(hex);
    if (len < 40 || len % 2 != 0 || (int)(len / 2) > max) return -1;   /* >= 20 octets : un 0x2e */
    for (size_t i = 0; i < len; i++) if (!isxdigit((unsigned char)hex[i])) return -1;
    for (size_t i = 0; i < len / 2; i++) {
        unsigned b;
        if (sscanf(hex + 2 * i, "%2x", &b) != 1) return -1;
        frame[i] = (uint8_t)b;
    }
    return (int)(len / 2);
}
/* Valeur du champ "kind" qui demande le PROG (IO_SNIFF de ui/src/domain.ts) ; toute autre = une commande. */
static const char IO_SNIFF_KIND_ENROLL[] = "enroll";
static esp_err_t h_io_sniff(httpd_req_t *r) {
    /* Corps optionnel {"kind":"cmd"|"enroll","freq_khz":N} : geste 1 ecoute une commande 0x00 au canal
     * par defaut (freq_khz absent/0) et MESURE la porteuse reelle (renvoyee en "freq_khz") ; geste 2
     * ecoute le 0x30 a cette porteuse apprise (freq_khz fourni). Defaut cmd (retrocompatible). */
    io_sniff_kind_t kind = IO_SNIFF_CMD;
    uint32_t freq_khz = 0;
    /* "cmd" : la trame du geste 1. Le PROG attendu est celui de CETTE telecommande. */
    uint8_t src[3];
    bool has_src = false;
    char *body = read_body(r);
    if (body) {
        cJSON *j = cJSON_Parse(body);
        const char *k = jstr(j, "kind");
        if (k && strcmp(k, IO_SNIFF_KIND_ENROLL) == 0) kind = IO_SNIFF_ENROLL;
        uint8_t cmd[32];
        const int clen = hex_to_frame(jstr(j, "cmd"), cmd, sizeof cmd);
        has_src = clen > 0 && io_frame_src(cmd, clen, src);
        cJSON *fq = cJSON_GetObjectItem(j, "freq_khz");
        if (cJSON_IsNumber(fq) && fq->valuedouble > 800000 && fq->valuedouble < 1000000) freq_khz = (uint32_t)fq->valuedouble;
        cJSON_Delete(j);
    }
    free(body);
    uint8_t frame[32];
    const uint32_t timeout_ms = kind == IO_SNIFF_ENROLL ? 20000u : 8000u;
    const char *gesture = kind == IO_SNIFF_ENROLL ? "GESTE 2 (ecoute du PROG)" : "GESTE 1 (capter la telecommande)";
    io_trace_event("%s : ecoute %u s a %u kHz (0 = canal par defaut)", gesture, (unsigned)(timeout_ms / 1000), (unsigned)freq_khz);
    int n = radio_io_sniff(frame, sizeof frame, timeout_ms, kind, freq_khz, has_src ? src : NULL);
    httpd_resp_set_type(r, "application/json");
    if (n <= 0) {
        io_trace_event("%s : RIEN capte", gesture);
        io_trace_flush();
        return httpd_resp_sendstr(r, "{\"ok\":0}");
    }
    char hex[2 * sizeof(frame) + 1];
    for (int i = 0; i < n && i < (int)sizeof(frame); i++) sprintf(&hex[i * 2], "%02X", frame[i]);
    /* La reponse HTTP porte la trame entiere (l'interface la renvoie a l'appairage) ; les journaux, non. */
    char shown[sizeof hex];
    io_frame_hex_public(frame, n, shown, sizeof shown);
    io_trace_event("%s : capte %d o, porteuse mesuree %u kHz : %s", gesture, n, (unsigned)io_radio_last_carrier_khz(), shown);
    io_trace_flush();
    /* Banniere de journal auto-explicatif : marque l'etape franchie (geste 1 = commande 0x00, ou le
     * 0x30 si une capture d'enrolement separee est demandee) avec la trame et sa porteuse mesuree. */
    ESP_LOGW(TAG, "===== io ETAPE : %s captee (%d o, %u kHz) : %s =====",
             kind == IO_SNIFF_ENROLL ? "PROG (0x30 ou 0x2e)" : "commande 0x00 (geste 1, bouton)",
             n, (unsigned)io_radio_last_carrier_khz(), shown);
    char out[160];
    /* freq_khz : porteuse reelle mesuree de l'appareil (canal + FREQEST), a ranger dans le parametre
     * frequence par appareil au geste 3. Le navigateur ne s'en sert qu'apres une capture de commande. */
    snprintf(out, sizeof out, "{\"ok\":1,\"len\":%d,\"frame\":\"%s\",\"freq_khz\":%u}", n, hex, (unsigned)io_radio_last_carrier_khz());
    return httpd_resp_sendstr(r, out);
}
/* Appairage io 1W en trois actions. Geste 1 (ailleurs, /api/io/sniff kind=cmd) capte UNE commande ;
 * geste 2 (/api/io/sniff kind=enroll) capte le 0x30 du PROG sans emission ; geste 3 ICI presente
 * notre identite au clic humain distinct. Rien en dur dans le code
 * (les codes d'action vivent dans profiles.json). Corps JSON :
 *   { "freq_khz":N,
 *     "cmd":"<hex 0x00 d'un bouton quelconque>",
 *     "overlay":{ "up":[[2,"0x00"]], "stop":[[2,"0xD2"]], "down":[[2,"0xC8"]] } }
 * "enroll" contient la trame du PROG deja capturee, ou "moved" dit que le volet a bouge sans qu'on l'entende.
 * Sans l'un ni l'autre, l'ancien flux fusionne (ecoute puis appairage) reste accepte.
 * "man_id" : la marque DECLAREE par le profil choisi. Elle ne sert que si le 0x30 n'a pas ete entendu : c'est elle
 * qui decide de la forme de l'appairage (suite complete pour une Somfy, 0x30 seul sinon).
 * La commande 0x00 donne cmd_target + le gabarit de charge utile + basse conso (variable de l'appareil) ;
 * l'overlay (lu de profiles.json par le navigateur, declare par marque) pose les octets d'action sur le
 * gabarit pour former monter/stop/descendre ; le 0x30 capte donne enroll_target + man_id + basse conso +
 * statut. La porteuse est geree par appareil (volet_t.freq_khz, apprise au geste 1). Jamais de 0x39. */

/* Appairage : le traitement est entoure pour que CHAQUE sortie (refus, echec, succes) laisse sa cause
 * dans la trace persistante, avec la place restante en memoire de configuration au moment du clic. */
static esp_err_t io_pair_1w_run(httpd_req_t *r);
static esp_err_t h_io_pair_1w(httpd_req_t *r) {
    nvs_stats_t nv = {0};
    nvs_get_stats(NULL, &nv);
    io_trace_event("GESTE 3 (Appairer) : clic recu, %u entrees disponibles en memoire de configuration", (unsigned)nv.available_entries);
    esp_err_t e = io_pair_1w_run(r);
    io_trace_event("GESTE 3 : fin du traitement");
    io_trace_flush();
    return e;
}
/* Adresse io (3 octets) en entier, comme virt_serial. */
#define IO_ADDR(b) (((uint32_t)(b)[0] << 16) | ((uint32_t)(b)[1] << 8) | (b)[2])
static esp_err_t io_pair_1w_run(httpd_req_t *r) {
    char *body = read_body(r);
    if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!cJSON_IsObject(j)) { cJSON_Delete(j); return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "objet json attendu"); }
    /* Avant toute emission : sans place, le moteur apprendrait une identite que rien ne piloterait. */
    if (!shutters_has_room()) {
        cJSON_Delete(j);
        io_trace_event("GESTE 3 : REFUSE avant emission, liste des appareils pleine");
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "liste des appareils pleine : supprime un appareil avant d'en appairer un autre");
    }

    /* Geste 1 : UNE capture commande (0x00) -> gabarit + cmd_target + low_power (le variable de CET
     * appareil). Les 3 ordres se DERIVENT en posant les octets d'action (bouton [2], fin [5]...) depuis
     * l'overlay DECLARE de la marque (profiles.json, lu par le navigateur, pas en dur dans le code).
     * Geste 2 : le 0x30 du PROG -> enroll_target + man_id + f[1] + statut. Rien d'invente : le gabarit et
     * les cibles sont captes de l'appareil, les codes d'action sont declares par marque. */
    uint8_t frame[32];
    io_profile_t profile;
    memset(&profile, 0, sizeof profile);
    bool profok = true;
    int clen = hex_to_frame(jstr(j, "cmd"), frame, sizeof frame);
    /* gabarit range dans le slot UP ; remplit cmd_target + low_power + payload[UP] */
    if (!(clen > 0 && io_profile_from_capture(frame, clen, &profile, IO_ACTION_UP) == 0)) profok = false;
    uint8_t remote[3] = {0};
    if (profok && !io_frame_src(frame, clen, remote)) profok = false;
    if (profok) {
        uint8_t tlen = profile.payload_len[IO_ACTION_UP];
        memcpy(profile.payload[IO_ACTION_STOP], profile.payload[IO_ACTION_UP], tlen);
        memcpy(profile.payload[IO_ACTION_DOWN], profile.payload[IO_ACTION_UP], tlen);
        profile.payload_len[IO_ACTION_STOP] = tlen;
        profile.payload_len[IO_ACTION_DOWN] = tlen;
        /* overlay de la marque : pour chaque action, liste de [offset, "0xHH"] posee sur le gabarit */
        cJSON *ov = cJSON_GetObjectItem(j, "overlay");
        static const struct { const char *k; io_action_t a; } ovk[IO_ACTION_COUNT] = {
            { "up", IO_ACTION_UP }, { "stop", IO_ACTION_STOP }, { "down", IO_ACTION_DOWN } };
        for (int i = 0; profok && i < IO_ACTION_COUNT; i++) {
            cJSON *acts = ov ? cJSON_GetObjectItem(ov, ovk[i].k) : NULL;
            if (!cJSON_IsArray(acts)) { profok = false; break; }   /* overlay obligatoire : sinon on devinerait */
            cJSON *pair;
            cJSON_ArrayForEach(pair, acts) {
                cJSON *po = cJSON_IsArray(pair) ? cJSON_GetArrayItem(pair, 0) : NULL;
                cJSON *pv = cJSON_IsArray(pair) ? cJSON_GetArrayItem(pair, 1) : NULL;
                uint8_t vb;
                if (!cJSON_IsNumber(po) || !cJSON_IsString(pv) || hex_bytes(pv->valuestring, &vb, 1) != 1) { profok = false; break; }
                int off = (int)po->valuedouble;
                if (off < 0 || off >= tlen) { profok = false; break; }
                profile.payload[ovk[i].a][off] = vb;
            }
        }
    }
    /* Porteuse APPRISE au geste 1 (canal + FREQEST), rangee dans le parametre frequence par appareil
     * existant (comme Profalux) : elle sert a ecouter/emettre a la bonne frequence, puis les commandes
     * l'utilisent via volet_t.freq_khz. 0 = canal par defaut. Lue ici car la capture live du 0x30 ecoute
     * a cette porteuse. */
    cJSON *fqj = cJSON_GetObjectItem(j, "freq_khz");
    uint32_t freq_khz = (cJSON_IsNumber(fqj) && fqj->valuedouble > 800000 && fqj->valuedouble < 1000000)
                            ? (uint32_t)fqj->valuedouble : 0;
    /* Nouveau flux : le navigateur fournit le 0x30 capture au geste precedent ; aucune attente radio
     * n'est refaite et l'identite part au clic. Repli compatible : sans "enroll", capture live puis
     * attente de fin de ceremonie comme avant. */
    const char *enroll_hex = jstr(j, "enroll");
    /* "moved" : l'ecoute n'a rien donne, mais l'utilisateur a VU le volet faire son va-et-vient. */
    const bool moved = !(enroll_hex && *enroll_hex) && cJSON_IsTrue(cJSON_GetObjectItem(j, "moved"));
    const bool separate_actions = (enroll_hex && *enroll_hex) || moved;
    cJSON *manj = cJSON_GetObjectItem(j, "man_id");
    const uint8_t declared_man = cJSON_IsNumber(manj) && manj->valuedouble > 0 && manj->valuedouble < 256 ? (uint8_t)manj->valuedouble : 0;
    bool key_heard = false;   /* le 0x30 de la telecommande, qui porte sa marque */
    if (profok && moved) {
        io_enroll_defaults(&profile);
        io_trace_event("GESTE 3 : PROG non entendu, volet vu en mouvement par l'utilisateur, destination et statut habituels");
    } else if (profok) {
        int n;
        if (separate_actions) n = hex_to_frame(enroll_hex, frame, sizeof frame);
        else                  n = radio_io_sniff(frame, sizeof frame, 20000, IO_SNIFF_ENROLL, freq_khz, remote);
        profok = n > 0 && io_prog_from_capture(frame, n, remote, &profile) == 0;
        key_heard = profok && !io_cmd_is_pair_confirm(io_frame_cmd(frame, n));
        /* DIAG enrolement : le 0x30 capte n'apparait pas dans l'ecoute permanente (en pause pendant le
         * sniff). On le logge ICI, avec l'horodatage ESP, pour mesurer a distance le delai capture->emission
         * et le situer dans la ceremonie PROG (son 0x2E arrive ~1,9 s plus tard). Rien n'est modifie au flux. */
        if (profok) {
            char ehex[2 * sizeof(frame) + 1];
            io_frame_hex_public(frame, n, ehex, sizeof ehex);
            ESP_LOGW(TAG, "===== io ETAPE : trame du PROG captee (%d o, %u kHz) : %s =====",
                     n, (unsigned)io_radio_last_carrier_khz(), ehex);
        }
    }
    if (profok && !key_heard && declared_man) profile.man_id = declared_man;
    if (!profok) {
        cJSON_Delete(j);
        io_trace_event("GESTE 3 : REFUSE avant emission, commande, overlay ou trame 0x30 du PROG invalide");
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "enrolement : commande, overlay et trame 0x30 du PROG requis");
    }
    uint8_t src[3], key[16], x4[4] = {0};
    bool derived = false;
    /* Notre identite : adresse et alea R tires a chaque appairage (esp_fill_random). Une adresse
     * deja rangee dans io_store est retiree au sort : jamais deux cles pour la meme source. */
    for (int attempt = 0; attempt < 16 && !derived; attempt++) {
        uint8_t rnd[19], stored[16];
        esp_fill_random(rnd, sizeof rnd);
        if (!io_make_random_identity(rnd, 0, src, key, x4)) break;
        memset(rnd, 0, sizeof rnd);
        if (!io_store_get_key(src, stored)) derived = true;
    }
    cJSON_Delete(j);
    if (!derived) {
        io_trace_event("GESTE 3 : ECHEC avant emission, aucune identite libre n'a pu etre tiree");
        return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "identite io non derivee");
    }
    ESP_LOGW(TAG, "io OpenProfalux : src=%02X%02X%02X tiree, X4=%02X%02X%02X%02X, cle R/X4 calculee",
                 src[0], src[1], src[2], x4[0], x4[1], x4[2], x4[3]);
    int rc = radio_io_enroll(&profile, src, key, freq_khz, !separate_actions);
    memset(key, 0, sizeof key);
    if (rc != 0) {
        io_trace_event("GESTE 3 : ECHEC de l'appairage %02X%02X%02X (cause dans les lignes APPAIRAGE et TX ci-dessus)", src[0], src[1], src[2]);
        return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "echec io : stockage ou emission ; pas de nouvel essai");
    }
    char id[SH_ID_LEN];
    snprintf(id, sizeof id, "io-%02X%02X%02X", src[0], src[1], src[2]);
    uint32_t serial = ((uint32_t)src[0] << 16) | ((uint32_t)src[1] << 8) | src[2];
    if (shutters_create_io_volet(id, serial) != 0) {
        io_trace_event("GESTE 3 : ECHEC APRES emission, le volet %s n'a pas pu etre enregistre, son identite est oubliee", id);
        radio_io_forget(src);   /* rien ne la piloterait */
        return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "appairage emis mais volet non cree : recommence l'appairage");
    }
    io_trace_event("GESTE 3 : volet %s cree (0x30 emis)", id);
    /* La telecommande du geste 1 commande ce volet : ses appuis feront suivre la position. Un echec n'annule rien. */
    const char *why = NULL;
    if (shutters_io_attach(id, IO_ADDR(remote), &why) != 0) ESP_LOGE(TAG, "io : telecommande d'origine non associee (%s)", why ? why : "?");
    /* Range la porteuse apprise dans le parametre frequence par appareil (meme champ que Profalux) :
     * les commandes io (radio_io_send(v->freq_khz)) l'utiliseront, et elle est editable dans l'avance. */
    if (freq_khz) shutters_set_tx_params(id, freq_khz, 0, -1, -1, 0, NULL);
    ESP_LOGW(TAG, "io : identite %s appairee, 0x30 emis (man_id 0x%02X)", id, profile.man_id);
    char out[120];
    snprintf(out, sizeof out, "{\"ok\":1,\"id\":\"%s\"}", id);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}

/* POST {"id":"...","on":true|false} : associe la telecommande d'origine d'un volet io deja appaire. on=true ecoute
 * UN appui (8 s, comme le geste 1) et retient son adresse ; on=false oublie celles du volet. N'emet rien. */
static esp_err_t h_io_remote(httpd_req_t *r) {
    char *body = read_body(r);
    if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    char id[SH_ID_LEN] = "";
    const char *given = jstr(j, "id");
    if (given) strlcpy(id, given, sizeof id);
    const bool on = cJSON_IsTrue(cJSON_GetObjectItem(j, "on"));
    cJSON_Delete(j);
    if (!shutters_is_io(id)) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "ce volet n'est pas un volet io");
    const char *why = NULL;
    int rc;
    httpd_resp_set_type(r, "application/json");
    if (on) {
        uint8_t frame[32], src[3];
        const int n = radio_io_sniff(frame, sizeof frame, 8000, IO_SNIFF_CMD, 0, NULL);
        if (n <= 0 || !io_frame_src(frame, n, src)) return httpd_resp_sendstr(r, "{\"ok\":0}");
        rc = shutters_io_attach(id, IO_ADDR(src), &why);
    } else {
        rc = shutters_io_detach(id, &why);
    }
    if (rc != 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, why ? why : "refus");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}
/* POST {"on":true|false} : met la radio en ecoute io 2-FSK continue ; chaque trame recue part au
 * journal ("Trame io captee (N octets) : ..."). Un POST sans corps rend juste l'etat courant. */
static esp_err_t h_io_listen(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    char *body = read_body(r);
    if (body) {
        cJSON *j = cJSON_Parse(body); free(body);
        if (j) {
            cJSON *on = cJSON_GetObjectItem(j, "on");
            if (cJSON_IsBool(on)) radio_set_io_listening(cJSON_IsTrue(on));
            cJSON_Delete(j);
        }
    }
    char out[32];
    snprintf(out, sizeof out, "{\"ok\":1,\"on\":%d}", radio_is_io_listening() ? 1 : 0);
    return httpd_resp_sendstr(r, out);
}
/* Repere de phase dans le journal io : le testeur clique AVANT un geste (PROG, passerelle...), on ecrit une
 * banniere dans /api/log pour segmenter la capture qu'on tire ensuite a distance. ?label=... */
static esp_err_t h_io_banner(httpd_req_t *r) {
    char label[48] = "repere", q[96];
    if (httpd_req_get_url_query_str(r, q, sizeof q) == ESP_OK)
        httpd_query_key_value(q, "label", label, sizeof label);
    ESP_LOGW(TAG, "===== REPERE : %s =====", label);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}
/* Vide les identites io stockees (NVS namespace iohc) pour repartir propre avant un test d'enrolement. */
static esp_err_t h_io_erase(httpd_req_t *r) {
    int n = radio_io_erase();
    if (n < 0) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "effacement io impossible");
    ESP_LOGW(TAG, "===== IO STORE VIDE (%d identites) =====", n);
    char out[48]; snprintf(out, sizeof out, "{\"ok\":1,\"erased\":%d}", n);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}
/* Envoie un fichier de trace tel quel ; absent = rien (ce n'est pas une erreur). */
static void io_trace_send_file(httpd_req_t *r, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char chunk[512];
    size_t k;
    while ((k = fread(chunk, 1, sizeof chunk, f)) > 0)
        if (httpd_resp_send_chunk(r, chunk, k) != ESP_OK) break;
    fclose(f);
}
/* GET : la trace persistante des gestes io, le fichier precedent puis le courant (ordre chronologique). */
static esp_err_t h_io_trace(httpd_req_t *r) {
    io_trace_flush();   /* ce qui attend en memoire part d'abord dans le fichier */
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    io_trace_send_file(r, IO_TRACE_OLD_FILE);
    io_trace_send_file(r, IO_TRACE_FILE);
    return httpd_resp_send_chunk(r, NULL, 0);
}
/* GET : autotest des deux couches radio (io 2-FSK et OOK Profalux), relues sur la puce. Aucune emission. */
static esp_err_t h_io_radio_check(httpd_req_t *r) {
    char io_desc[224] = "", ook_desc[224] = "";
    int bad = radio_phy_selfcheck(io_desc, sizeof(io_desc), ook_desc, sizeof(ook_desc));
    uint32_t checks = 0, nbad = 0;
    cc1101_phy_stats(&checks, &nbad);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", bad == 0);
    cJSON_AddStringToObject(j, "io", io_desc);
    cJSON_AddStringToObject(j, "ook", ook_desc);
    cJSON_AddNumberToObject(j, "phy_checks", checks);
    cJSON_AddNumberToObject(j, "phy_bad", nbad);
    char *out = cJSON_PrintUnformatted(j); cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, out ? out : "{}");
    free(out);
    return e;
}
/* POST : efface la trace. */
static esp_err_t h_io_trace_clear(httpd_req_t *r) {
    int rc = io_trace_clear();
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
}
static esp_err_t h_pfx_save_volet(httpd_req_t *r) {
    char *body = read_body(r); if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "json");
    /* L'identifiant tel que le volet le garde (SH_ID_LEN, comme shutters_create_virtual) : la suite
     * (reglages, association) designe le volet cree, pas le nom demande. */
    char name[SH_ID_LEN];
    strlcpy(name, jstr(j, "id") ?: "", sizeof(name));
    pfx_ident_t id; bool active = pfx_enrol_get(&id);
    int rc = -1;
    if (active && *name)
        rc = shutters_create_virtual(name, id.serial, id.counter);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "ok", rc == 0 ? 1 : 0);
    if (rc == 0) cJSON_AddStringToObject(o, "id", name);
    if (rc == 0) {
        /* Grave dans la fiche les params d'emission resolus du profil (issue #111) : la porteuse de la
         * marque, le TE, le bit de repetition et le RMT. Les commandes ulterieures de CE volet
         * reemettront avec SES valeurs, sans toucher aux autres marques sur la meme radio. L'UI peut
         * aussi surcharger chaque valeur dans le panneau avance ("marque" absente -> inchangee). */
        shutters_set_tx_params(name, s_enrol_tx.freq_khz, s_enrol_tx.te_us, s_enrol_tx.rpt, s_enrol_tx.rmt, 0,
                               s_enrol_marque[0] ? s_enrol_marque : NULL);   /* enrolement KeeLoq : pas de frame_bits */
        pfx_enrol_confirm(); pfx_enrol_forget(); eg_reset(&s_egate);   /* moteur valide ; l'identite vit desormais dans le volet */
        enrol_tx_end();
        follow_original_remote(name, &id, o);   /* la vraie telecommande suit le volet (position, nom, action) */
    }
    cJSON_Delete(j);
    char *js = cJSON_PrintUnformatted(o); cJSON_Delete(o);
    httpd_resp_set_type(r, "application/json");
    /* Sans memoire pour la reponse, l'issue reste dite : le volet est la, ou pas. */
    esp_err_t e = httpd_resp_sendstr(r, js ? js : (rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}"));
    free(js);
    return e;
}

/* ── /api/login + /api/logout + /api/session ────────────────────────────────
 * Ces trois routes sont enregistrees en ACCES LIBRE (reg_open) : exiger une
 * session pour pouvoir en ouvrir une serait circulaire. Elles ne divulguent
 * rien. /api/session ne dit que si une protection existe et si l'appelant
 * est deja connecte. */
static esp_err_t h_login(httpd_req_t *r) {
    if (!req_guard_ok(r)) return ESP_OK;   /* 403 deja envoye */
    char *body = read_body(r);
    httpd_resp_set_type(r, "application/json");
    if (!body) return httpd_resp_sendstr(r, "{\"ok\":0}");
    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) return httpd_resp_sendstr(r, "{\"ok\":0}");
    const char *p = jstr(j, "pass");

    bool ok = s_ui_pass[0] && p && ui_secret_equal(s_ui_pass, p);
    cJSON_Delete(j);

    if (!s_ui_pass[0]) return httpd_resp_sendstr(r, "{\"ok\":1,\"open\":1}");   /* pas de protection */
    if (!ok) {
        /* Freine le bourrage de mots de passe : ~1 essai/s max par requete.
         * Suffisant ici (LAN, mot de passe choisi par l'utilisateur) et sans
         * etat a maintenir par IP. */
        vTaskDelay(pdMS_TO_TICKS(1000));
        httpd_resp_set_status(r, "401 Unauthorized");
        return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"bad_pass\"}");
    }
    char tok[UI_TOKEN_LEN + 1];
    ui_sess_create(tok);
    char ck[128];
    /* HttpOnly : le jeton n'est pas lisible par du JS (limite le vol par XSS).
     * SameSite=Lax : pas d'envoi sur une requete cross-site (anti-CSRF de base).
     * Pas de Secure : l'UI est en HTTP simple, le cookie ne partirait jamais. */
    snprintf(ck, sizeof(ck), "opfx_sess=%s; Path=/; Max-Age=%d; HttpOnly; SameSite=Lax", tok, UI_SESS_TTL_S);
    httpd_resp_set_hdr(r, "Set-Cookie", ck);
    ESP_LOGI(TAG, "connexion UI reussie (session ouverte)");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}

static esp_err_t h_logout(httpd_req_t *r) {
    if (!req_guard_ok(r)) return ESP_OK;   /* 403 deja envoye */
    char tok[UI_TOKEN_LEN + 1] = "";
    if (ui_cookie_get(r, tok, sizeof(tok))) ui_sess_drop(tok);
    httpd_resp_set_hdr(r, "Set-Cookie", "opfx_sess=; Path=/; Max-Age=0; HttpOnly; SameSite=Lax");
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}

/* Etat d'authentification, consulte par l'UI au chargement pour decider
 * d'afficher la page de login ou l'application. */
static esp_err_t h_session(httpd_req_t *r) {
    char tok[UI_TOKEN_LEN + 1] = "";
    bool authed = !s_ui_pass[0] || (ui_cookie_get(r, tok, sizeof(tok)) && ui_sess_valid(tok));
    char out[64];
    snprintf(out, sizeof(out), "{\"protected\":%d,\"authed\":%d}", s_ui_pass[0] ? 1 : 0, authed ? 1 : 0);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}

/* Wrapper d'authentification : toute route passee a reg() est protegee via ce
 * trampoline. Centraliser ici garantit qu'aucune route ajoutee plus tard ne soit
 * oubliee : c'est le seul endroit ou les handlers sont enregistres. Les assets
 * statiques (/, style.css, app.js) passent par reg_open() : le navigateur doit
 * pouvoir afficher la page qui DEMANDE le mot de passe. */
/* Places des deux tables : routes protegees (reg, ci-dessous) et routes ouvertes (reg_open).
 * Le serveur web en deduit sa propre limite (max_uri_handlers, web_ui_start) : un seul nombre a
 * relever par table. Une route de trop n'est PAS enregistree (404) : depuis #42, 49 routes
 * protegees pour 48 places laissaient /api/central dehors. tools/check_routes.py (CI) compte les
 * reg(s, "...") et reg_open(s, "...") de ce fichier et echoue avant que ca se reproduise. */
#define MAX_ROUTES      90
#define MAX_OPEN_ROUTES 16
static esp_err_t (*s_route_h[MAX_ROUTES])(httpd_req_t *);
static int s_nroutes = 0;

static esp_err_t auth_trampoline(httpd_req_t *r) {
    int idx = (int)(intptr_t)r->user_ctx;
    if (idx < 0 || idx >= s_nroutes) return ESP_FAIL;
    if (!req_guard_ok(r)) return ESP_OK;   /* 403 deja envoye */
    if (!ui_auth_ok(r)) return ESP_OK;   /* 401 deja envoye */
    return s_route_h[idx](r);
}

/* Enregistre une route SANS authentification (assets statiques uniquement). */
static void reg_open(httpd_handle_t s, const char *uri, httpd_method_t m, esp_err_t (*h)(httpd_req_t *)) {
    httpd_uri_t u = { .uri = uri, .method = m, .handler = h };
    esp_err_t e = httpd_register_uri_handler(s, &u);
    if (e != ESP_OK) ESP_LOGE(TAG, "route NON enregistree: %s (%s) -> augmenter max_uri_handlers", uri, esp_err_to_name(e));
}

#ifndef REPORT_RELAY_URL
#define REPORT_RELAY_URL "https://www.isno.fr/support"   /* relais : ouvre l'issue + envoie l'email */
#endif

/* /api/report : l'utilisateur remplit {email, brand, model, note, purpose} dans l'UI ; on y joint
 * chip-id (MAC eFuse, stable au flash) + version + carte + la DERNIERE CAPTURE BRUTE (rfcap, OOK,
 * protocole-agnostique, aucun secret dedans) et on POST au relais www.isno.fr, qui ouvre l'issue
 * OpenProfalux et renvoie l'email de suivi. L'email ne part PAS dans l'issue : le relais le garde prive. */
static esp_err_t h_report(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    char *body = read_body(r);
    if (!body) return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"body\"}");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"json\"}");
    const char *email = jstr(j, "email");
    if (!email || !email[0]) { cJSON_Delete(j); return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"email\"}"); }
    const char *brand = jstr(j, "brand"), *model = jstr(j, "model");
    const char *note = jstr(j, "note"), *purpose = jstr(j, "purpose");

    uint8_t mac[6] = {0}; esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char chip[13];
    snprintf(chip, sizeof chip, "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    /* Le lot multi-trames (rfcap_frames_json) peut etre gros ; repli sur la capture simple si aucun lot. */
    char *cap = malloc(24576);
    if (!cap) { cJSON_Delete(j); return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"mem\"}"); }
    rfcap_frames_json(cap, 24576);

    cJSON *rep = cJSON_CreateObject();
    cJSON_AddStringToObject(rep, "chip_id", chip);
    cJSON_AddStringToObject(rep, "version", esp_app_get_description()->version);
    cJSON_AddStringToObject(rep, "board", TARGET_NAME);
    cJSON_AddStringToObject(rep, "email", email);
    cJSON_AddStringToObject(rep, "brand", brand ? brand : "");
    cJSON_AddStringToObject(rep, "model", model ? model : "");
    cJSON_AddStringToObject(rep, "note", note ? note : "");
    cJSON_AddStringToObject(rep, "purpose", (purpose && purpose[0]) ? purpose : "debug");
    cJSON_AddStringToObject(rep, "journal", cap);   /* capture brute (rfcap_last_json) jointe comme texte */
    free(cap); cJSON_Delete(j);
    char *payload = cJSON_PrintUnformatted(rep);
    cJSON_Delete(rep);
    if (!payload) return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"mem\"}");

    esp_http_client_config_t cfg = {
        .url = REPORT_RELAY_URL,
        .method = HTTP_METHOD_POST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    int plen = (int)strlen(payload), status = 0;
    esp_err_t err = ESP_FAIL;
    if (c) {
        esp_http_client_set_header(c, "Content-Type", "application/json");
        err = esp_http_client_open(c, plen);
        if (err == ESP_OK) {
            if (esp_http_client_write(c, payload, plen) >= 0) {
                esp_http_client_fetch_headers(c);
                status = esp_http_client_get_status_code(c);
            } else err = ESP_FAIL;
        }
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
    }
    free(payload);

    char out[96];
    if (err == ESP_OK && status >= 200 && status < 300)
        snprintf(out, sizeof out, "{\"ok\":1,\"status\":%d}", status);
    else
        snprintf(out, sizeof out, "{\"ok\":0,\"status\":%d,\"err\":\"relais\"}", status);
    return httpd_resp_sendstr(r, out);
}

/* ─── Controle cloud (app.isno.fr) : pairing, statut, toggle, oubli. ────────────────────────────
 * Le pairing appelle le serveur cloud /api/enroll avec un CODE, recoit le bundle (cert device signe
 * par la CA du broker), ECRIT les certs cloud (jamais colles a la main), pose cloud_uri/cloud_dev en
 * NVS et demarre le pont cloud. Le MQTT LOCAL n'est JAMAIS touche (pont additif). Re-pairer apres un
 * reflash : le cert vit dans le compte, pas dans le boitier. */
#ifndef CLOUD_DEFAULT_SERVER
#define CLOUD_DEFAULT_SERVER "https://app.isno.fr"
#endif

static esp_err_t h_cloud_status(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    char uri[160] = "", dev[40] = "", name[CLOUD_NAME_MAX] = ""; uint8_t on = 1;
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof uri; nvs_get_str(h, "cloud_uri", uri, &sz);
        sz = sizeof dev; nvs_get_str(h, "cloud_dev", dev, &sz);
        sz = sizeof name; if (nvs_get_str(h, CLOUD_NAME_NVS_KEY, name, &sz) != ESP_OK) name[0] = 0;
        nvs_get_u8(h, "cloud_on", &on);
        nvs_close(h);
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", 1);
    cJSON_AddBoolToObject(o, "paired", uri[0] != 0);
    cJSON_AddBoolToObject(o, "enabled", on != 0);
    cJSON_AddBoolToObject(o, "connected", mqtt_cloud_is_connected());
    cJSON_AddStringToObject(o, "server", uri);
    cJSON_AddStringToObject(o, "device_id", dev);
    cJSON_AddStringToObject(o, "name", name);   /* nom sur le portail, vide tant qu'il ne l'a pas transmis */
    char *s = cJSON_PrintUnformatted(o); cJSON_Delete(o);
    httpd_resp_sendstr(r, s ? s : "{\"ok\":0}"); free(s);
    return ESP_OK;
}

/* POST {code, server?} : echange le code de pairing contre le bundle et provisionne le cloud. */
/* Adresse du PORTAIL saisie (https://...), sinon celui par defaut. Une adresse d'un autre schema
 * (l'adresse mqtts:// du broker, longtemps preremplie dans ce champ) est ecartee : le client HTTP
 * echouait sur « No transport found ». */
static const char *portal_or_default(const char *s) {
    return (s && (!strncmp(s, "https://", 8) || !strncmp(s, "http://", 7))) ? s : CLOUD_DEFAULT_SERVER;
}

static esp_err_t h_cloud_pair(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    char *body = read_body(r);
    if (!body) return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"body\"}");
    cJSON *j = cJSON_Parse(body); free(body);
    if (!j) return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"json\"}");
    const char *code = jstr(j, "code"), *server = jstr(j, "server");
    if (!code || !code[0]) { cJSON_Delete(j); return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"code\"}"); }
    char url[200], payload[80];
    snprintf(url, sizeof url, "%s/api/enroll", portal_or_default(server));
    snprintf(payload, sizeof payload, "{\"code\":\"%s\"}", code);
    cJSON_Delete(j);
    char *resp = NULL;
    int status = cloud_http_post(url, payload, &resp);
    if (status < 200 || status >= 300 || !resp) {
        free(resp);
        char o[64]; snprintf(o, sizeof o, "{\"ok\":0,\"status\":%d,\"err\":\"enroll\"}", status);
        return httpd_resp_sendstr(r, o);
    }
    cJSON *b = cJSON_Parse(resp); free(resp);
    if (!b) return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"resp\"}");
    char devb[40];
    cloud_apply_t applied = cloud_apply_bundle(b, devb, sizeof devb);
    cJSON_Delete(b);
    if (applied != CLOUD_APPLY_OK) {
        char e[64]; snprintf(e, sizeof e, "{\"ok\":0,\"err\":\"%s\"}", cloud_apply_word(applied));
        return httpd_resp_sendstr(r, e);
    }
    char o[96]; snprintf(o, sizeof o, "{\"ok\":1,\"device_id\":\"%s\"}", devb);
    return httpd_resp_sendstr(r, o);
}

/* Appairage par QR code (« a la Netflix », cloud_grant.h). POST {server} : demande un code au
 * portail et rend {user_code, uri, expires_in} a afficher ; GET : ou en est-on (l'interface
 * interroge jusqu'a « ready »). */
static esp_err_t h_cloud_grant_start(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    char *body = read_body(r);
    cJSON *j = body ? cJSON_Parse(body) : NULL; free(body);
    /* deja connecte au cloud : on n'appaire pas par-dessus (une nouvelle identite remplacerait la
     * premiere, et la liaison TLS en cours plus les interrogations du portail epuisent la memoire,
     * mesure du 2026-11-15 : 16 o au plus bas). « Oublier » d'abord. */
    if (mqtt_cloud_is_connected()) { cJSON_Delete(j); return httpd_resp_sendstr(r, "{\"ok\":0,\"err\":\"paired\"}"); }
    char server[160]; snprintf(server, sizeof server, "%s", portal_or_default(j ? jstr(j, "server") : NULL));
    cJSON_Delete(j);
    size_t n = strlen(server);
    while (n && server[n - 1] == '/') server[--n] = 0;   /* « https://app.isno.fr/ » comme sans barre */
    char out[400];
    int rc = cloud_grant_start(server, out, sizeof out);
    if (rc != 0) { char o[64]; snprintf(o, sizeof o, "{\"ok\":0,\"status\":%d}", rc); return httpd_resp_sendstr(r, o); }
    return httpd_resp_sendstr(r, out);
}
static esp_err_t h_cloud_grant_status(httpd_req_t *r) {
    char out[400]; cloud_grant_status(out, sizeof out);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, out);
}

/* POST {on} : active ou coupe le cloud sans perdre le cert (le pairing reste). */
static esp_err_t h_cloud_toggle(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    char *body = read_body(r);
    cJSON *j = body ? cJSON_Parse(body) : NULL; free(body);
    /* « on » est OBLIGATOIRE et booleen : un corps vide ou sans « on » valait « off » et coupait le
     * cloud sans le vouloir (constate le 2026-11-13). */
    cJSON *onj = j ? cJSON_GetObjectItem(j, "on") : NULL;
    if (!cJSON_IsBool(onj)) {
        if (j) cJSON_Delete(j);
        return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "on attendu : true ou false");
    }
    int on = cJSON_IsTrue(onj);
    cJSON_Delete(j);
    char uri[160] = "", dev[40] = "";
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) {
        size_t sz = sizeof uri; nvs_get_str(h, "cloud_uri", uri, &sz);
        sz = sizeof dev; nvs_get_str(h, "cloud_dev", dev, &sz);
        nvs_set_u8(h, "cloud_on", on ? 1 : 0); nvs_commit(h); nvs_close(h);
    }
    /* demarrage ou arret faits par la tache de commande du cloud, pas ici */
    bool queued = (on && uri[0] && dev[0]) ? mqtt_cloud_request_start(uri, dev) : mqtt_cloud_request_stop();
    char o[64]; snprintf(o, sizeof o, "{\"ok\":%d,\"enabled\":%d}", queued ? 1 : 0, on ? 1 : 0);
    return httpd_resp_sendstr(r, o);
}

/* POST : oublie le cloud (stoppe, efface certs + cloud_uri/cloud_dev). */
static esp_err_t h_cloud_forget(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    mqtt_cloud_forget_all();
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}

/* GET /api/click : la carte Click du mikroBUS (click.c). */
static esp_err_t h_click(httpd_req_t *r) {
    char *js = oic_service_status_json();
    oic_read_soon();   /* la page est ouverte : la prochaine reponse aura une mesure fraiche */
    if (!js) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "mem");
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js);
    free(js);
    return e;
}

/* POST /api/click {"order","value"} : commande une entite de la carte Click (relais, lumiere).
 *                 {"send","value"}  : quand envoyer ses mesures a Home Assistant (oic_service_send). */
static esp_err_t h_click_order(httpd_req_t *r) {
    char *body = read_body_max(r, 128);
    if (!body) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body");
    cJSON *j = cJSON_Parse(body); free(body);
    const cJSON *o = cJSON_GetObjectItem(j, "order"), *s = cJSON_GetObjectItem(j, "send"), *v = cJSON_GetObjectItem(j, "value");
    const bool ok = cJSON_IsString(v) && (cJSON_IsString(o) ? oic_service_order(o->valuestring, v->valuestring)
                                                            : cJSON_IsString(s) && oic_service_send(s->valuestring, v->valuestring));
    cJSON_Delete(j);
    if (!ok) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "order");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}

/* GET /api/click/catalog : les Click publiees pour cette carte, retenues depuis le demarrage ; ?refresh=1 les relit. Lire
 * GitHub prend 7 s, mesurees sur une Super : dans une tache a part, sinon le serveur, qui n'en a qu'une, ne repond plus a
 * aucune page pendant ce temps. */
#define CLICK_LIST_REFRESH "refresh"
#define CLICK_LIST_STACK 4096
#define CLICK_LIST_PRIO  3
#define CLICK_LIST_MAX   2   /* une page rechargee pendant la lecture ; au-dela, la memoire passe avant */
static atomic_int s_click_lists;

static esp_err_t click_list_unavailable(httpd_req_t *r) {
    httpd_resp_set_status(r, "503 Service Unavailable");
    return httpd_resp_sendstr(r, "index");
}
static esp_err_t click_list_reply(httpd_req_t *r, char *js) {
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_sendstr(r, js);
    free(js);
    return e;
}
static bool click_list_refresh(httpd_req_t *r) {
    char query[32], value[4];
    return httpd_req_get_url_query_str(r, query, sizeof query) == ESP_OK
           && httpd_query_key_value(query, CLICK_LIST_REFRESH, value, sizeof value) == ESP_OK;
}
static void click_list_task(void *arg) {
    httpd_req_t *r = arg;
    char *js = click_list_refresh(r) ? oic_service_catalog_json() : oic_service_catalog();
    if (js) click_list_reply(r, js);
    else click_list_unavailable(r);
    httpd_req_async_handler_complete(r);
    atomic_fetch_sub(&s_click_lists, 1);
    vTaskDelete(NULL);
}
static esp_err_t h_click_catalog(httpd_req_t *r) {
    if (!BOARD_HAS_MIKROBUS) return click_list_unavailable(r);   /* aucune liste a attendre : pas de tache */
    char *known = click_list_refresh(r) ? NULL : oic_service_catalog_known();
    if (known) return click_list_reply(r, known);
    httpd_req_t *copy = NULL;
    if (atomic_fetch_add(&s_click_lists, 1) < CLICK_LIST_MAX && httpd_req_async_handler_begin(r, &copy) == ESP_OK) {
        if (xTaskCreate(click_list_task, "click_list", CLICK_LIST_STACK, copy, CLICK_LIST_PRIO, NULL) == pdPASS) return ESP_OK;
        click_list_unavailable(copy);
        httpd_req_async_handler_complete(copy);
        atomic_fetch_sub(&s_click_lists, 1);
        return ESP_OK;
    }
    atomic_fetch_sub(&s_click_lists, 1);
    return click_list_unavailable(r);
}

/* Enregistre une route PROTEGEE (toutes les routes sous "/api/"). */
static void reg(httpd_handle_t s, const char *uri, httpd_method_t m, esp_err_t (*h)(httpd_req_t *)) {
    if (s_nroutes >= MAX_ROUTES) { ESP_LOGE(TAG, "route NON enregistree: %s (table pleine)", uri); return; }
    s_route_h[s_nroutes] = h;
    httpd_uri_t u = { .uri = uri, .method = m, .handler = auth_trampoline,
                      .user_ctx = (void *)(intptr_t)s_nroutes };
    esp_err_t e = httpd_register_uri_handler(s, &u);
    if (e != ESP_OK) ESP_LOGE(TAG, "route NON enregistree: %s (%s) -> augmenter max_uri_handlers", uri, esp_err_to_name(e));
    else s_nroutes++;
}

/* Portail captif : point d'acces actif (configuration ou secours), toute adresse inconnue
 * (dont les tests de connexion des telephones : generate_204, hotspot-detect.html, connecttest.txt)
 * est redirigee vers la page de configuration ; le telephone ouvre alors le portail tout seul.
 * Hors point d'acces : 404 ordinaire. */
static esp_err_t h_not_found(httpd_req_t *r, httpd_err_code_t err) {
    (void)err;
    if (!wifi_bridge_ap_active()) { httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, NULL); return ESP_OK; }
    httpd_resp_set_status(r, "302 Found");
    httpd_resp_set_hdr(r, "Location", "http://192.168.4.1/#wifi");   /* directement l'onglet Wi-Fi */
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    httpd_resp_send(r, NULL, 0);
    return ESP_OK;
}

void web_ui_start(void) {
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = MAX_ROUTES + MAX_OPEN_ROUTES;   /* voir MAX_ROUTES : trop bas, les dernieres
                                    routes ne s'enregistrent pas (404) ; reg() et reg_open() le journalisent. */
    cfg.stack_size = 6144;   /* marge des gestionnaires ; l'envoi d'une mise a jour (esp_ota_end, gros consommateur) a sa tache, voir ota_upload_task */
    /* ROOT CAUSE "web UI morte au bout d'un moment" : sans lru_purge, une fois les
     * max_open_sockets pris (SPA qui poll en keep-alive), le httpd REFUSE toute nouvelle
     * connexion au lieu de recycler -> port 80 en connection-refused (MQTT non touche).
     * On recycle la socket la moins recente + un peu plus de sockets. */
    cfg.lru_purge_enable = true;
    /* Sessions = sockets lwIP moins ceux des autres : 3 internes au httpd, 1 par connexion MQTT
     * (locale et cloud, permanentes), 1 pour le client TLS ponctuel (verification GitHub, OTA par
     * URL, appairage). Soit 4 avec les 10 sockets par defaut, et pas le maximum 7 (sockets - 3) :
     * a 7, six sessions navigateur + MQTT epuisaient les 10 sockets, accept() echouait (errno 23,
     * ENFILE) AVANT la purge LRU, qui n'agit qu'a sessions pleines -> interface et OTA
     * injoignables tant qu'une page ouverte gardait ses sessions vivantes. La reserve comptait une
     * seule connexion MQTT : avec le cloud, l'errno 23 est revenu au chevauchement HA + cloud +
     * GitHub (mesure du 2026-11-14 sur l'ATOM). Une carte qui monte CONFIG_LWIP_MAX_SOCKETS gagne
     * des sessions d'elle-meme. */
#define HTTPD_INTERNAL_SOCKETS 3
#define MQTT_SOCKETS           2   /* broker local + broker cloud */
#define TLS_CLIENT_SOCKETS     1   /* GitHub, OTA par URL, appairage : un a la fois (tour TLS) */
#define RESERVED_SOCKETS (HTTPD_INTERNAL_SOCKETS + MQTT_SOCKETS + TLS_CLIENT_SOCKETS)
#if CONFIG_LWIP_MAX_SOCKETS < RESERVED_SOCKETS + 2
#error "CONFIG_LWIP_MAX_SOCKETS trop bas : il faut au moins 2 sessions web en plus des sockets reserves"
#endif
    cfg.max_open_sockets = CONFIG_LWIP_MAX_SOCKETS - RESERVED_SOCKETS;
    /* Fermeture qui attend que les donnees envoyees soient accusees (voir send_asset) : le
     * serveur ne sert la requete suivante qu'une fois le tampon d'envoi vide. Borne a
     * WEB_LINGER_S : un client parti ne bloque pas le serveur plus longtemps. */
#define WEB_LINGER_S 5
    cfg.enable_so_linger = true;
    cfg.linger_timeout = WEB_LINGER_S;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    httpd_handle_t s = NULL;
    if (httpd_start(&s, &cfg) != ESP_OK) { ESP_LOGE(TAG, "httpd start KO"); return; }
    httpd_register_err_handler(s, HTTPD_404_NOT_FOUND, h_not_found);   /* portail captif */
    ui_auth_reload();   /* charge le mot de passe UI (vide = UI ouverte) */
    /* Assets statiques NON proteges : sans eux le navigateur ne peut pas afficher
     * la page qui demande le mot de passe. Ils ne divulguent aucune donnee. */
    reg_open(s, "/",          HTTP_GET, h_index);
    reg_open(s, "/style.css", HTTP_GET, h_css);
    reg_open(s, "/app.js",    HTTP_GET, h_js);
    reg(s, "/profiles.json", HTTP_GET, h_profiles);   /* table de profils (protegee, soulage la table ouverte ; l'UI la fetch apres login) */
    /* Ouverts comme l'interface : le navigateur les demande sans cookie de session. */
    reg_open(s, "/manifest.webmanifest", HTTP_GET, h_manifest);
    reg_open(s, "/icon-192.png",         HTTP_GET, h_icon);
    /* Routes de session : libres par necessite (voir commentaire plus haut). */
    reg_open(s, "/api/login",   HTTP_POST, h_login);
    reg_open(s, "/api/logout",  HTTP_POST, h_logout);
    reg_open(s, "/api/session", HTTP_GET,  h_session);
    reg(s, "/api/status",  HTTP_GET,  h_status);
    reg(s, "/api/shutter", HTTP_POST, h_shutter);
    reg(s, "/api/volet/delete", HTTP_POST, h_volet_delete);
    reg(s, "/api/volet/rename", HTTP_POST, h_volet_rename);
    reg(s, "/api/volet/type",   HTTP_POST, h_volet_type);
    reg(s, "/api/learn/start",  HTTP_POST, h_learn_start);
    reg(s, "/api/learn/poll",   HTTP_GET,  h_learn_poll);
    reg(s, "/api/learn/assign", HTTP_POST, h_learn_assign);
    reg(s, "/api/learn/reassign", HTTP_POST, h_learn_reassign);
    reg(s, "/api/learn/adopt", HTTP_POST, h_learn_adopt);
    reg(s, "/api/rf/replay", HTTP_POST, h_rf_replay);
    reg(s, "/api/calibrate", HTTP_POST, h_calibrate);
    reg(s, "/api/volet/orientation", HTTP_POST, h_orientation);
    reg(s, "/api/volet/txparams", HTTP_POST, h_volet_txparams);
    reg(s, "/api/volet/followers", HTTP_POST, h_followers);
    reg(s, "/api/volet/order",       HTTP_POST, h_volet_order);
    reg(s, "/api/remote",    HTTP_POST, h_remote);
    reg(s, "/api/remote/delete", HTTP_POST, h_remote_delete);
    reg(s, "/api/remote/create_volet", HTTP_POST, h_remote_create_volet);
    reg(s, "/api/remote/attach", HTTP_POST, h_remote_attach);
    reg(s, "/api/remote/ignore", HTTP_POST, h_remote_ignore);
    reg(s, "/api/remote/unignore", HTTP_POST, h_remote_unignore);
    reg(s, "/api/config",    HTTP_GET,  h_config_get);
    reg(s, "/api/config",    HTTP_POST, h_config_post);
    reg(s, "/api/click/catalog", HTTP_GET, h_click_catalog);
    reg(s, "/api/click", HTTP_POST, h_click_order);
    reg(s, "/api/click", HTTP_GET, h_click);   /* carte Click du mikroBUS : etat et mesures */
    reg(s, "/api/ota/status",   HTTP_GET,  h_ota_status);
    reg(s, "/api/ota/check",    HTTP_POST, h_ota_check);
    reg(s, "/api/ota/upload",   HTTP_POST, h_ota_upload);
    reg(s, "/api/ota/rollback", HTTP_POST, h_ota_rollback);
    reg(s, "/api/sched",        HTTP_GET,  h_sched_get);
    reg(s, "/api/sched",        HTTP_POST, h_sched_post);
    reg(s, "/api/ota/pull",     HTTP_POST, h_ota_pull);
    reg(s, "/api/ota/launcher", HTTP_POST, h_ota_launcher);   /* carte ISNO : le launcher met a jour depuis le hub */
    reg(s, "/api/frames",       HTTP_GET,  h_frames);
    reg(s, "/api/rf",           HTTP_GET,  h_rf);
    reg(s, "/api/rx/calibrate", HTTP_POST, h_rx_calibrate);
    reg(s, "/api/rx/calibrate", HTTP_GET,  h_rx_calibrate_status);
    reg(s, "/api/rx/sweep",     HTTP_POST, h_rx_sweep);
    reg(s, "/api/rx/sweep",     HTTP_GET,  h_rx_sweep_status);
    reg(s, "/api/capture/start",  HTTP_POST, h_capture_start);   /* capture OOK brute (issue #95) */
    reg(s, "/api/capture/multi",  HTTP_POST, h_capture_multi);   /* capture multi-trames pour le rapport */
    reg(s, "/api/capture/last",   HTTP_GET,  h_capture_last);
    reg(s, "/api/capture/replay", HTTP_POST, h_capture_replay);
    reg(s, "/api/report", HTTP_POST, h_report);   /* rapport de capture radio : POST au relais www.isno.fr -> issue + email */
    reg(s, "/api/diag",         HTTP_GET,  h_diag);
    reg(s, "/api/radios",       HTTP_GET,  h_radios);
    reg(s, "/api/health",       HTTP_GET,  h_health);
    reg(s, "/api/diag/tx",      HTTP_POST, h_diag_tx);
    reg(s, "/api/backup",       HTTP_GET,  h_backup);
    reg(s, "/api/log",          HTTP_GET,  h_log);
    reg(s, "/api/restore",      HTTP_POST, h_restore);
    reg(s, "/api/restore/undo", HTTP_GET,  h_restore_undo_get);
    reg(s, "/api/restore/undo", HTTP_POST, h_restore_undo);
    reg(s, "/api/mqtt/discover", HTTP_GET, h_mqtt_discover);
    reg(s, "/api/pfx",        HTTP_GET,  h_pfx_get);
    reg(s, "/api/pfx/capture", HTTP_POST, h_pfx_capture);
    reg(s, "/api/pfx/capture/poll", HTTP_GET, h_pfx_capture_poll);
    reg(s, "/api/pfx/renew", HTTP_POST, h_pfx_renew);
    reg(s, "/api/pfx/learn",  HTTP_POST, h_pfx_learn);
    reg(s, "/api/pfx/cmd",    HTTP_POST, h_pfx_cmd);
    reg(s, "/api/pfx/forget", HTTP_POST, h_pfx_forget);
    reg(s, "/api/pfx/save_volet", HTTP_POST, h_pfx_save_volet);
    reg(s, "/api/central", HTTP_POST, h_central);
    reg(s, "/api/somfy/create", HTTP_POST, h_somfy_create);
    reg(s, "/api/bubendorff/create", HTTP_POST, h_bubendorff_create);
    reg(s, "/api/rejeu/create", HTTP_POST, h_rejeu_create);
    reg(s, "/api/rejeu/capture", HTTP_POST, h_rejeu_capture);
    reg(s, "/api/cloud/status", HTTP_GET,  h_cloud_status);   /* controle cloud app.isno.fr */
    reg(s, "/api/cloud/pair",   HTTP_POST, h_cloud_pair);     /* code de pairing -> bundle + demarrage */
    reg(s, "/api/cloud/grant",  HTTP_POST, h_cloud_grant_start);    /* appairage par QR code */
    reg(s, "/api/cloud/grant",  HTTP_GET,  h_cloud_grant_status);
    reg(s, "/api/cloud/toggle", HTTP_POST, h_cloud_toggle);   /* active/coupe sans perdre le cert */
    reg(s, "/api/cloud/forget", HTTP_POST, h_cloud_forget);   /* oubli complet */
    reg(s, "/api/io/pair/1w", HTTP_POST, h_io_pair_1w);
    reg(s, "/api/io/sniff",  HTTP_POST, h_io_sniff);   /* io-homecontrol : capture d'une trame (experimental, #87) */
    reg(s, "/api/io/remote", HTTP_POST, h_io_remote);  /* telecommande d'origine d'un volet io : suivi de position */
    reg(s, "/api/io/listen", HTTP_POST, h_io_listen);  /* io-homecontrol : ecoute io permanente ON/OFF (#87) */
    reg(s, "/api/io/banner", HTTP_POST, h_io_banner);  /* repere de phase dans le journal (capture segmentee) */
    reg(s, "/api/io/erase",  HTTP_POST, h_io_erase);   /* vide les identites io stockees */
    reg(s, "/api/io/trace",  HTTP_GET,  h_io_trace);         /* trace persistante des gestes io (SPIFFS) */
    reg(s, "/api/io/trace",  HTTP_POST, h_io_trace_clear);   /* efface la trace */
    reg(s, "/api/io/radio-check", HTTP_GET, h_io_radio_check);   /* autotest des couches radio, sans emission */
    ESP_LOGI(TAG, "HTTP UI demarree");
}
