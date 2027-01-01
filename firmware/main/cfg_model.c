/* Config persistante des volets : serialisation JSON et rangement. Voir cfg_model.h. */
#include "cfg_model.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if __has_include(<bsd/string.h>)
#include <bsd/string.h>   /* strlcpy sur PC (banc de test) ; newlib la fournit sur l'ESP32 */
#endif
#include "esp_log.h"
#include "cover_attrs.h"   /* slug et identifiant stable d'un appareil (unite pure) */

static const char *TAG = "cfg_model";

/* ── Membres d'une centrale ── */
int cfg_volet_set_members(volet_t *v, const char *csv) {
    size_t n = csv ? strlen(csv) : 0;
    if (n >= SH_MEMBERS_LEN) return -1;
    char *copy = NULL;
    if (n && !(copy = strdup(csv))) return -1;
    free(v->members);
    v->members = copy;
    return 0;
}
void cfg_volet_release(volet_t *v) {
    free(v->members);
    v->members = NULL;
    free(v->rejeu);
    v->rejeu = NULL;
}
void cfg_model_remove(const cfg_model_t *m, int idx) {
    int n = *m->nvolets;
    if (idx < 0 || idx >= n) return;
    cfg_volet_release(&m->volets[idx]);
    memmove(&m->volets[idx], &m->volets[idx + 1], (size_t)(n - idx - 1) * sizeof(volet_t));
    memset(&m->volets[n - 1], 0, sizeof(volet_t));   /* la place liberee ne partage plus de liste */
    (*m->nvolets)--;
}
/* Meme decoupage que l'ancien parcours (copie + strtok_r + espaces de tete),
 * sans tampon : un tampon fixe etait ce qui tronquait la liste. */
const char *cfg_members_next(const char *p, char id[SH_ID_LEN]) {
    if (!p) return NULL;
    while (*p == ',') p++;
    if (!*p) return NULL;
    while (*p == ' ') p++;
    size_t n = strcspn(p, ",");
    if (n < SH_ID_LEN) { memcpy(id, p, n); id[n] = 0; }
    else id[0] = 0;
    return p + n;
}

/* ── Identifiant stable ── */
typedef struct { const cfg_model_t *m; int upto, skip; } uid_scope_t;
/* uid deja porte par un des `upto` premiers volets, hors le volet `skip` (celui qu'on sert) ? */
static bool uid_taken(const char *uid, void *ctx) {
    const uid_scope_t *s = ctx;
    for (int i = 0; i < s->upto; i++) if (i != s->skip && !strcmp(s->m->volets[i].uid, uid)) return true;
    return false;
}
int cfg_model_ensure_uids(const cfg_model_t *m) {
    int n = *m->nvolets, served = 0;
    /* d'abord les identifiants deja choisis : un doublon ou une valeur invalide (sauvegarde retouchee
     * a la main, appareil recopie) perd le sien, le premier garde le sien */
    for (int i = 0; i < n; i++) {
        uid_scope_t before = { m, i, -1 };
        if (m->volets[i].uid[0] && (!cover_uid_ok(m->volets[i].uid) || uid_taken(m->volets[i].uid, &before))) m->volets[i].uid[0] = 0;
    }
    /* puis ceux qui n'en ont pas : leur slug, s'il est libre parmi TOUS les autres */
    for (int i = 0; i < n; i++) {
        if (m->volets[i].uid[0]) continue;
        uid_scope_t others = { m, n, i };
        cover_uid_pick(m->volets[i].uid, sizeof(m->volets[i].uid), m->volets[i].id, uid_taken, &others);
        served++;
    }
    return served;
}

/* ── Modele -> JSON ── */
/* Chaque ajout est verifie : sans memoire, cJSON laisse le champ de cote sans rien dire, et un document incomplet serait
 * enregistre ou sauvegarde comme un bon. Au moindre refus : NULL. */
