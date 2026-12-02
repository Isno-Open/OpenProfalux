/* Le catalogue lu au demarrage. Voir catalog.h. */
#include "catalog.h"
#include "tx_te.h"
#include <stdio.h>
#include <string.h>
#include "cJSON.h"

/* Noms du catalogue que ce firmware connait : ses encodeurs (du code) et les commandes d'un appareil.
 * Un seul endroit les ecrit ; le schema (profiles.schema.json) enumere les memes. */
static const char *const ENCODER_NAME[CAT_ENC_COUNT] = {
    [CAT_ENC_KEELOQ] = "keeloq", [CAT_ENC_SOMFY_RTS] = "somfy-rts", [CAT_ENC_RAW_REPLAY] = "raw-replay",
    [CAT_ENC_FIXED_CODE] = "fixed-code",
};
static const char *const COMMAND_NAME[CAT_CMD_COUNT] = {
    [CAT_CMD_UP] = "up", [CAT_CMD_STOP] = "stop", [CAT_CMD_DOWN] = "down", [CAT_CMD_PROG] = "prog",
};

static const char *const COMPONENT_NAME[] = { CATALOG_COMPONENTS };
static const char *const COVER_CLASS[] = { CATALOG_COVER_CLASSES };
#define COVER_CLASS_COUNT (sizeof COVER_CLASS / sizeof COVER_CLASS[0])
_Static_assert(sizeof COMPONENT_NAME / sizeof COMPONENT_NAME[0] == CAT_COMPONENT_COUNT, "CATALOG_COMPONENTS : un nom par famille");

/* Commande d'un bouton pas a pas (types[].buttons[].command) : il parcourt son cycle. */
#define BUTTON_STEP "step"
/* Creneau ou se range la trame d'un bouton pas a pas. Le pas a pas n'est pas encore emis (#134, etape 5) :
 * la trame unique du portail se capture sous « up » (ui/src/profiles.ts, captureSlot) et porte les
 * commandes de son cycle. */
#define STEP_SLOT CAT_CMD_UP
/* Methode d'ajout d'un profil (« add ») qui fait apprendre le boitier au moteur ; l'autre est la copie. */
#define ADD_ENROL "enrol"

static catalog_protocol_t s_proto[CAT_ENC_COUNT];
static catalog_model_t    s_models[CATALOG_MODELS_MAX];
static int                s_n_models;
static catalog_type_t     s_types[CATALOG_TYPES_MAX];
static int                s_n_types;
static catalog_profile_t  s_profiles[CATALOG_PROFILES_MAX];
static int                s_n_profiles;
static int                s_n_builtin;   /* profils livres ; les suivants sont ceux de l'utilisateur */

int catalog_cmd_of(const char *name) {
    for (int c = 0; name && c < CAT_CMD_COUNT; c++) if (!strcmp(name, COMMAND_NAME[c])) return c;
    return -1;
}
const char *catalog_component_name(catalog_component_t c) { return (unsigned)c < CAT_COMPONENT_COUNT ? COMPONENT_NAME[c] : NULL; }
const char *catalog_cmd_name(catalog_cmd_t cmd) { return (unsigned)cmd < CAT_CMD_COUNT ? COMMAND_NAME[cmd] : NULL; }
static int encoder_of(const char *name) {
    for (int e = 0; name && e < CAT_ENC_COUNT; e++) if (!strcmp(name, ENCODER_NAME[e])) return e;
    return -1;
}

/* Entier borne lu dans un objet : -1 si absent, pas un entier, ou hors [lo, hi]. */
static long int_in(const cJSON *o, const char *key, long lo, long hi) {
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!cJSON_IsNumber(x) || x->valuedouble != (double)(long)x->valuedouble) return -1;
    long v = (long)x->valuedouble;
    return (v < lo || v > hi) ? -1 : v;
}

static void reset(void) {
    memset(s_proto, 0, sizeof s_proto);
    memset(s_models, 0, sizeof s_models);
    s_n_models = 0;
    memset(s_types, 0, sizeof s_types);
    s_n_types = 0;
    memset(s_profiles, 0, sizeof s_profiles);
    s_n_profiles = 0;
    s_n_builtin = 0;
}

