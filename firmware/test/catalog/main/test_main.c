/* Banc hote du catalogue (catalog.c), sur le VRAI profiles.json. Voir README.md.
 *
 * 1. Le firmware lit, dans le catalogue, EXACTEMENT les valeurs qu'il avait en dur jusqu'a la v0.2.17
 *    (shutters.c, pfx_enrol.c, somfy_tx.h) : le passage au catalogue ne change aucune emission.
 * 2. Les codes Somfy du catalogue sont ceux de la norme que l'encodeur connait (somfy_rts.h).
 * 3. Un catalogue faux est refuse en entier : rien n'est lu, donc rien n'est emis.
 *
 * Rend 1 au premier echec. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "catalog.h"
#include "tx_te.h"
#include "somfy_rts.h"
#include "modulation.h"
#include "fixed_code.h"

/* Le profil du catalogue qui reconnait le modele NeoSol. */
#define NEOSOL_PROFILE "neosol-enrol"
/* Un profil qui herite (Eveno), sa base, et la marque qui le designe. */
#define EVENO_PROFILE          "eveno-enrol"
#define PROFALUX_ENROL_PROFILE "profalux-enrol"
#define EVENO_BRAND            "Eveno"
/* L'entite Home Assistant que profiles.json declare pour le volet et pour le portail. */
#define COVER_COMPONENT "cover"
#define SHUTTER_CLASS   "shutter"
#define GATE_CLASS      "gate"
/* L'entite d'un type ecrit a la main : sans elle, le type est refuse avant la faute qu'un essai vise. */
#define ENT "\"entity\":{\"component\":\"" COVER_COMPONENT "\",\"device_class\":\"" SHUTTER_CLASS "\"}"

/* Profils utilisateur d'essai : leurs identifiants, leur marque, leur porteuse ; le profil de rejeu livre ; les types. */
#define USER_PROFILE   "franciaflex-enrol"
#define USER_CHILD     "franciaflex-salon"
#define USER_BRAND     "Franciaflex"
#define USER_FREQ      868330u
#define REPLAY_PROFILE "came-replay"
#define GATE_KEY       "portail"
#define SHUTTER_KEY    "volet"
#define REMOTE_KEY     "telecommande"
#define REMOTE_PROFILE "remote-copy-433"
#define BUTTON_COMPONENT "button"

static int s_fail;
#define CHECK(cond, what) do { if (cond) printf("  ok   %s\n", what); else { printf("  ECHEC %s\n", what); s_fail = 1; } } while (0)

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *s = malloc((size_t)n + 1);
    if (s && fread(s, 1, (size_t)n, f) != (size_t)n) { free(s); s = NULL; }
    if (s) s[n] = 0;
    fclose(f);
    return s;
}

/* Le catalogue est refuse POUR LA RAISON ATTENDUE (sinon un refus pour une autre faute passerait pour
 * la bonne), et plus rien n'est lu. */
static void refused(const char *json, const char *reason, const char *what) {
    char err[CATALOG_ERR_MAX];
    int rc = catalog_load(json, err, sizeof err);
    CHECK(rc == -1 && strstr(err, reason) && !catalog_protocol(CAT_ENC_KEELOQ) && catalog_model_count() == 0
          && !catalog_type_of_legacy(0) && !catalog_profile_infer(CAT_ENC_KEELOQ, true, ""), what);
    if (rc != -1 || !strstr(err, reason)) printf("       raison : %s\n", err);
}