static cJSON *whole_or_null(cJSON *o, bool ok) {
    if (ok) return o;
    cJSON_Delete(o);
    return NULL;
}
static cJSON *volet_to_json(const volet_t *v) {
    cJSON *o = cJSON_CreateObject();
    bool ok = o != NULL;
    ok &= NULL != cJSON_AddStringToObject(o, "id", v->id);
    /* Identifiant stable : omis tant qu'il vaut le slug du nom (jamais renomme), pour garder les
     * sauvegardes existantes a l'identique ; au chargement, un volet sans ce champ le retrouve tel quel. */
    char slug[SH_ID_LEN];
    cover_slug(slug, sizeof(slug), v->id);
    if (v->uid[0] && strcmp(v->uid, slug)) ok &= NULL != cJSON_AddStringToObject(o, "uid", v->uid);
    cJSON *sr = cJSON_AddArrayToObject(o, "serials");
    for (int j = 0; j < v->n_serials; j++) {
        cJSON *s = cJSON_CreateString(v->serials[j]);
        if (!s || !cJSON_AddItemToArray(sr, s)) { cJSON_Delete(s); ok = false; }
    }
    ok &= sr != NULL;
    cJSON *cmd = cJSON_AddObjectToObject(o, "cmd");
    ok &= NULL != cJSON_AddStringToObject(cmd, "up", v->up);
    ok &= NULL != cJSON_AddStringToObject(cmd, "down", v->down);
    ok &= NULL != cJSON_AddStringToObject(cmd, "stop", v->stop);
    ok &= NULL != cJSON_AddNumberToObject(o, "up_btn", v->up_btn);
    ok &= NULL != cJSON_AddNumberToObject(o, "down_btn", v->down_btn);
    ok &= NULL != cJSON_AddNumberToObject(o, "stop_btn", v->stop_btn);
    ok &= NULL != cJSON_AddNumberToObject(o, "travel_up_ms", v->travel_up_ms);
    ok &= NULL != cJSON_AddNumberToObject(o, "travel_down_ms", v->travel_down_ms);
    ok &= NULL != cJSON_AddNumberToObject(o, "orientation", v->orientation);
    ok &= NULL != cJSON_AddNumberToObject(o, "order", v->order);   /* rang d'affichage UI (-1 = non range) */
    ok &= NULL != cJSON_AddNumberToObject(o, "position", (int)(v->position + 0.5f));
    if (v->virt) {   /* volet virtuel : identite 0x067 + compteur roulant persiste */
        ok &= NULL != cJSON_AddBoolToObject(o, "virt", true);
        ok &= NULL != cJSON_AddNumberToObject(o, "virt_serial", v->virt_serial);
        ok &= NULL != cJSON_AddNumberToObject(o, "virt_counter", v->virt_counter);
        /* Protocole : omis quand il vaut Profalux (0), pour garder le JSON et les
         * sauvegardes existantes a l'identique. */
        if (v->proto != VOLET_PROTO_PROFALUX)
            ok &= NULL != cJSON_AddNumberToObject(o, "proto", v->proto);
        if (v->virt_seed) ok &= NULL != cJSON_AddNumberToObject(o, "virt_seed", v->virt_seed);
    }
    /* Type d'appareil (dev_type_t) : attribut GENERAL, pas reserve aux virtuels. Un rejeu (CAME)
     * portail doit aussi persister son type, sinon il retombe en volet au reboot. Omis quand = volet (0). */
    if (v->type != TYPE_VOLET)
        ok &= NULL != cJSON_AddNumberToObject(o, "type", v->type);
    if (v->central) ok &= NULL != cJSON_AddBoolToObject(o, "central", true);
    /* Centrale : volets membres. Zone : volets suiveurs. Toujours ecrit pour une
     * centrale (meme vide, comme avant) ; pour un volet, seulement s'il en a. */
    if (v->central || v->members) ok &= NULL != cJSON_AddStringToObject(o, "members", v->members ? v->members : "");
    if (v->rejeu) ok &= NULL != cJSON_AddStringToObject(o, "rejeu", v->rejeu);   /* rejeu brut par commande */
    /* Parametres d'emission par appareil (etage 2, issue #111). Omis quand ils valent le defaut
     * (0 = heriter), pour garder les sauvegardes existantes a l'identique et rester compatible dans
     * les deux sens : une version anterieure ignore ces cles, celle-ci les retrouve a 0 si absentes. */
    if (v->freq_khz) ok &= NULL != cJSON_AddNumberToObject(o, "freq_khz", v->freq_khz);
    if (v->te_us)    ok &= NULL != cJSON_AddNumberToObject(o, "te_us", v->te_us);
    if (v->tx_rpt)   ok &= NULL != cJSON_AddNumberToObject(o, "tx_rpt", v->tx_rpt);
    if (v->tx_rmt)   ok &= NULL != cJSON_AddNumberToObject(o, "tx_rmt", v->tx_rmt);
    if (v->frame_bits) ok &= NULL != cJSON_AddNumberToObject(o, "frame_bits", v->frame_bits);
    if (v->marque[0]) ok &= NULL != cJSON_AddStringToObject(o, "marque", v->marque);
    return whole_or_null(o, ok);
}
/* En-tete : tout ce qui n'est pas un volet. */
static cJSON *hdr_to_json(const cfg_model_t *m) {
    cJSON *root = cJSON_CreateObject();
    bool ok = root != NULL;
    ok &= NULL != cJSON_AddBoolToObject(root, "log_frames", *m->log_frames);   /* ecoute permanente : restauree au boot */
    cJSON *rem = cJSON_AddObjectToObject(root, "remotes");
    ok &= rem != NULL;
    for (int i = 0; i < *m->nremotes; i++) ok &= NULL != cJSON_AddStringToObject(rem, m->remotes[i].serial, m->remotes[i].name);
    return whole_or_null(root, ok);
}
char *cfg_model_export(const cfg_model_t *m) {
    cJSON *root = hdr_to_json(m);
    cJSON *vols = cJSON_AddArrayToObject(root, "volets");
    bool ok = vols != NULL;
    for (int i = 0; ok && i < *m->nvolets; i++) {
        cJSON *v = volet_to_json(&m->volets[i]);
        if (!v || !cJSON_AddItemToArray(vols, v)) { cJSON_Delete(v); ok = false; }
    }
    char *js = ok ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    return js;
}
static char *print_and_free(cJSON *j) {   /* NULL si plus de memoire : cfg_store le compte en echec */
    char *s = j ? cJSON_PrintUnformatted(j) : NULL;
    cJSON_Delete(j);
    return s;
}
/* Un document a la fois : la config n'est jamais tenue entiere en RAM, ni
 * reecrite en bloc. Un volet inchange ne coute rien, la NVS ignore une valeur
 * identique. */