/* Une erreur : sa raison dans err. Ne vide rien : catalog_load vide le catalogue entier s'il echoue, alors qu'un
 * profil utilisateur refuse n'emporte que la couche utilisateur (catalog_load_user). */
static int fail(char *err, size_t errlen, const char *what, const char *where) {
    if (err && errlen) snprintf(err, errlen, "catalogue : %s (%s)", what, where ? where : "");
    return -1;
}

/* Vrai si l'encodeur figure dans une liste de noms du catalogue (catalog.h). */
static bool encoder_in(int enc, const char *const *names, size_t n) {
    for (size_t i = 0; i < n; i++) if (!strcmp(ENCODER_NAME[enc], names[i])) return true;
    return false;
}
bool catalog_encoder_captures(catalog_encoder_t enc) {
    static const char *const CAPTURE[] = { CATALOG_CAPTURE_ENCODERS };
    return (unsigned)enc < CAT_ENC_COUNT && encoder_in(enc, CAPTURE, sizeof CAPTURE / sizeof *CAPTURE);
}

/* Une cellule de trame : [haut, bas] en multiples de TE. Absente : {0, 0} si optional, sinon une erreur. */
static bool read_cell(const cJSON *frame, const char *key, bool optional, fixed_code_cell_t *out) {
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(frame, key);
    *out = (fixed_code_cell_t){ 0, 0 };
    if (!c) return optional;
    const cJSON *h = cJSON_GetArrayItem(c, 0), *l = cJSON_GetArrayItem(c, 1);
    if (cJSON_GetArraySize(c) != 2 || !cJSON_IsNumber(h) || !cJSON_IsNumber(l)) return false;
    if (h->valuedouble < 1 || h->valuedouble > FIXED_CODE_UNITS_MAX || l->valuedouble < 1 || l->valuedouble > FIXED_CODE_UNITS_MAX) return false;
    if (h->valuedouble != (double)(int)h->valuedouble || l->valuedouble != (double)(int)l->valuedouble) return false;
    *out = (fixed_code_cell_t){ (uint8_t)h->valuedouble, (uint8_t)l->valuedouble };
    return true;
}
/* La forme de la trame d'un encodeur a code fixe (protocols.<p>.frame). */
static int read_frame(const cJSON *p, fixed_code_frame_t *out, char *err, size_t errlen) {
    const char *key = p->string;
    const cJSON *frame = cJSON_GetObjectItemCaseSensitive(p, "frame");
    static const char *const ORDER[] = { FIXED_CODE_ORDERS };
    if (!frame) return fail(err, errlen, "frame exige par cet encodeur", key);
    long te = int_in(frame, "te_us", FIXED_CODE_TE_MIN_US, FIXED_CODE_TE_MAX_US), bits = int_in(frame, "bits", 1, FIXED_CODE_BITS_MAX);
    if (te < 0 || bits < 0) return fail(err, errlen, "frame : te_us ou bits hors bornes", key);
    out->te_us = (uint16_t)te;
    out->bits = (uint8_t)bits;
    if (!read_cell(frame, "start", true, &out->start) || !read_cell(frame, "zero", false, &out->zero) || !read_cell(frame, "one", false, &out->one))
        return fail(err, errlen, "frame : cellule [haut, bas] attendue, en TE de 1 a 8", key);
    const char *order = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(frame, "order"));
    if (!order || (strcmp(order, ORDER[0]) && strcmp(order, ORDER[1]))) return fail(err, errlen, "frame.order inconnu", key);
    out->lsb_first = !strcmp(order, ORDER[1]);
    if (!fixed_code_frame_ok(out)) return fail(err, errlen, "frame : un 0 et un 1 de meme impulsion haute (le decodage lit sa largeur)", key);
    return 0;
}