/* Une couche utilisateur refusee POUR LA RAISON ATTENDUE ; les profils livres restent lus. */
static void user_refused(const char *json, const char *reason, const char *what) {
    char err[CATALOG_ERR_MAX];
    int rc = catalog_load_user(json, true, err, sizeof err);
    CHECK(rc == -1 && strstr(err, reason) && catalog_profile(PROFALUX_ENROL_PROFILE) && catalog_builtin_count() > 0
          && catalog_code(CAT_ENC_KEELOQ, CAT_CMD_UP) != CATALOG_NO_CODE, what);
    if (rc != -1 || !strstr(err, reason)) printf("       raison : %s\n", err);
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "../../main/web/profiles.json";
    char *real = read_file(path);
    if (!real) { printf("profiles.json illisible : %s\n", path); return 1; }
    char err[CATALOG_ERR_MAX];

    printf("Le vrai catalogue :\n");
    CHECK(catalog_load(real, err, sizeof err) == 0, "C1 lu sans erreur");
    if (err[0]) printf("       %s\n", err);

    const catalog_protocol_t *k = catalog_protocol(CAT_ENC_KEELOQ);
    CHECK(k && k->code[CAT_CMD_UP] == 0x2 && k->code[CAT_CMD_STOP] == 0x4 && k->code[CAT_CMD_DOWN] == 0x8,
          "C2 KeeLoq : boutons 0x2 / 0x4 / 0x8 (ex PFX_BTN_UP/STOP/DOWN)");
    CHECK(k && k->code[CAT_CMD_PROG] == CATALOG_NO_CODE, "C3 KeeLoq : pas de commande prog");
    CHECK(k && k->press_frames == 10 && k->press_gap_us == 0, "C4 KeeLoq : 10 trames par appui (ex PRESS_REPEATS)");
    CHECK(k && k->enrol.code == 0x5 && k->enrol.frames_per_burst == 9 && k->enrol.bursts == 5 && k->enrol.burst_gap_ms == 15,
          "C5 KeeLoq : apprentissage 0x5, 5 salves de 9 trames a 15 ms (ex BTN_LEARN, PFX_BURST, PFX_LEARN_ROUNDS)");

    const catalog_protocol_t *s = catalog_protocol(CAT_ENC_SOMFY_RTS);
    CHECK(s && s->code[CAT_CMD_UP] == SOMFY_RTS_CMD_UP && s->code[CAT_CMD_STOP] == SOMFY_RTS_CMD_MY
          && s->code[CAT_CMD_DOWN] == SOMFY_RTS_CMD_DOWN && s->code[CAT_CMD_PROG] == SOMFY_RTS_CMD_PROG,
          "C6 Somfy : codes de la norme (somfy_rts.h), stop = My");
    CHECK(s && s->press_frames == 2, "C7 Somfy : 2 trames par appui (ex SOMFY_RTS_TX_REPEATS 1, apres la 1re)");
    CHECK(s && s->enrol.command == CAT_CMD_PROG && s->enrol.code == CATALOG_NO_CODE, "C8 Somfy : appairage par la commande prog");

    const catalog_protocol_t *r = catalog_protocol(CAT_ENC_RAW_REPLAY);
    CHECK(r && r->press_frames == 8 && r->press_gap_us == 12000, "C9 rejeu : 8 trames, 12 ms entre deux (ex REJEU_REPEATS, REJEU_GAP_US)");
    CHECK(catalog_code(CAT_ENC_RAW_REPLAY, CAT_CMD_UP) == CATALOG_NO_CODE, "C10 rejeu : aucun code, la trame est la capture");

    /* Les modeles d'avant le catalogue, dans leur ordre, et le profil qui reconnait le troisieme. */
    static const char *const MODELS[] = { "Profalux MAI-EMPX / MUR / NOE", "FranciaFlex M4G", "Profalux NeoSol", "Profalux MAI-RDPX / RDTELPX" };
    bool same = catalog_model_count() >= 4;
    for (int i = 0; same && i < 4; i++) same = !strcmp(catalog_model(i)->name, MODELS[i]);
    CHECK(same, "C11 modeles dans l'ordre d'avant (le numero d'un modele est garde en NVS)");
    CHECK(catalog_model(2) && !strcmp(catalog_model(2)->profile, NEOSOL_PROFILE), "C12 un modele designe son profil");
    CHECK(catalog_model(catalog_model_count()) == NULL && catalog_model(-1) == NULL, "C13 modele hors borne : NULL");
    CHECK(catalog_cmd_of("stop") == CAT_CMD_STOP && catalog_cmd_of("step") == -1 && catalog_cmd_of(NULL) == -1, "C14 commande par son nom");

    printf("Types et profils :\n");
    const char *shutter = catalog_type_of_legacy(0), *gate = catalog_type_of_legacy(1);
    CHECK(shutter && gate && catalog_type(shutter)->positional && !catalog_type(gate)->positional,
          "C16 mode legacy : 0 et 1 designent un type positionnel et un type sans position");
    CHECK(catalog_type_of_legacy(7) == NULL && catalog_type("inconnu") == NULL, "C17 numero ou cle inconnus : NULL");
    const catalog_type_t *st = catalog_type(shutter), *gt = catalog_type(gate);
    /* La cle de capture du bouton qui porte une commande, NULL si aucun : ce que l'emission rejoue */
    #define KEY_OF(pad, cmd) catalog_button_capture(catalog_pad_button((pad), (pad)->slot[(cmd)]))
    #define KEY_IS(pad, cmd, want) (KEY_OF(pad, cmd) && !strcmp(KEY_OF(pad, cmd), (want)))
    CHECK(st && KEY_IS(&st->pad, CAT_CMD_UP, "up") && KEY_IS(&st->pad, CAT_CMD_STOP, "stop")
          && KEY_IS(&st->pad, CAT_CMD_DOWN, "down") && st->pad.slot[CAT_CMD_PROG] == CATALOG_NO_SLOT,
          "C24 volet : chaque commande a son bouton, sa trame sous son nom ; prog n'est porte par aucun bouton");
    CHECK(gt && KEY_IS(&gt->pad, CAT_CMD_UP, "up") && KEY_IS(&gt->pad, CAT_CMD_STOP, "up")
          && KEY_IS(&gt->pad, CAT_CMD_DOWN, "up") && gt->pad.slot[CAT_CMD_PROG] == CATALOG_NO_SLOT,
          "C25 portail : son bouton pas a pas porte les commandes de son cycle, sur une seule trame rangee sous up (captures d'avant)");
    bool names = catalog_cmd_name(CAT_CMD_COUNT) == NULL;
    for (int c = 0; c < CAT_CMD_COUNT; c++) names = names && catalog_cmd_of(catalog_cmd_name((catalog_cmd_t)c)) == c;
    CHECK(names, "C26 nom d'une commande : celui que catalog_cmd_of relit");
    CHECK(gt && gt->pad.step.len == 4 && gt->pad.step.act[0] == CAT_CMD_UP && gt->pad.step.act[2] == CAT_CMD_DOWN && gt->pad.step.press_gap_ms > 0
          && st && st->pad.step.len == 0, "C27 le portail a un cycle pas a pas et son delai ; le volet n'en a pas");
    CHECK(st && gt && st->component == CAT_COMPONENT_COVER && !strcmp(st->device_class, SHUTTER_CLASS)
          && gt->component == CAT_COMPONENT_COVER && !strcmp(gt->device_class, GATE_CLASS)
          && !strcmp(catalog_component_name(CAT_COMPONENT_COVER), COVER_COMPONENT) && catalog_component_name(CAT_COMPONENT_COUNT) == NULL,
          "C28 entite Home Assistant : le volet est un cover shutter, le portail un cover gate");
    const catalog_profile_t *eveno = catalog_profile(EVENO_PROFILE), *base = catalog_profile(PROFALUX_ENROL_PROFILE);
    CHECK(eveno && base && eveno->freq_khz != base->freq_khz && eveno->te_us == base->te_us
          && eveno->repeat_bit == base->repeat_bit && eveno->rmt == base->rmt && eveno->encoder == CAT_ENC_KEELOQ
          && eveno->enrol && !strcmp(eveno->type, base->type),
          "C18 heritage : Eveno change sa porteuse et garde le reste de sa base");
    CHECK(catalog_profile_infer(CAT_ENC_KEELOQ, true, EVENO_BRAND) == eveno, "C19 fiche ancienne : la marque designe le profil");
    CHECK(catalog_profile_infer(CAT_ENC_KEELOQ, true, "") == base && catalog_profile_infer(CAT_ENC_KEELOQ, true, "Marque inconnue") == base,
          "C20 fiche ancienne sans marque connue : le premier profil de l'encodeur et de la methode");
    CHECK(catalog_profile_infer(CAT_ENC_KEELOQ, false, "") && !catalog_profile_infer(CAT_ENC_KEELOQ, false, "")->enrol,
          "C21 copie et enrolement ne se confondent pas");
    CHECK(catalog_profile_infer(CAT_ENC_SOMFY_RTS, false, "") == NULL, "C22 aucun profil de cet encodeur et de cette methode : NULL");
    CHECK(catalog_profile_infer(CAT_ENC_COUNT, true, "") == NULL && catalog_profile_infer(CAT_ENC_COUNT, true, EVENO_BRAND) == NULL,
          "C23 protocole inconnu de ce firmware (io d'une autre branche) : aucun profil, meme avec une marque");

    printf("Un catalogue faux est refuse en entier :\n");
    refused("{", "JSON illisible", "R1 JSON illisible");
    refused(NULL, "JSON illisible", "R2 pas de texte");
    refused("{\"protocols\":{\"x\":{\"encoder\":\"nice\",\"press\":{\"frames\":1}}}}", "encodeur inconnu", "R3 encodeur inconnu de ce firmware");
    refused("{\"protocols\":{\"a\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1}},\"b\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1}}}}",
            "deux protocoles", "R4 deux protocoles pour le meme encodeur");
    refused("{\"protocols\":{\"a\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"commands\":{\"up\":{\"code\":16}},\"press\":{\"frames\":1}}}}", "code de commande", "R5 code hors 0..15");
    refused("{\"protocols\":{\"a\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"commands\":{\"up\":{\"code\":2}},\"press\":{}}}}", "press.frames", "R6 press.frames absent");
    refused("{\"protocols\":{\"a\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1.5}}}}", "press.frames", "R7 press.frames pas entier");
    refused("{\"protocols\":{\"a\":{\"encoder\":\"somfy-rts\",\"modulation\":\"OOK\",\"press\":{\"frames\":2},\"enrol\":{\"command\":\"prog\"}}}}",
            "enrol.command", "R8 enrol.command sans code dans commands");
    refused("{\"protocols\":{\"a\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1},\"enrol\":{\"code\":5}}}}",
            "enrol : code", "R9 enrolement KeeLoq sans ses salves");
    refused("{\"protocols\":[]}", "objet protocols", "R10 protocols n'est pas un objet");
    refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"legacy\":{\"code\":0}},\"b\":{" ENT ",\"legacy\":{\"code\":0}}}}", "meme numero legacy", "R12 deux types avec le meme numero legacy");
    refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"legacy\":{\"code\":300}}}}", "legacy.code hors", "R15 numero legacy hors 0..255");
    refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"buttons\":[{\"id\":\"x\",\"command\":\"ouvre\"}]}}}", "bouton de commande inconnue", "R16 bouton d'une commande inconnue");
    refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"buttons\":[{\"id\":\"x\",\"command\":\"step\",\"cycle\":[\"up\",\"ouvre\"]}]}}}", "cycle : commande inconnue", "R17 cycle d'une commande inconnue");
    refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"buttons\":[{\"id\":\"x\",\"command\":\"step\",\"cycle\":[\"up\",\"stop\",\"down\",\"stop\",\"up\"],\"press_gap_ms\":1000}]}}}", "cycle trop long", "R18 cycle plus long que le lecteur");
    refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"buttons\":[{\"id\":\"x\",\"command\":\"step\",\"cycle\":[\"up\",\"down\"]}]}}}", "sans cycle ou sans press_gap_ms", "R19 bouton pas a pas sans delai");
    refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"buttons\":[{\"id\":\"x\",\"command\":\"step\",\"cycle\":[\"up\",\"down\"],\"press_gap_ms\":1000,\"position\":{\"row\":0,\"col\":0}},{\"id\":\"y\",\"command\":\"step\",\"cycle\":[\"up\",\"down\"],\"press_gap_ms\":1000}]}}}", "deux boutons pas a pas", "R20 deux boutons pas a pas");
    refused("{\"protocols\":{},\"types\":{\"a\":{\"entity\":{\"component\":\"light\",\"device_class\":\"shutter\"}}}}", "entity.component inconnu", "R21 famille d'entite que ce firmware n'annonce pas");
    refused("{\"protocols\":{},\"types\":{\"a\":{\"entity\":{\"component\":\"cover\",\"device_class\":\"lumiere\"}}}}", "entity.device_class inconnue", "R22 classe d'entite inconnue");
    refused("{\"protocols\":{},\"types\":{\"a\":{}}}", "entity.component inconnu", "R23 type sans entite");
    refused("{\"protocols\":{\"p\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1}}},\"types\":{\"v\":{" ENT "},\"w\":{" ENT "}},"
            "\"profiles\":[{\"id\":\"a\",\"protocol\":\"p\",\"types\":[\"v\",\"w\"],\"radio\":{\"freq_khz\":868000}}]}",
            "plus de types que la fiche", "R24 profil a deux types, la fiche n'en retient qu'un");
    refused("{\"protocols\":{},\"types\":{\"garage door\":{" ENT "}}}", "cle de type hors", "R27 cle de type avec un espace (les attributs publies la refuseraient)");
    refused("{\"protocols\":{},\"types\":{\"Volet\":{" ENT "}}}", "cle de type hors", "R28 cle de type en majuscule");
    refused("{\"protocols\":{\"c\":{\"encoder\":\"raw-replay\",\"press\":{\"frames\":8}}},\"types\":{\"v\":{" ENT "}}}",
            "press.gap_us exige", "R25 rejeu sans ecart entre trames");
    {   /* un TE de profil hors de la plage que la radio emet (tx_te.h) */
        char doc[512];
        snprintf(doc, sizeof doc, "{\"protocols\":{\"p\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1}}},\"types\":{\"v\":{" ENT "}},"
                 "\"profiles\":[{\"id\":\"a\",\"protocol\":\"p\",\"types\":[\"v\"],\"radio\":{\"freq_khz\":868000},\"tx\":{\"te_us\":%u}}]}",
                 (unsigned)(TX_TE_MAX_US + 1));
        refused(doc, "tx.te_us hors bornes", "R26 TE de profil au-dessus de la plage de la radio");
    }
    refused("{\"protocols\":{\"p\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1}}},\"types\":{\"v\":{" ENT "}},"
            "\"profiles\":[{\"id\":\"b\",\"inherits\":\"a\"},{\"id\":\"a\",\"protocol\":\"p\",\"types\":[\"v\"],\"radio\":{\"freq_khz\":868000}}]}",
            "base absente", "R13 base declaree apres ce qui en herite");
    refused("{\"protocols\":{\"p\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1}}},\"types\":{\"v\":{" ENT "}},"
            "\"profiles\":[{\"id\":\"a\",\"protocol\":\"p\",\"types\":[\"v\"]}]}",
            "sans protocole, type ou porteuse", "R14 profil sans porteuse");
    refused("{\"protocols\":{\"p\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1}}},\"types\":{\"v\":{" ENT "}},"
            "\"profiles\":[{\"id\":\"a\",\"protocol\":\"p\",\"types\":[\"v\"],\"radio\":{\"freq_khz\":868000}}]}",
            "radio.band manquant", "R14b profil de base sans bande");
    /* un modele de trop : CATALOG_MODELS_MAX + 1 noms */
    char many[4096]; int n = snprintf(many, sizeof many, "{\"protocols\":{\"a\":{\"encoder\":\"keeloq\",\"modulation\":\"OOK\",\"press\":{\"frames\":1}}},\"types\":{\"v\":{" ENT "}},"
                               "\"profiles\":[{\"id\":\"p\",\"protocol\":\"a\",\"types\":[\"v\"],\"radio\":{\"freq_khz\":868000,\"band\":\"868\"},\"models\":[");
    for (int i = 0; i <= CATALOG_MODELS_MAX; i++) n += snprintf(many + n, sizeof many - (size_t)n, "%s\"m%d\"", i ? "," : "", i);
    snprintf(many + n, sizeof many - (size_t)n, "]}]}");
    refused(many, "trop de modeles", "R11 trop de modeles");

    printf("Un bon catalogue relu apres un faux :\n");
    CHECK(catalog_load(real, err, sizeof err) == 0 && catalog_code(CAT_ENC_KEELOQ, CAT_CMD_UP) == 0x2, "C15 relu entier");

    printf("Profils de l'utilisateur (derives) :\n");
    {
        const catalog_profile_t *base = catalog_profile(PROFALUX_ENROL_PROFILE);
        const catalog_profile_t *replay_base = catalog_profile(REPLAY_PROFILE);
        char doc[1024];
        snprintf(doc, sizeof doc, "[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"brand\":\"" USER_BRAND "\","
                 "\"radio\":{\"freq_khz\":%u},\"test\":{\"status\":\"untested\"}},"
                 "{\"id\":\"" USER_CHILD "\",\"inherits\":\"" USER_PROFILE "\",\"name\":\"n2\"}]", (unsigned)USER_FREQ);
        CHECK(catalog_load_user(doc, true, err, sizeof err) == 0, "U1 profil derive enregistre");
        const catalog_profile_t *u = catalog_profile(USER_PROFILE), *child = catalog_profile(USER_CHILD);
        CHECK(u && u->user && u->freq_khz == USER_FREQ && base && u->encoder == base->encoder && u->te_us == base->te_us && !strcmp(u->brand, USER_BRAND),
              "U2 il prend de sa base ce qu'il ne change pas, et porte sa porteuse");
        CHECK(child && child->user && child->freq_khz == USER_FREQ, "U3 un derive d'un profil utilisateur herite de lui");
        CHECK(base && !base->user && catalog_builtin_count() > 0 && catalog_profile(base->id) == base, "U4 les profils livres ne bougent pas");
        CHECK(catalog_load_user("[]", true, err, sizeof err) == 0 && !catalog_profile(USER_PROFILE), "U5 une nouvelle liste remplace la precedente");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"protocol\":\"rts\"}]", "champ non modifiable", "U6 le protocole ne se change pas");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"add\":\"copy\"}]", "champ non modifiable", "U7 la methode ne se change pas");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"models\":[\"m\"]}]", "champ non modifiable", "U8 un derive n'ajoute pas de modele (leur ordre est un contrat)");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"radio\":{\"band\":\"433\"}}]", "seules la porteuse", "U9 la bande ne se change pas");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"radio\":[{}]}]", "radio : objet attendu", "U9b radio en tableau : refus, pas de plantage");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"tx\":[{}]}]", "tx : objet attendu", "U9c tx en tableau : refus, pas de plantage");
        /* La bande s'herite de la base (les profils utilisateur ne la changent pas) ; le controle de la carte la lit. */
        CHECK(catalog_load_user("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\"}]", true, err, sizeof err) == 0
              && catalog_profile(USER_PROFILE)->band[0] && !strcmp(catalog_profile(USER_PROFILE)->band, catalog_profile(PROFALUX_ENROL_PROFILE)->band),
              "U9d la bande s'herite de la base");
        /* Une liste qui garde un profil deja refuse : la raison rendue est celle du profil vise, pas la premiere. */
        {
            const int r = catalog_load_user_focus("[{\"id\":\"x-gone\",\"inherits\":\"absent\",\"name\":\"n\"},"
                                                  "{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"radio\":[{}]}]",
                                                  USER_PROFILE, err, sizeof err);
            CHECK(r == 2 && strstr(err, "radio : objet attendu") && strstr(err, USER_PROFILE), "U9e la raison est celle du profil vise");
            const int r2 = catalog_load_user_focus("[{\"id\":\"x-gone\",\"inherits\":\"absent\",\"name\":\"n\"},"
                                                   "{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\"}]",
                                                   USER_PROFILE, err, sizeof err);
            CHECK(r2 == 1 && catalog_profile(USER_PROFILE) && !catalog_profile("x-gone"), "U9f un profil deja refuse n'empeche pas les autres de se charger");
        }
        catalog_load_user("[]", true, err, sizeof err);
        user_refused("[{\"id\":\"" PROFALUX_ENROL_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\"}]", "deja pris", "U10 un identifiant livre ne se reprend pas");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"name\":\"n\"}]", "inherits", "U11 un profil utilisateur derive toujours");
        user_refused("[{\"id\":\"Franciaflex\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\"}]", "identifiant invalide", "U12 identifiant hors motif");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"absent\",\"name\":\"n\"}]", "base absente", "U13 base introuvable");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"types\":[\"" GATE_KEY "\"]}]", "ne s'emet pas", "U14 un portail pas a pas ne s'emet pas en KeeLoq");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"types\":[\"absent\"]}]", "type inconnu", "U15 type inconnu");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\"}]", "nom absent", "U16 profil sans nom");
        CHECK(replay_base && catalog_load_user("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" REPLAY_PROFILE "\",\"name\":\"n\",\"types\":[\"" SHUTTER_KEY "\"]}]", true, err, sizeof err) == 0
              && catalog_profile(USER_PROFILE) && !strcmp(catalog_profile(USER_PROFILE)->type, SHUTTER_KEY), "U17 un rejeu peut devenir un volet");
        /* Au demarrage, un profil refuse (sa base a disparu a la mise a jour) est saute, les autres restent. */
        int skipped = catalog_load_user("[{\"id\":\"x-gone\",\"inherits\":\"absent\",\"name\":\"n\"},{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\"}]", false, err, sizeof err);
        CHECK(skipped == 1 && catalog_profile(USER_PROFILE) && !catalog_profile("x-gone"), "U18 au demarrage, un profil refuse est saute, les autres restent");
        catalog_load_user("[]", true, err, sizeof err);
    }

    printf("Modulation : imposee par un protocole natif, choisie par le profil d'une copie :\n");
    {
        const catalog_profile_t *pfx = catalog_profile(PROFALUX_ENROL_PROFILE), *rj = catalog_profile(REPLAY_PROFILE);
        CHECK(pfx && pfx->modem.mod == MOD_OOK && pfx->modem.deviation_khz == 0 && catalog_protocol(CAT_ENC_KEELOQ)
              && !catalog_protocol(CAT_ENC_KEELOQ)->profile_modulation, "M1 KeeLoq : l'OOK de son protocole");
        CHECK(rj && rj->modem.mod == MOD_OOK && catalog_protocol(CAT_ENC_RAW_REPLAY) && catalog_protocol(CAT_ENC_RAW_REPLAY)->profile_modulation,
              "M2 rejeu CAME : l'OOK de son profil, le protocole laisse choisir");
        char doc[512];
        snprintf(doc, sizeof doc, "[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" REPLAY_PROFILE "\",\"name\":\"n\",\"radio\":{\"modulation\":\"%s\",\"deviation_khz\":%u}},"
                 "{\"id\":\"" USER_CHILD "\",\"inherits\":\"" USER_PROFILE "\",\"name\":\"n\",\"radio\":{\"modulation\":\"%s\"}}]",
                 modulation_name(MOD_2FSK), MODULATION_DEVIATION_MIN_KHZ + 18, modulation_name(MOD_OOK));
        CHECK(catalog_load_user(doc, true, err, sizeof err) == 0 && catalog_profile(USER_PROFILE)
              && catalog_profile(USER_PROFILE)->modem.mod == MOD_2FSK && catalog_profile(USER_PROFILE)->modem.deviation_khz == MODULATION_DEVIATION_MIN_KHZ + 18,
              "M3 une copie derivee passe en 2-FSK avec sa deviation");
        CHECK(catalog_profile(USER_CHILD) && catalog_profile(USER_CHILD)->modem.mod == MOD_OOK && catalog_profile(USER_CHILD)->modem.deviation_khz == 0,
              "M4 repasser en OOK n'herite pas la deviation de sa base");
        if (!catalog_profile(USER_PROFILE)) printf("       raison : %s\n", err);
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"radio\":{\"modulation\":\"2-FSK\",\"deviation_khz\":20}}]",
                     "imposee par le protocole", "M5 un profil natif ne change pas sa modulation");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" REPLAY_PROFILE "\",\"name\":\"n\",\"radio\":{\"modulation\":\"2-FSK\"}}]",
                     "deviation", "M6 2-FSK sans deviation");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" REPLAY_PROFILE "\",\"name\":\"n\",\"radio\":{\"deviation_khz\":20}}]",
                     "deviation", "M7 deviation en OOK");
        user_refused("[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" REPLAY_PROFILE "\",\"name\":\"n\",\"radio\":{\"modulation\":\"4-FSK\"}}]",
                     "modulation inconnue", "M8 une modulation qu'une copie ne rejoue pas");
        snprintf(doc, sizeof doc, "[{\"id\":\"" USER_PROFILE "\",\"inherits\":\"" REPLAY_PROFILE "\",\"name\":\"n\",\"radio\":{\"modulation\":\"GFSK\",\"deviation_khz\":%u}}]",
                 MODULATION_DEVIATION_MAX_KHZ + 1);
        user_refused(doc, "deviation_khz hors bornes", "M9 deviation au-dela du registre");
        catalog_load_user("[]", true, err, sizeof err);
        refused("{\"protocols\":{\"a\":{\"encoder\":\"keeloq\",\"press\":{\"frames\":1}}}}", "modulation absente", "M10 protocole natif sans modulation");
        refused("{\"protocols\":{\"c\":{\"encoder\":\"raw-replay\",\"modulation\":\"OOK\",\"press\":{\"frames\":8,\"gap_us\":12000}}}}",
                "c'est le profil qui la choisit", "M11 protocole de rejeu qui impose une modulation");
        refused("{\"protocols\":{\"c\":{\"encoder\":\"raw-replay\",\"press\":{\"frames\":8,\"gap_us\":12000}}},\"types\":{\"v\":{" ENT "}},"
                "\"profiles\":[{\"id\":\"a\",\"protocol\":\"c\",\"types\":[\"v\"],\"radio\":{\"freq_khz\":433920}}]}",
                "sans modulation", "M12 profil de copie sans modulation");
        CHECK(catalog_load(real, err, sizeof err) == 0, "M13 relu entier");
        /* Les registres : MOD_FORMAT de la fiche CC1101, et la deviation que DEVIATN pose a moins d'un pas pres. */
        CHECK(modulation_mod_format(MOD_OOK) == 3 && modulation_mod_format(MOD_2FSK) == 0 && modulation_mod_format(MOD_GFSK) == 1, "M14 MOD_FORMAT de MDMCFG2");
        /* Le quartz est celui que la puce declare (boards/chips/cc1101.json, passe par CMakeLists.txt) ; les bornes de la
         * deviation tiennent dans ce que DEVIATN sait poser avec lui (M = 0 et E = 0, M = 7 et E = 7). */
        const double step = CC1101_XOSC_KHZ / 131072.0;
        CHECK(MODULATION_DEVIATION_MIN_KHZ >= step * 8 && MODULATION_DEVIATION_MAX_KHZ <= step * 15 * 128,
              "M15a bornes de la deviation dans ce que DEVIATN pose avec le quartz declare");
        bool close = true;
        for (unsigned k = MODULATION_DEVIATION_MIN_KHZ; k <= MODULATION_DEVIATION_MAX_KHZ; k++) {
            const uint8_t r = modulation_deviatn(k, CC1101_XOSC_KHZ);
            const double got = step * (8 + (r & 7)) * (double)(1u << ((r >> 4) & 7));
            if (got < k * 0.9 - 1 || got > k * 1.1 + 1) { close = false; printf("       %u kHz -> 0x%02X = %.1f kHz\n", k, r, got); }
        }
        CHECK(close && modulation_deviatn(47, CC1101_XOSC_KHZ) == 0x47, "M15 DEVIATN : 47,6 kHz s'ecrit 0x47 (defaut de la fiche), chaque deviation a 10 %% pres");
        CHECK(modulation_of("2-FSK") == MOD_2FSK && modulation_of("FSK") == -1 && modulation_has_deviation(MOD_GFSK) && !modulation_has_deviation(MOD_OOK),
              "M16 noms et deviation");
    }

    printf("Encodeur a code fixe (CAME TOP-432) :\n");
    {
        const catalog_protocol_t *fc = catalog_protocol(CAT_ENC_FIXED_CODE);
        const fixed_code_frame_t *f = fc ? &fc->frame : NULL;
        CHECK(f && f->te_us && f->bits && fixed_code_frame_ok(f) && fc->press_frames && fc->press_gap_us && fc->modulation == MOD_OOK,
              "F1 la forme de trame, les trames par appui et l'OOK sont lus dans le protocole");
        /* chaque code se construit et se relit : la trame emise est celle que le decodeur reconnait */
        bool round = f != NULL;
        const uint32_t codes = f ? 1u << f->bits : 0;
        for (uint32_t code = 0; round && code < codes; code++) {
            uint8_t lv[2 * (1 + FIXED_CODE_BITS_MAX)]; uint32_t us[2 * (1 + FIXED_CODE_BITS_MAX)], back = 0;
            const int n = fixed_code_build(f, code, lv, us, (int)(sizeof lv / sizeof lv[0]));
            round = n > 0 && fixed_code_decode(f, lv, us, n, &back) == 0 && back == code;
            if (!round) printf("       code 0x%lX relu 0x%lX\n", (unsigned long)code, (unsigned long)back);
        }
        CHECK(round, "F2 les 4096 codes se construisent et se relisent a l'identique");
        /* Trois captures REELLES de la telecommande de Pascal (radio 433 de la Super, 31/10/2026, builds test104, 105
         * et 107 ; ~/Documents/isno-brouillons/pascal-came-captures.md) : front montant retarde d'environ 120 us, meme
         * code a chaque fois. Le rejeu brut de test107 a ouvert son portail. La quatrieme (test103) est du bruit. */
        #define PASCAL_CODE 0x926u
        static const int16_t CAPTURES[][25] = {
            { 439,-727,211,-460,568,-381,553,-760,212,-452,561,-437,568,-715,280,-386,574,-440,565,-675,264,-788,161,-504,492 },
            { 415,-694,253,-388,653,-378,568,-731,271,-397,603,-387,570,-722,274,-379,606,-385,616,-677,265,-736,270,-396,608 },
            { 379,-752,201,-459,530,-429,541,-777,194,-461,552,-441,527,-765,229,-476,509,-449,540,-768,210,-776,194,-471,522 },
        };
        static const int16_t NOISE[] = { 420,-587,393,-877,109,-598,210,-101,51,-639,55,-1211,109,-542,463,-481,498,-822,164,-800,206,-442,548 };
        bool pascal = f != NULL;
        for (size_t c = 0; pascal && c < sizeof CAPTURES / sizeof CAPTURES[0]; c++) {
            uint8_t lv[25]; uint32_t us[25], code = 0;
            for (int i = 0; i < 25; i++) { lv[i] = CAPTURES[c][i] > 0; us[i] = (uint32_t)(CAPTURES[c][i] > 0 ? CAPTURES[c][i] : -CAPTURES[c][i]); }
            pascal = fixed_code_decode(f, lv, us, 25, &code) == 0 && code == PASCAL_CODE;
            if (!pascal) printf("       capture %u : 0x%lX\n", (unsigned)c, (unsigned long)code);
        }
        CHECK(pascal, "F3 les trois captures de Pascal donnent le meme code, 0x926");
        {
            const int n = (int)(sizeof NOISE / sizeof NOISE[0]);
            uint8_t lv[sizeof NOISE / sizeof NOISE[0]]; uint32_t us[sizeof NOISE / sizeof NOISE[0]], code = 0;
            for (int i = 0; i < n; i++) { lv[i] = NOISE[i] > 0; us[i] = (uint32_t)(NOISE[i] > 0 ? NOISE[i] : -NOISE[i]); }
            CHECK(f && fixed_code_decode(f, lv, us, n, &code) == -1, "F4 une capture bruitee (test103) n'est pas lue comme un code");
        }
        {   /* deux trames separees par le silence d'un appui : la premiere est lue ; une trame tronquee ne l'est pas */
            uint8_t lv[128]; uint32_t us[128], code = 0;
            int n = f ? fixed_code_build(f, PASCAL_CODE, lv, us, 64) : 0;
            CHECK(n > 4 && fixed_code_decode(f, lv, us, n - 4, &code) == -1, "F5 une trame tronquee n'est pas lue");
            if (n > 0 && fc) { us[n - 1] = fc->press_gap_us; n += fixed_code_build(f, PASCAL_CODE ^ 1u, lv + n, us + n, 64); }
            CHECK(n > 0 && fixed_code_decode(f, lv, us, n, &code) == 0 && code == PASCAL_CODE, "F6 deux trames : la premiere est lue");
        }
        {   /* une trame d'une autre longueur (un bit de plus) n'est pas lue comme celle-ci ; une impulsion hors plage non plus */
            uint8_t lv[128]; uint32_t us[128], code = 0;
            int n = f ? fixed_code_build(f, PASCAL_CODE, lv, us, 64) : 0;
            const int base = n;
            if (n > 0) { lv[n] = 1; us[n] = (uint32_t)f->one.high * f->te_us; n++; }
            CHECK(n > 0 && fixed_code_decode(f, lv, us, n, &code) == -1, "F15 une trame d'un bit de trop n'est pas lue");
            n = base;
            if (n > 2) us[2] = (uint32_t)(f->zero.high > f->one.high ? f->zero.high : f->one.high) * f->te_us * 2;
            CHECK(n > 2 && fixed_code_decode(f, lv, us, n, &code) == -1, "F16 une impulsion deux fois plus longue que la plus longue n'est pas lue");
        }
        refused("{\"protocols\":{\"x\":{\"encoder\":\"fixed-code\",\"modulation\":\"OOK\",\"press\":{\"frames\":8,\"gap_us\":11500}}}}",
                "frame exige", "F7 encodeur a code fixe sans forme de trame");
        refused("{\"protocols\":{\"x\":{\"encoder\":\"fixed-code\",\"modulation\":\"OOK\",\"press\":{\"frames\":8,\"gap_us\":11500},"
                "\"frame\":{\"te_us\":320,\"bits\":12,\"zero\":[1,1],\"one\":[1,2],\"order\":\"msb\"}}}}",
                "meme impulsion haute", "F8 un 0 et un 1 qui ne different que par le creux : indecodables, refuses");
        refused("{\"protocols\":{\"x\":{\"encoder\":\"fixed-code\",\"modulation\":\"OOK\",\"press\":{\"frames\":8,\"gap_us\":11500},"
                "\"frame\":{\"te_us\":320,\"bits\":12,\"zero\":[9,1],\"one\":[1,2],\"order\":\"msb\"}}}}",
                "cellule", "F9 une cellule plus longue que 8 TE");
        refused("{\"protocols\":{\"x\":{\"encoder\":\"fixed-code\",\"modulation\":\"OOK\",\"press\":{\"frames\":8,\"gap_us\":11500},"
                "\"frame\":{\"te_us\":320,\"bits\":33,\"zero\":[2,1],\"one\":[1,2],\"order\":\"msb\"}}}}",
                "te_us ou bits", "F10 plus de bits que le code n'en tient");
        refused("{\"protocols\":{\"x\":{\"encoder\":\"fixed-code\",\"modulation\":\"OOK\",\"press\":{\"frames\":8}}}}",
                "press.gap_us exige", "F11 code fixe sans silence entre trames");
        CHECK(catalog_load(real, err, sizeof err) == 0, "F12 relu entier");
        CHECK(catalog_encoder_captures(CAT_ENC_FIXED_CODE) && catalog_encoder_captures(CAT_ENC_RAW_REPLAY) && !catalog_encoder_captures(CAT_ENC_KEELOQ),
              "F13 code fixe et rejeu emettent depuis une capture, pas KeeLoq");
        CHECK(catalog_load_user("[{\"id\":\"mon-portail\",\"inherits\":\"came-top432-copy\",\"name\":\"n\",\"types\":[\"" SHUTTER_KEY "\"]}]", true, err, sizeof err) == 0,
              "F14 un profil a code fixe peut servir un volet (boutons libres, captures)");
        catalog_load_user("[]", true, err, sizeof err);
    }

    printf("Boutons du profil (docs/PROFILES.md, section 5.1) :\n");
    {
        CHECK(catalog_load(real, err, sizeof err) == 0, "B0 relu entier");
        const catalog_type_t *rt = catalog_type(REMOTE_KEY);
        CHECK(rt && rt->component == CAT_COMPONENT_BUTTON && !rt->device_class[0] && !rt->positional && rt->pad.count == 0 && rt->required == 0
              && !strcmp(catalog_component_name(CAT_COMPONENT_BUTTON), BUTTON_COMPONENT),
              "B1 le type telecommande : famille button, sans classe ni position, sans bouton par defaut ni commande exigee");
        const catalog_profile_t *rc = catalog_profile(REMOTE_PROFILE);
        const catalog_button_t *b0 = rc ? catalog_pad_button(&rc->pad, 0) : NULL;
        CHECK(rc && rc->own_buttons && rc->pad.count == 4 && b0 && b0->command == CATALOG_BTN_PULSE && b0->label[0]
              && !strcmp(catalog_button_capture(b0), b0->id) && catalog_pad_find(&rc->pad, "d") == 3,
              "B2 une telecommande de base declare ses boutons pulse, chacun range sa trame sous son id");
        const catalog_profile_t *came = catalog_profile(REPLAY_PROFILE);
        const catalog_type_t *gt2 = catalog_type(GATE_KEY);
        CHECK(came && gt2 && !came->own_buttons && came->pad.count == gt2->pad.count && came->pad.first == gt2->pad.first,
              "B3 un profil qui ne declare pas de boutons prend ceux de son type");
        /* Dix boutons, derives de la base : ce que la #134 demande */
        char doc[2048];
        int w = snprintf(doc, sizeof doc, "[{\"id\":\"ma-telecommande\",\"inherits\":\"" REMOTE_PROFILE "\",\"name\":\"n\",\"buttons\":[");
        for (int i = 0; i < 10; i++)
            w += snprintf(doc + w, sizeof doc - w, "%s{\"id\":\"b%d\",\"command\":\"pulse\",\"label\":\"Bouton %d\",\"position\":{\"row\":%d,\"col\":%d}}",
                          i ? "," : "", i, i + 1, i / 2, i % 2);
        snprintf(doc + w, sizeof doc - w, "]}]");
        CHECK(catalog_load_user(doc, true, err, sizeof err) == 0, "B4 un profil derive declare dix boutons");
        const catalog_profile_t *mine = catalog_profile("ma-telecommande");
        CHECK(mine && mine->own_buttons && mine->pad.count == 10 && catalog_pad_find(&mine->pad, "b9") == 9
              && !strcmp(catalog_pad_button(&mine->pad, 9)->label, "Bouton 10"), "B5 ses dix boutons, leurs ids et leurs libelles");
        CHECK(catalog_load_user(doc, true, err, sizeof err) == 0 && catalog_load_user(doc, true, err, sizeof err) == 0
              && catalog_profile("ma-telecommande")->pad.count == 10, "B6 recharger la couche rend ses boutons a la reserve (pas de fuite)");
        /* Un enfant qui ne declare rien herite les boutons de sa base */
        CHECK(catalog_load_user("[{\"id\":\"base-t\",\"inherits\":\"" REMOTE_PROFILE "\",\"name\":\"n\",\"buttons\":[{\"id\":\"x\",\"command\":\"pulse\",\"label\":\"X\",\"position\":{\"row\":0,\"col\":0}}]},"
                                "{\"id\":\"enfant-t\",\"inherits\":\"base-t\",\"name\":\"n2\"}]", true, err, sizeof err) == 0
              && catalog_profile("enfant-t")->own_buttons && catalog_profile("enfant-t")->pad.count == 1, "B7 un derive herite les boutons de sa base");
        #define USER_BTN(extra) "[{\"id\":\"t\",\"inherits\":\"" REMOTE_PROFILE "\",\"name\":\"n\",\"buttons\":[" extra "]}]"
        #define PRESS(id, label) "{\"id\":\"" id "\",\"command\":\"pulse\",\"label\":\"" label "\",\"position\":{\"row\":0,\"col\":0}}"
        user_refused(USER_BTN("{\"id\":\"a\",\"command\":\"pulse\",\"position\":{\"row\":0,\"col\":0}}"), "libelle", "B8 un bouton pulse sans libelle");
        user_refused(USER_BTN(PRESS("a", "A") "," PRESS("a", "B")), "bouton en double", "B9 deux boutons du meme id");
        user_refused(USER_BTN(PRESS(CATALOG_REPLAY_KEY_FREQ, "F")), "reserve", "B10 un bouton qui prendrait la cle de la porteuse");
        user_refused(USER_BTN(PRESS("Aa", "A")), "hors [a-z]", "B11 un id hors du motif");
        user_refused(USER_BTN("{\"id\":\"a\",\"command\":\"pulse\",\"label\":\"A\",\"capture\":\"up\",\"position\":{\"row\":0,\"col\":0}}"),
                     "capture", "B12 un bouton de profil ne choisit pas sa cle de capture");
        user_refused(USER_BTN("{\"id\":\"a\",\"command\":\"up\",\"position\":{\"row\":0,\"col\":0}}"), "famille button", "B13 la famille button n'a que des boutons pulse");
        user_refused(USER_BTN(PRESS("a", "0123456789012345678901234")), "libelle de bouton trop long", "B14 un libelle plus long que le lecteur");
        user_refused(USER_BTN(PRESS("a", "A\\tB")), "caractere de controle", "B14b un libelle avec un caractere de controle");
        {
            char many[2048];
            int k = snprintf(many, sizeof many, "[{\"id\":\"t\",\"inherits\":\"" REMOTE_PROFILE "\",\"name\":\"n\",\"buttons\":[");
            for (int i = 0; i <= CATALOG_BUTTONS_MAX; i++) k += snprintf(many + k, sizeof many - k, "%s" PRESS("b%d", "B"), i ? "," : "", i);
            snprintf(many + k, sizeof many - k, "]}]");
            user_refused(many, "plus de boutons", "B15 plus de boutons qu'un pave n'en prend");
        }
        user_refused("[{\"id\":\"t\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"buttons\":["
                     "{\"id\":\"up\",\"command\":\"up\",\"position\":{\"row\":0,\"col\":0}},{\"id\":\"stop\",\"command\":\"stop\",\"position\":{\"row\":1,\"col\":0}},"
                     "{\"id\":\"down\",\"command\":\"down\",\"position\":{\"row\":2,\"col\":0}}," PRESS("a", "A") "]}]",
                     "ne s'emet pas", "B16 un protocole a codes n'a pas de bouton pulse");
        user_refused("[{\"id\":\"t\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"buttons\":["
                     "{\"id\":\"up\",\"command\":\"up\",\"position\":{\"row\":0,\"col\":0}},{\"id\":\"stop\",\"command\":\"stop\",\"position\":{\"row\":1,\"col\":0}}]}]",
                     "une commande du type", "B17 un volet dont le pave ne porte pas la descente");
        CHECK(catalog_load_user("[{\"id\":\"t\",\"inherits\":\"" PROFALUX_ENROL_PROFILE "\",\"name\":\"n\",\"buttons\":["
                                "{\"id\":\"down\",\"command\":\"down\",\"label\":\"Fermer\",\"position\":{\"row\":0,\"col\":0}},"
                                "{\"id\":\"up\",\"command\":\"up\",\"label\":\"Ouvrir\",\"position\":{\"row\":0,\"col\":1}},"
                                "{\"id\":\"stop\",\"command\":\"stop\",\"position\":{\"row\":0,\"col\":2}}]}]", true, err, sizeof err) == 0,
              "B18 un protocole a codes : le profil choisit l'ordre et les libelles de ses commandes");
        CHECK(catalog_load_user("[{\"id\":\"t\",\"inherits\":\"" REPLAY_PROFILE "\",\"name\":\"n\",\"buttons\":["
                                "{\"id\":\"main\",\"command\":\"step\",\"cycle\":[\"up\",\"stop\",\"down\",\"stop\"],\"press_gap_ms\":3000,\"position\":{\"row\":0,\"col\":0}},"
                                PRESS("pieton", "Portillon") "]}]", true, err, sizeof err) == 0
              && catalog_pad_find(&catalog_profile("t")->pad, "pieton") == 1,
              "B19 un portail avec un bouton de portillon en plus (pulse)");
        catalog_load_user("[]", true, err, sizeof err);
        refused("{\"protocols\":{},\"types\":{\"a\":{\"entity\":{\"component\":\"" BUTTON_COMPONENT "\",\"device_class\":\"gate\"}}}}",
                "la famille button n'en a pas", "B20 une classe sur la famille button");
        refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"commands\":{\"up\":{},\"stop\":{},\"down\":{}},\"buttons\":[{\"id\":\"up\",\"command\":\"up\",\"position\":{\"row\":0,\"col\":0}}]}}}",
                "une commande du type", "B21 un type dont les boutons ne portent pas ce qu'il exige");
        refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"buttons\":[{\"id\":\"up\",\"command\":\"up\",\"position\":{\"row\":0,\"col\":0}},{\"id\":\"haut\",\"command\":\"up\",\"position\":{\"row\":0,\"col\":1}}]}}}",
                "deux boutons pour la meme commande", "B22 deux boutons pour une commande");
        refused("{\"protocols\":{},\"types\":{\"a\":{" ENT ",\"buttons\":[{\"id\":\"up\",\"command\":\"up\",\"position\":{\"row\":0,\"col\":0}},{\"id\":\"x\",\"command\":\"down\",\"capture\":\"up\",\"position\":{\"row\":0,\"col\":1}}]}}}",
                "meme cle", "B23 deux boutons qui rangeraient leur trame sous la meme cle");
        CHECK(catalog_load(real, err, sizeof err) == 0, "B24 relu entier apres les refus");
        user_refused(USER_BTN("{\"id\":\"a\",\"command\":\"pulse\",\"label\":\"A\"}"), "position", "B25 un bouton sans place sur la grille");
        user_refused(USER_BTN("{\"id\":\"a\",\"command\":\"pulse\",\"label\":\"A\",\"position\":{\"row\":-1,\"col\":0}}"), "position", "B25b une place hors de la grille");
        user_refused("[{\"id\":\"t\",\"inherits\":\"" REPLAY_PROFILE "\",\"name\":\"n\",\"types\":[\"telecommande\"]}]",
                     "aucun bouton", "B27 une telecommande sans bouton (type sans pave par defaut)");
        {
            /* un pas a pas ET un bouton Ouvrir a part : le pas a pas garde sa propre trame (catalog_pad_step_button) */
            CHECK(catalog_load_user("[{\"id\":\"t\",\"inherits\":\"" REPLAY_PROFILE "\",\"name\":\"n\",\"buttons\":["
                                    "{\"id\":\"ouvrir\",\"command\":\"up\",\"position\":{\"row\":0,\"col\":1}},"
                                    "{\"id\":\"main\",\"command\":\"step\",\"cycle\":[\"up\",\"stop\",\"down\",\"stop\"],\"press_gap_ms\":3000,\"position\":{\"row\":0,\"col\":0}}]}]",
                                    true, err, sizeof err) == 0, "B26 un portail avec un pas a pas et un bouton Ouvrir");
            const catalog_profile_t *t = catalog_profile("t");
            const catalog_button_t *sb = t ? catalog_pad_step_button(&t->pad) : NULL;
            CHECK(sb && !strcmp(sb->id, "main") && !strcmp(catalog_button_capture(sb), "main"),
                  "B26b le pas a pas emet SA trame (main), pas celle du bouton Ouvrir");
            catalog_load_user("[]", true, err, sizeof err);
        }
    }

    free(real);
    printf(s_fail ? "ECHEC\n" : "OK\n");
    return s_fail;
}