esp_err_t cfg_model_save(const cfg_model_t *m, char *failed_key) {
    cfg_model_ensure_uids(m);   /* un volet tout juste cree recoit le sien avant d'etre ecrit */
    cfg_store_tx_t tx;
    if (cfg_store_begin(&tx) == ESP_OK) {
        char *d = print_and_free(hdr_to_json(m));
        cfg_store_put_hdr(&tx, d); free(d);
        for (int i = 0; i < *m->nvolets; i++) {
            d = print_and_free(volet_to_json(&m->volets[i]));
            cfg_store_put_volet(&tx, d);
            /* Document impossible a produire : on s'arrete la. Apres une suppression, les volets sont decales d'un rang :
             * ecrire les suivants effacerait celui qui manque. Les anciens restent, un doublon est ignore au chargement. */
            if (!d) break;
            free(d);
        }
    }
    esp_err_t e = cfg_store_end(&tx);
    if (failed_key) memcpy(failed_key, tx.failed_key, sizeof(tx.failed_key));
    return e;
}

/* ── JSON -> modele ── */
/* Peuple les telecommandes depuis l'en-tete (le modele doit etre remis a zero avant). */
static void parse_hdr_json(const cfg_model_t *m, cJSON *root) {
    cJSON *lf = cJSON_GetObjectItem(root, "log_frames");
    if (cJSON_IsBool(lf)) *m->log_frames = cJSON_IsTrue(lf);   /* restaure l'ecoute permanente au boot */
    cJSON *rem = cJSON_GetObjectItem(root, "remotes");
    /* Objet attendu : dans un tableau, it->string est NULL et strlcpy plantait
     * (redemarrage provoque par une restauration malformee). */
    if (!cJSON_IsObject(rem)) return;
    for (cJSON *it = rem->child; it && *m->nremotes < SH_MAX_REMOTES; it = it->next) {
        if (!it->string) continue;
        remote_t *r = &m->remotes[(*m->nremotes)++];
        memset(r, 0, sizeof(*r));
        strlcpy(r->serial, it->string, SH_SERIAL_LEN);
        strlcpy(r->name, cJSON_IsString(it) ? it->valuestring : "", SH_ID_LEN);
    }
}
/* Ajoute UN volet depuis son document JSON. */
static void parse_volet_json(const cfg_model_t *m, cJSON *o) {
    if (*m->nvolets >= SH_MAX_VOLETS) return;
    char id[SH_ID_LEN];
    strlcpy(id, cJSON_GetStringValue(cJSON_GetObjectItem(o, "id")) ?: "", sizeof(id));
    /* Identifiant deja charge : ignore. Ne se produit pas en temps normal, mais une
     * coupure au milieu de la suppression d'un volet (les cles suivantes sont
     * renumerotees) peut laisser deux fois le meme document. */
    for (int i = 0; i < *m->nvolets; i++)
        if (!strcmp(m->volets[i].id, id)) { ESP_LOGW(TAG, "volet '%s' en double, ignore", id); return; }
    volet_t *v = &m->volets[(*m->nvolets)++];
    memset(v, 0, sizeof(*v)); v->target = -1; v->pub_pos = -1; v->pub_dir = -9;
    strlcpy(v->id, id, SH_ID_LEN);
    /* identifiant stable : absent = jamais renomme, cfg_model_ensure_uids lui rendra son slug */
    strlcpy(v->uid, cJSON_GetStringValue(cJSON_GetObjectItem(o, "uid")) ?: "", SH_ID_LEN);
    cJSON *sr = cJSON_GetObjectItem(o, "serials");
    for (cJSON *s = sr ? sr->child : NULL; s && v->n_serials < SH_MAX_SERIALS; s = s->next)
        strlcpy(v->serials[v->n_serials++], cJSON_GetStringValue(s) ?: "", SH_SERIAL_LEN);
    cJSON *cmd = cJSON_GetObjectItem(o, "cmd");
    if (cmd) {
        strlcpy(v->up,   cJSON_GetStringValue(cJSON_GetObjectItem(cmd, "up"))   ?: "", SH_BITS_LEN);
        strlcpy(v->down, cJSON_GetStringValue(cJSON_GetObjectItem(cmd, "down")) ?: "", SH_BITS_LEN);
        strlcpy(v->stop, cJSON_GetStringValue(cJSON_GetObjectItem(cmd, "stop")) ?: "", SH_BITS_LEN);
    }
    v->up_btn   = (uint8_t)cJSON_GetNumberValue(cJSON_GetObjectItem(o, "up_btn"));
    v->down_btn = (uint8_t)cJSON_GetNumberValue(cJSON_GetObjectItem(o, "down_btn"));
    v->stop_btn = (uint8_t)cJSON_GetNumberValue(cJSON_GetObjectItem(o, "stop_btn"));
    v->travel_up_ms   = cJSON_GetNumberValue(cJSON_GetObjectItem(o, "travel_up_ms"));
    v->travel_down_ms = cJSON_GetNumberValue(cJSON_GetObjectItem(o, "travel_down_ms"));
    cJSON *ori = cJSON_GetObjectItem(o, "orientation");
    v->orientation    = ori ? (int)cJSON_GetNumberValue(ori) : -1;   /* -1 = non defini */
    /* Champ absent (config anterieure) -> -1 : le volet garde sa place actuelle. */
    cJSON *ord = cJSON_GetObjectItem(o, "order");
    v->order          = ord ? (int)cJSON_GetNumberValue(ord) : -1;
    v->position       = cJSON_GetNumberValue(cJSON_GetObjectItem(o, "position"));
    cJSON *vt = cJSON_GetObjectItem(o, "virt");
    if (cJSON_IsTrue(vt)) {
        v->virt         = true;
        v->virt_serial  = (uint32_t)cJSON_GetNumberValue(cJSON_GetObjectItem(o, "virt_serial"));
        v->virt_counter = (uint16_t)cJSON_GetNumberValue(cJSON_GetObjectItem(o, "virt_counter"));
        cJSON *seed     = cJSON_GetObjectItem(o, "virt_seed");
        v->virt_seed    = seed ? (uint32_t)cJSON_GetNumberValue(seed) : 0;
        cJSON *pr       = cJSON_GetObjectItem(o, "proto");   /* absent -> Profalux (0) */
        v->proto        = pr ? (uint8_t)cJSON_GetNumberValue(pr) : (uint8_t)VOLET_PROTO_PROFALUX;
    }
    /* Type d'appareil : GENERAL (lu pour tout appareil, pas seulement les virtuels), sinon un rejeu
     * portail repasse volet au reboot. Absent -> volet (0). */
    cJSON *ty = cJSON_GetObjectItem(o, "type");
    v->type   = ty ? (uint8_t)cJSON_GetNumberValue(ty) : (uint8_t)TYPE_VOLET;
    v->central = cJSON_IsTrue(cJSON_GetObjectItem(o, "central"));
    /* Membres d'une centrale, ou suiveurs d'une zone. Une liste ecrite par le
     * firmware tient toujours : seul un fichier modifie a la main peut depasser
     * SH_MEMBERS_LEN. Refusee entiere plutot que tronquee, et signalee. */
    const char *mem = cJSON_GetStringValue(cJSON_GetObjectItem(o, "members")) ?: "";
    if (cfg_volet_set_members(v, mem) != 0)
        ESP_LOGE(TAG, "%s '%s' : liste de membres de %u o refusee (trop longue ou plus de memoire)",
                 v->central ? "centrale" : "zone", v->id, (unsigned)strlen(mem));
    const char *rj = cJSON_GetStringValue(cJSON_GetObjectItem(o, "rejeu"));
    v->rejeu = (rj && *rj) ? strdup(rj) : NULL;   /* rejeu brut par commande ; libere par cfg_volet_release */
    /* Parametres d'emission par appareil (etage 2, issue #111). memset() a deja mis 0 = heriter : on
     * ne surcharge que si la cle est presente. Compatible avec une config anterieure (cles absentes). */
    cJSON *fk = cJSON_GetObjectItem(o, "freq_khz"); if (fk) v->freq_khz = (uint32_t)cJSON_GetNumberValue(fk);
    cJSON *tu = cJSON_GetObjectItem(o, "te_us");    if (tu) v->te_us    = (uint16_t)cJSON_GetNumberValue(tu);
    cJSON *xp = cJSON_GetObjectItem(o, "tx_rpt");   if (xp) v->tx_rpt   = (uint8_t)cJSON_GetNumberValue(xp);
    cJSON *xm = cJSON_GetObjectItem(o, "tx_rmt");   if (xm) v->tx_rmt   = (uint8_t)cJSON_GetNumberValue(xm);
    cJSON *fb = cJSON_GetObjectItem(o, "frame_bits"); if (fb) v->frame_bits = (uint8_t)cJSON_GetNumberValue(fb);
    strlcpy(v->marque, cJSON_GetStringValue(cJSON_GetObjectItem(o, "marque")) ?: "", SH_ID_LEN);
}
void cfg_model_import(const cfg_model_t *m, cJSON *root) {
    parse_hdr_json(m, root);
    cJSON *vols = cJSON_GetObjectItem(root, "volets");
    for (cJSON *o = vols ? vols->child : NULL; o; o = o->next) parse_volet_json(m, o);
    cfg_model_ensure_uids(m);
}
bool cfg_model_is_backup(const cJSON *root) {
    if (!cJSON_IsObject(root)) return false;
    const cJSON *rem = cJSON_GetObjectItemCaseSensitive(root, "remotes");
    return cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(root, "volets")) && (!rem || cJSON_IsObject(rem));
}
bool cfg_model_save_copy(const cfg_model_t *m, const char *path) {
    char *js = cfg_model_export(m);
    bool ok = js && cfg_write_file(path, js, strlen(js));
    free(js);
    return ok;
}