static int read_protocol(const cJSON *p, char *err, size_t errlen) {
    const char *key = p->string;
    int enc = encoder_of(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "encoder")));
    if (enc < 0) return fail(err, errlen, "encodeur inconnu de ce firmware", key);
    catalog_protocol_t *out = &s_proto[enc];
    if (out->present) return fail(err, errlen, "deux protocoles pour le meme encodeur", key);
    out->present = true;
    for (int c = 0; c < CAT_CMD_COUNT; c++) out->code[c] = CATALOG_NO_CODE;
    out->enrol.code = CATALOG_NO_CODE;
    out->enrol.command = -1;

    const cJSON *cmds = cJSON_GetObjectItemCaseSensitive(p, "commands");
    const cJSON *c;
    cJSON_ArrayForEach(c, cmds) {
        int cmd = catalog_cmd_of(c->string);
        long code = int_in(c, "code", 0, CATALOG_CODE_MAX);
        if (cmd < 0) continue;   /* commande que ce firmware n'emet pas (step : un bouton, pas un code) */
        if (code < 0) return fail(err, errlen, "code de commande absent ou hors 0..15", key);
        out->code[cmd] = (int8_t)code;
    }

    static const char *const GAP_REQUIRED[] = { CATALOG_GAP_REQUIRED_ENCODERS };
    const bool gap_required = encoder_in(enc, GAP_REQUIRED, sizeof GAP_REQUIRED / sizeof *GAP_REQUIRED);
    const cJSON *press = cJSON_GetObjectItemCaseSensitive(p, "press");
    long frames = int_in(press, "frames", 1, CATALOG_FRAMES_MAX);
    if (frames < 0) return fail(err, errlen, "press.frames absent ou hors 1..255", key);
    out->press_frames = (uint8_t)frames;
    if (cJSON_GetObjectItemCaseSensitive(press, "gap_us")) {
        long gap = int_in(press, "gap_us", 1, CATALOG_FRAME_GAP_MAX_US);
        if (gap < 0) return fail(err, errlen, "press.gap_us hors 1..1000000", key);
        out->press_gap_us = (uint32_t)gap;
    } else if (gap_required) return fail(err, errlen, "press.gap_us exige par cet encodeur", key);

    /* La modulation : imposee par un protocole natif, choisie par le profil d'une copie (CATALOG_PROFILE_MODULATION_ENCODERS). */
    static const char *const PROFILE_MOD[] = { CATALOG_PROFILE_MODULATION_ENCODERS };
    out->profile_modulation = encoder_in(enc, PROFILE_MOD, sizeof PROFILE_MOD / sizeof *PROFILE_MOD);
    static const char *const FRAME[] = { CATALOG_FRAME_ENCODERS };
    if (encoder_in(enc, FRAME, sizeof FRAME / sizeof *FRAME) && read_frame(p, &out->frame, err, errlen) != 0) return -1;
    const cJSON *mod = cJSON_GetObjectItemCaseSensitive(p, "modulation");
    if (out->profile_modulation && mod) return fail(err, errlen, "modulation : c'est le profil qui la choisit, pas ce protocole", key);
    if (!out->profile_modulation) {
        int m = modulation_of(cJSON_GetStringValue(mod));
        if (m < 0) return fail(err, errlen, "modulation absente ou inconnue (protocole natif)", key);
        out->modulation = (modulation_t)m;
    }

    const cJSON *enrol = cJSON_GetObjectItemCaseSensitive(p, "enrol");
    if (enrol) {
        if (cJSON_GetObjectItemCaseSensitive(enrol, "code")) {
            long code = int_in(enrol, "code", 0, CATALOG_CODE_MAX);
            long fpb = int_in(enrol, "frames_per_burst", 1, CATALOG_FRAMES_MAX), bursts = int_in(enrol, "bursts", 1, CATALOG_FRAMES_MAX);
            long gap = int_in(enrol, "burst_gap_ms", 0, CATALOG_BURST_GAP_MAX_MS);
            if (code < 0 || fpb < 0 || bursts < 0 || gap < 0)
                return fail(err, errlen, "enrol : code, frames_per_burst, bursts et burst_gap_ms attendus", key);
            out->enrol.code = (int8_t)code;
            out->enrol.frames_per_burst = (uint8_t)fpb;
            out->enrol.bursts = (uint8_t)bursts;
            out->enrol.burst_gap_ms = (uint16_t)gap;
        }
        const cJSON *command = cJSON_GetObjectItemCaseSensitive(enrol, "command");
        if (command) {
            int cmd = catalog_cmd_of(cJSON_GetStringValue(command));
            if (cmd < 0 || out->code[cmd] == CATALOG_NO_CODE) return fail(err, errlen, "enrol.command sans code dans commands", key);
            out->enrol.command = (int8_t)cmd;
        }
    }
    return 0;
}

bool catalog_key_ok(const char *key) {
    if (!key || !(*key >= 'a' && *key <= 'z')) return false;
    for (const char *c = key + 1; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-')) return false;
    return true;
}

static int read_type(const cJSON *t, char *err, size_t errlen) {
    if (!catalog_key_ok(t->string)) return fail(err, errlen, "cle de type hors [a-z][a-z0-9-]*", t->string);
    if (s_n_types >= CATALOG_TYPES_MAX) return fail(err, errlen, "trop de types", t->string);
    if (strlen(t->string) >= CATALOG_ID_MAX) return fail(err, errlen, "cle de type trop longue", t->string);
    catalog_type_t *out = &s_types[s_n_types++];
    snprintf(out->key, sizeof out->key, "%s", t->string);
    out->positional = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(t, "positional"));
    /* L'entite Home Assistant : une famille que ce firmware sait annoncer, une classe de cette famille */
    const cJSON *entity = cJSON_GetObjectItemCaseSensitive(t, "entity");
    const char *component = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entity, "component"));
    const char *dclass = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entity, "device_class"));
    int comp = -1;
    for (int c = 0; component && c < CAT_COMPONENT_COUNT; c++) if (!strcmp(component, COMPONENT_NAME[c])) comp = c;
    if (comp < 0) return fail(err, errlen, "entity.component inconnu", t->string);
    out->component = (catalog_component_t)comp;
    bool known = false;
    for (size_t c = 0; dclass && c < COVER_CLASS_COUNT; c++) if (!strcmp(dclass, COVER_CLASS[c])) known = true;
    if (!known) return fail(err, errlen, "entity.device_class inconnue", t->string);
    snprintf(out->device_class, sizeof out->device_class, "%s", dclass);
    const cJSON *legacy = cJSON_GetObjectItemCaseSensitive(t, "legacy");
    out->legacy = legacy ? (int)int_in(legacy, "code", 0, 255) : CATALOG_NO_LEGACY;
    if (legacy && out->legacy < 0) return fail(err, errlen, "legacy.code hors 0..255", t->string);
    for (int i = 0; i + 1 < s_n_types; i++)
        if (out->legacy != CATALOG_NO_LEGACY && s_types[i].legacy == out->legacy) return fail(err, errlen, "meme numero legacy", t->string);
    /* Les boutons : quelle commande chacun porte, et ou se range sa trame */
    for (int c = 0; c < CAT_CMD_COUNT; c++) out->slot[c] = CATALOG_NO_SLOT;
    const cJSON *b;
    cJSON_ArrayForEach(b, cJSON_GetObjectItemCaseSensitive(t, "buttons")) {
        const char *command = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "command"));
        const int c = catalog_cmd_of(command);
        if (c >= 0) { out->slot[c] = (int8_t)c; continue; }
        if (!command || strcmp(command, BUTTON_STEP)) return fail(err, errlen, "bouton de commande inconnue", t->string);
        if (out->step.len) return fail(err, errlen, "deux boutons pas a pas", t->string);
        const cJSON *step;
        cJSON_ArrayForEach(step, cJSON_GetObjectItemCaseSensitive(b, "cycle")) {
            const int sc = catalog_cmd_of(cJSON_GetStringValue(step));
            if (sc < 0 || sc == CAT_CMD_PROG) return fail(err, errlen, "cycle : commande inconnue", t->string);
            if (out->step.len >= CATALOG_CYCLE_MAX) return fail(err, errlen, "cycle trop long", t->string);
            out->step.act[out->step.len++] = (int8_t)sc;
            if (out->slot[sc] == CATALOG_NO_SLOT) out->slot[sc] = STEP_SLOT;
        }
        const long gap = int_in(b, "press_gap_ms", 1, CATALOG_PRESS_GAP_MAX_MS);
        if (!out->step.len || gap < 0) return fail(err, errlen, "bouton pas a pas sans cycle ou sans press_gap_ms", t->string);
        out->step.press_gap_ms = (uint16_t)gap;
    }
    return 0;
}