/* ── NVS -> modele ── */
static void on_cfg_doc(void *ctx, int index, const char *doc) {
    const cfg_model_t *m = ctx;
    cJSON *j = cJSON_Parse(doc);
    if (!j) { ESP_LOGE(TAG, "document %d illisible", index); return; }
    if (index == CFG_DOC_LEGACY)   cfg_model_import(m, j);
    else if (index == CFG_DOC_HDR) parse_hdr_json(m, j);
    else                           parse_volet_json(m, j);
    cJSON_Delete(j);
}
/* L'ancienne config (cle NVS unique) contient-elle au moins un volet ? */
static bool legacy_has_volets(const char *doc) {
    cJSON *j = cJSON_Parse(doc);
    bool yes = cJSON_GetArraySize(cJSON_GetObjectItem(j, "volets")) > 0;
    cJSON_Delete(j);
    return yes;
}
cfg_layout_t cfg_model_load(const cfg_model_t *m) {
    cfg_layout_t lay = cfg_store_load(on_cfg_doc, (void *)m, legacy_has_volets);
    cfg_model_ensure_uids(m);   /* un document par volet : seulement une fois tous lus */
    return lay;
}

/* ── Dataset de trames ── */
bool cfg_frames_load(const char *path, void *buf, size_t cap, size_t *sz) {
    *sz = 0;
    FILE *f = fopen(path, "rb");
    if (f) {
        *sz = fread(buf, 1, cap, f);
        fclose(f);
        return true;
    }
    size_t n = cfg_store_read_legacy_frames(buf, cap);
    if (!n) return false;
    *sz = n;
    /* Ecrit directement sous son nom final, un fichier coupe en cours d'ecriture
     * (panne de courant) passait au demarrage suivant pour le dataset complet, et
     * sa copie NVS, la seule entiere, etait effacee : d'ou cfg_write_file. */
    bool ok = cfg_write_file(path, buf, n);
    if (ok) ESP_LOGI(TAG, "dataset de trames : NVS -> fichier (%u o)", (unsigned)n);
    else    ESP_LOGE(TAG, "dataset de trames : ecriture du fichier KO, il reste en NVS");
    return ok;
}