/* Les profils, resolus : un profil qui herite prend de sa base ce qu'il ne dit pas (objets fusionnes sur
 * un niveau, comme pyramid-detect.js). Lus dans l'ordre ; une base doit donc preceder ce qui en herite,
 * et le generateur refuse deja une base absente ou une boucle. */
static int read_profile(const cJSON *p, const cJSON *protocols, char *err, size_t errlen) {
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
    if (!id || strlen(id) >= CATALOG_ID_MAX) return fail(err, errlen, "identifiant de profil absent ou trop long", id);
    if (s_n_profiles >= CATALOG_PROFILES_MAX) return fail(err, errlen, "trop de profils", id);
    catalog_profile_t *out = &s_profiles[s_n_profiles];
    const char *base = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "inherits"));
    if (base) {
        const catalog_profile_t *b = catalog_profile(base);
        if (!b) return fail(err, errlen, "base absente ou declaree apres", id);
        *out = *b;
    } else {
        memset(out, 0, sizeof *out);
        out->encoder = CAT_ENC_COUNT;
        out->repeat_bit = out->rmt = -1;
    }
    snprintf(out->id, sizeof out->id, "%s", id);
    const char *brand = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "brand"));
    if (brand) snprintf(out->brand, sizeof out->brand, "%s", brand);
    const cJSON *ptypes = cJSON_GetObjectItemCaseSensitive(p, "types");
    if (cJSON_GetArraySize(ptypes) > CATALOG_PROFILE_TYPES_MAX) return fail(err, errlen, "plus de types que la fiche n'en retient", id);
    const char *type = cJSON_GetStringValue(cJSON_GetArrayItem(ptypes, 0));
    if (type) snprintf(out->type, sizeof out->type, "%s", type);
    const char *add = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "add"));
    if (add) out->enrol = !strcmp(add, ADD_ENROL);
    const char *proto = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "protocol"));
    if (proto) {
        const cJSON *pr = cJSON_GetObjectItemCaseSensitive(protocols, proto);
        int enc = encoder_of(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pr, "encoder")));
        if (enc < 0) return fail(err, errlen, "protocole inconnu", id);
        out->encoder = (catalog_encoder_t)enc;
    }
    const cJSON *radio = cJSON_GetObjectItemCaseSensitive(p, "radio");
    if (cJSON_GetObjectItemCaseSensitive(radio, "freq_khz")) {
        long f = int_in(radio, "freq_khz", 1, 10000000);
        if (f < 0) return fail(err, errlen, "radio.freq_khz hors bornes", id);
        out->freq_khz = (uint32_t)f;
    }
    /* La bande : celle de la radio qu'il vise. Un profil de base la declare, un profil derive l'herite. */
    const char *band = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(radio, "band"));
    if (band && (!band[0] || strlen(band) >= CATALOG_BAND_MAX)) return fail(err, errlen, "radio.band invalide", id);
    if (band) strcpy(out->band, band);
    /* La modulation : un profil de copie la declare (ou l'herite), un profil natif prend celle de son protocole. */
    const catalog_protocol_t *pr = catalog_protocol(out->encoder);
    const cJSON *mod = cJSON_GetObjectItemCaseSensitive(radio, "modulation"), *dev = cJSON_GetObjectItemCaseSensitive(radio, "deviation_khz");
    if (!pr) return fail(err, errlen, "profil sans protocole connu", id);
    if (!pr->profile_modulation) {
        if (mod || dev) return fail(err, errlen, "modulation imposee par le protocole", id);
        out->modem = (modem_t){ pr->modulation, 0 };
    } else {
        if (mod) {
            int m = modulation_of(cJSON_GetStringValue(mod));
            if (m < 0) return fail(err, errlen, "modulation inconnue", id);
            out->modem.mod = (modulation_t)m;
            out->modem.deviation_khz = 0;   /* une autre modulation n'herite pas la deviation de sa base */
            out->has_modulation = true;
        }
        if (dev) {
            long d = int_in(radio, "deviation_khz", MODULATION_DEVIATION_MIN_KHZ, MODULATION_DEVIATION_MAX_KHZ);
            if (d < 0) return fail(err, errlen, "radio.deviation_khz hors bornes", id);
            out->modem.deviation_khz = (uint16_t)d;
        }
        if (!out->has_modulation) return fail(err, errlen, "profil de copie sans modulation", id);
        if (modulation_has_deviation(out->modem.mod) != (out->modem.deviation_khz != 0))
            return fail(err, errlen, "deviation : exigee en FSK, interdite en OOK", id);
    }
    const cJSON *tx = cJSON_GetObjectItemCaseSensitive(p, "tx");
    if (cJSON_GetObjectItemCaseSensitive(tx, "te_us")) {
        long te = int_in(tx, "te_us", TX_TE_MIN_US, TX_TE_MAX_US);   /* la plage que la radio emet (tx_te.h) */
        if (te < 0) return fail(err, errlen, "tx.te_us hors bornes", id);
        out->te_us = (uint16_t)te;
    }
    const cJSON *rb = cJSON_GetObjectItemCaseSensitive(tx, "repeat_bit");
    if (cJSON_IsBool(rb)) out->repeat_bit = cJSON_IsTrue(rb) ? 1 : 0;
    const cJSON *rmt = cJSON_GetObjectItemCaseSensitive(tx, "rmt");
    if (cJSON_IsBool(rmt)) out->rmt = cJSON_IsTrue(rmt) ? 1 : 0;
    if (cJSON_GetObjectItemCaseSensitive(tx, "frame_bits")) {
        long fb = int_in(tx, "frame_bits", 1, 255);
        if (fb < 0) return fail(err, errlen, "tx.frame_bits hors bornes", id);
        out->frame_bits = (uint8_t)fb;
    }
    if (out->encoder == CAT_ENC_COUNT || !out->type[0] || !out->freq_khz)
        return fail(err, errlen, "profil sans protocole, type ou porteuse (ni declare ni herite)", id);
    if (!out->band[0]) return fail(err, errlen, "radio.band manquant (ni declare ni herite)", id);
    s_n_profiles++;
    return 0;
}

int catalog_load(const char *json, char *err, size_t errlen) {
    reset();
    if (err && errlen) err[0] = 0;
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!root) return fail(err, errlen, "JSON illisible", NULL);
    int rc = 0;

    const cJSON *protocols = cJSON_GetObjectItemCaseSensitive(root, "protocols");
    const cJSON *p;
    if (!cJSON_IsObject(protocols)) rc = fail(err, errlen, "objet protocols attendu", NULL);
    cJSON_ArrayForEach(p, protocols) {
        if (rc == 0) rc = read_protocol(p, err, errlen);
    }

    const cJSON *types = cJSON_GetObjectItemCaseSensitive(root, "types");
    const cJSON *t;
    if (rc == 0 && !cJSON_IsObject(types)) rc = fail(err, errlen, "objet types attendu", NULL);
    cJSON_ArrayForEach(t, types) {
        if (rc == 0 && t->string[0] != '_') rc = read_type(t, err, errlen);
    }

    /* Les modeles, dans l'ordre des profils : un profil qui ne les declare pas n'en ajoute pas (le
     * generateur refuse qu'un modele designe deux profils, heritage compris). */
    const cJSON *profiles = cJSON_GetObjectItemCaseSensitive(root, "profiles");
    const cJSON *prof;
    cJSON_ArrayForEach(prof, profiles) {
        if (rc == 0) rc = read_profile(prof, protocols, err, errlen);
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(prof, "id"));
        const cJSON *m;
        cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(prof, "models")) {
            const char *name = cJSON_GetStringValue(m);
            if (rc) break;
            if (!id || !name || strlen(name) >= CATALOG_NAME_MAX || strlen(id) >= CATALOG_ID_MAX)
                rc = fail(err, errlen, "modele ou profil trop long", name);
            else if (s_n_models >= CATALOG_MODELS_MAX)
                rc = fail(err, errlen, "trop de modeles", name);
            else {
                snprintf(s_models[s_n_models].name, CATALOG_NAME_MAX, "%s", name);
                snprintf(s_models[s_n_models].profile, CATALOG_ID_MAX, "%s", id);
                s_n_models++;
            }
        }
    }
    cJSON_Delete(root);
    if (rc) reset();
    else s_n_builtin = s_n_profiles;
    return rc;
}