/* Le temporaire est complet avant de toucher a l'ancien fichier. SPIFFS refuse de
 * renommer vers un fichier existant (SPIFFS_ERR_CONFLICTING_NAME) : l'ancien est
 * alors efface juste avant. Une coupure entre les deux laisse le temporaire complet,
 * que cfg_read_file reprend ; un temporaire incomplet est reecrit la fois suivante. */
bool cfg_write_file(const char *path, const void *buf, size_t n) {
    char tmp[96];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return false;
    FILE *w = fopen(tmp, "wb");
    bool ok = w && fwrite(buf, 1, n, w) == n;
    if (w && fclose(w) != 0) ok = false;
    if (!ok) { if (w) remove(tmp); return false; }
    if (rename(tmp, path) == 0) return true;
    if (remove(path) != 0) { remove(tmp); return false; }   /* l'ancien reste */
    return rename(tmp, path) == 0;
}
char *cfg_read_file(const char *path, size_t cap, size_t *n) {
    char tmp[96];
    FILE *f = fopen(path, "rb");
    if (!f && snprintf(tmp, sizeof(tmp), "%s.tmp", path) < (int)sizeof(tmp)) f = fopen(tmp, "rb");
    if (!f) return NULL;
    /* La taille reelle, pas le plafond : un bloc de 24 Ko d'un seul tenant manque sur un ESP32 en service. */
    const long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    char *buf = size > 0 && (size_t)size <= cap && fseek(f, 0, SEEK_SET) == 0 ? malloc((size_t)size + 1) : NULL;
    size_t got = buf ? fread(buf, 1, (size_t)size, f) : 0;
    fclose(f);
    if (!buf || got != (size_t)size) { free(buf); return NULL; }
    buf[got] = 0;
    if (n) *n = got;
    return buf;
}