/* ── Profils de l'utilisateur (docs/PROFILES.md, section 5 ; issue #134, section 9) ──
 * Un profil utilisateur DERIVE d'un profil existant et ne porte que ce qu'il change. Il ne change ni le protocole, ni
 * la methode, ni la bande : ce serait un autre profil de base. Il ne porte jamais d'identite d'appareil. Seuls ces
 * champs sont admis ; tout autre est refuse, plutot qu'ignore (on croirait l'avoir regle). */
static const char *const USER_KEYS[]       = { CATALOG_DERIVED_KEYS };
static const char *const USER_RADIO_KEYS[] = { CATALOG_DERIVED_RADIO_KEYS };
static const char *const USER_TX_KEYS[]    = { CATALOG_DERIVED_TX_KEYS };
#define COUNT_OF(a) (sizeof (a) / sizeof (a)[0])
static bool only_keys(const cJSON *o, const char *const *keys, size_t n, const char **bad) {
    const cJSON *k;
    cJSON_ArrayForEach(k, o) {
        bool ok = false;
        for (size_t i = 0; i < n && !ok; i++) ok = !strcmp(k->string, keys[i]);
        if (!ok) { *bad = k->string; return false; }
    }
    return true;
}
/* Identifiant de profil : [a-z0-9]+(-[a-z0-9]+)*, le motif du schema (Profile.id). */
static bool profile_id_ok(const char *id) {
    if (!id || !id[0] || id[0] == '-' || strlen(id) >= CATALOG_ID_MAX) return false;
    for (const char *c = id; *c; c++) {
        const bool alnum = (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9');
        if (!alnum && !(*c == '-' && c[1] && c[1] != '-')) return false;
    }
    return true;
}
/* Le type choisi doit pouvoir s'emettre par le protocole herite : un protocole a codes (KeeLoq, Somfy) n'emet que les
 * commandes qu'il code, et pas de bouton pas a pas ; un rejeu ne capture que montee, stop, descente et pas a pas. */
static bool type_fits(const catalog_type_t *t, catalog_encoder_t enc) {
    for (int c = 0; c < CAT_CMD_COUNT; c++) {
        if (t->slot[c] == CATALOG_NO_SLOT) continue;
        if (catalog_encoder_captures(enc)) { if (c == CAT_CMD_PROG) return false; continue; }
        if (t->step.len || catalog_code(enc, (catalog_cmd_t)c) == CATALOG_NO_CODE) return false;
    }
    return true;
}
static int read_user_profile(const cJSON *p, char *err, size_t errlen) {
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
    const char *bad = NULL;
    if (!cJSON_IsObject(p)) return fail(err, errlen, "profil : objet attendu", NULL);
    if (!profile_id_ok(id)) return fail(err, errlen, "identifiant invalide ([a-z0-9] et tirets)", id);
    if (catalog_profile(id)) return fail(err, errlen, "identifiant deja pris", id);
    if (!cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "inherits")))
        return fail(err, errlen, "un profil utilisateur derive d'un profil existant (inherits)", id);
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "name"));
    if (!name || !name[0]) return fail(err, errlen, "nom absent", id);
    if (!only_keys(p, USER_KEYS, COUNT_OF(USER_KEYS), &bad)) return fail(err, errlen, "champ non modifiable dans un profil derive", bad);
    const cJSON *radio = cJSON_GetObjectItemCaseSensitive(p, "radio"), *tx = cJSON_GetObjectItemCaseSensitive(p, "tx");
    /* Des objets, et rien d'autre : les elements d'un tableau n'ont pas de nom, only_keys les lirait sans. */
    if (radio && !cJSON_IsObject(radio)) return fail(err, errlen, "radio : objet attendu", id);
    if (tx && !cJSON_IsObject(tx)) return fail(err, errlen, "tx : objet attendu", id);
    if (radio && !only_keys(radio, USER_RADIO_KEYS, COUNT_OF(USER_RADIO_KEYS), &bad)) return fail(err, errlen, "radio : seules la porteuse et la modulation d'une copie se changent", bad);
    if (tx && !only_keys(tx, USER_TX_KEYS, COUNT_OF(USER_TX_KEYS), &bad)) return fail(err, errlen, "tx : champ inconnu", bad);
    const int before = s_n_profiles;
    if (read_profile(p, NULL, err, errlen) != 0) return -1;   /* sans protocole : il herite le sien */
    catalog_profile_t *out = &s_profiles[before];
    out->user = true;
    const catalog_type_t *t = catalog_type(out->type);
    if (!t) { s_n_profiles = before; return fail(err, errlen, "type inconnu", out->type); }
    if (!type_fits(t, out->encoder)) { s_n_profiles = before; return fail(err, errlen, "ce type ne s'emet pas par le protocole de la base", out->type); }
    return 0;
}

static int load_user(const char *json, bool strict, const char *focus, char *err, size_t errlen) {
    if (err && errlen) err[0] = 0;
    s_n_profiles = s_n_builtin;
    memset(&s_profiles[s_n_builtin], 0, sizeof s_profiles[0] * (CATALOG_PROFILES_MAX - s_n_builtin));
    if (!json || !json[0]) return 0;
    cJSON *root = cJSON_Parse(json);
    if (!cJSON_IsArray(root)) { cJSON_Delete(root); return fail(err, errlen, "profils utilisateur : liste JSON attendue", NULL); }
    int refused = 0;
    char why[CATALOG_ERR_MAX];
    const cJSON *p;
    cJSON_ArrayForEach(p, root) {
        if (read_user_profile(p, why, sizeof why) == 0) continue;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
        const bool focused = focus && id && !strcmp(id, focus);
        if ((!refused || focused) && err && errlen) snprintf(err, errlen, "%s", why);   /* la premiere, ou celle du profil vise */
        refused++;
        if (strict) { s_n_profiles = s_n_builtin; break; }
    }
    cJSON_Delete(root);
    return strict && refused ? -1 : refused;
}
int catalog_load_user(const char *json, bool strict, char *err, size_t errlen) { return load_user(json, strict, NULL, err, errlen); }
int catalog_load_user_focus(const char *json, const char *focus, char *err, size_t errlen) { return load_user(json, false, focus, err, errlen); }
int catalog_builtin_count(void) { return s_n_builtin; }

const catalog_protocol_t *catalog_protocol(catalog_encoder_t enc) {
    return (enc < CAT_ENC_COUNT && s_proto[enc].present) ? &s_proto[enc] : NULL;
}
int catalog_code(catalog_encoder_t enc, catalog_cmd_t cmd) {
    const catalog_protocol_t *p = catalog_protocol(enc);
    return (p && cmd < CAT_CMD_COUNT) ? p->code[cmd] : CATALOG_NO_CODE;
}
int catalog_model_count(void) { return s_n_models; }
const catalog_model_t *catalog_model(int i) { return (i >= 0 && i < s_n_models) ? &s_models[i] : NULL; }

const catalog_type_t *catalog_type(const char *key) {
    for (int i = 0; key && i < s_n_types; i++) if (!strcmp(s_types[i].key, key)) return &s_types[i];
    return NULL;
}
const char *catalog_type_of_legacy(int code) {
    for (int i = 0; code != CATALOG_NO_LEGACY && i < s_n_types; i++) if (s_types[i].legacy == code) return s_types[i].key;
    return NULL;
}
const catalog_profile_t *catalog_profile(const char *id) {
    for (int i = 0; id && i < s_n_profiles; i++) if (!strcmp(s_profiles[i].id, id)) return &s_profiles[i];
    return NULL;
}
const catalog_profile_t *catalog_profile_at(int i) { return (i >= 0 && i < s_n_profiles) ? &s_profiles[i] : NULL; }
const catalog_profile_t *catalog_profile_infer(catalog_encoder_t enc, bool enrol, const char *brand) {
    const catalog_profile_t *first = NULL;
    for (int i = 0; i < s_n_profiles; i++) {
        const catalog_profile_t *p = &s_profiles[i];
        if (p->encoder != enc || p->enrol != enrol) continue;
        if (brand && brand[0] && !strcmp(p->brand, brand)) return p;
        if (!first) first = p;
    }
    return first;
}
