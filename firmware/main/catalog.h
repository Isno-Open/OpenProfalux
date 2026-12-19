/* Le catalogue d'OpenProfalux (web/profiles.json, modele de docs/PROFILES.md), lu au demarrage.
 *
 * Le firmware n'ecrit plus en dur les donnees d'un protocole : codes des commandes, trames par
 * appui, salves de l'enrolement, modeles reconnus. Il les lit ici. Le codage sur l'air (preambule,
 * bits, chiffrement, timings d'une norme) reste dans chaque encodeur : c'est du code.
 *
 * Unite PURE : catalog_load() prend le texte, sans flash ni NVS. main.c lui donne le fichier
 * embarque ; le banc firmware/test/catalog lui donne le vrai profiles.json. Si la lecture echoue,
 * catalog_code() et catalog_protocol() ne rendent rien, et les emetteurs refusent d'emettre : pas
 * de valeur de secours, qui serait une constante en dur de plus. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "modulation.h"
#include "fixed_code.h"

/* Commandes d'un appareil (catalogue « commands »). */
typedef enum { CAT_CMD_UP, CAT_CMD_STOP, CAT_CMD_DOWN, CAT_CMD_PROG, CAT_CMD_COUNT } catalog_cmd_t;
/* Encodeurs de ce firmware (catalogue « encoder ») : un protocole au plus par encodeur, tant que la
 * fiche d'un appareil ne designe pas son profil (#134, etape 3). */
typedef enum { CAT_ENC_KEELOQ, CAT_ENC_SOMFY_RTS, CAT_ENC_RAW_REPLAY, CAT_ENC_FIXED_CODE, CAT_ENC_COUNT } catalog_encoder_t;
/* Aucun encodeur : une fiche qui n'a rien a emettre, ou d'un protocole que ce firmware ne connait pas.
 * Aucun profil ne le porte. */
#define CAT_ENC_NONE CAT_ENC_COUNT

#define CATALOG_NO_CODE      (-1)
#define CATALOG_MODELS_MAX   16
#define CATALOG_NAME_MAX     48
#define CATALOG_ID_MAX       32
#define CATALOG_BAND_MAX     8    /* l'etiquette d'une bande radio (radio.band, boards/<carte>.json) */
#define CATALOG_ERR_MAX      96
#define CATALOG_TYPES_MAX    8
#define CATALOG_PROFILES_MAX 24
#define CATALOG_NO_LEGACY    (-1)
/* Le numero legacy du volet (TYPE_VOLET des versions publiees) : le type d'une fiche qui n'en dit rien, et le seul
 * qu'une horaire vise (shutters_target_kind ; le plugin cloud le relit, cloud-plugin/scripts/gen-sched.ts). */
#define CATALOG_LEGACY_SHUTTER 0
#define CATALOG_NO_SLOT      (-1)
#define CATALOG_CYCLE_MAX    4      /* plus long cycle pas a pas declarable (ouvre, stop, ferme, stop) */
#define CATALOG_PRESS_GAP_MAX_MS 60000   /* plus long delai entre deux appuis d'un bouton pas a pas */
/* Bornes des parametres d'un protocole (read_protocol). Le generateur de l'interface les relit et refuse un catalogue
 * qui les depasse : au-dela, le lecteur vide le catalogue entier au demarrage, et plus aucun appareil n'emet. */
/* Types d'un profil : la fiche d'un appareil n'en retient qu'un, le premier. Un profil qui en declarerait davantage
 * laisserait croire qu'il sert aussi les suivants : le lecteur le refuse, et le generateur avant lui. */
#define CATALOG_PROFILE_TYPES_MAX 1
#define CATALOG_CODE_MAX         15        /* code d'une commande ou de la trame d'enrolement (4 bits) */
#define CATALOG_FRAMES_MAX       255       /* trames par appui, trames par salve, salves d'enrolement (un octet) */
#define CATALOG_FRAME_GAP_MAX_US 1000000   /* plus long ecart entre deux trames d'un appui */
#define CATALOG_BURST_GAP_MAX_MS 60000     /* plus long ecart entre deux salves d'enrolement */
/* Encodeurs sans ecart entre trames qui leur soit propre : leur protocole doit declarer press.gap_us. Le rejeu brut
 * rejoue une capture, il n'a pas de norme qui fixe ce silence. Le lecteur refuse un tel protocole sans ecart, et le
 * generateur avant lui (sinon chaque emission de ce protocole serait refusee). */
#define CATALOG_GAP_REQUIRED_ENCODERS "raw-replay", "fixed-code"
/* Encodeurs qui laissent le PROFIL choisir sa modulation (radio.modulation, et radio.deviation_khz en FSK) : le rejeu
 * rejoue ce qu'il a capte, dans la modulation ou il l'a capte. Les autres sont natifs : leur protocole declare la
 * modulation que l'encodeur emet, et un profil ne la porte pas. Le lecteur et le generateur appliquent la meme regle. */
#define CATALOG_PROFILE_MODULATION_ENCODERS "raw-replay"
/* Encodeurs qui emettent depuis une CAPTURE de la telecommande (methode copie, boutons libres) : le rejeu brut la
 * rejoue telle quelle, le code fixe la decode et reemet une trame propre. Un appareil copie peut passer de l'un a
 * l'autre en changeant de profil : sa capture sert aux deux. */
#define CATALOG_CAPTURE_ENCODERS "raw-replay", "fixed-code"
/* Encodeurs dont le protocole declare la forme de sa trame (protocols.<p>.frame, fixed_code.h). */
#define CATALOG_FRAME_ENCODERS "fixed-code"

/* Ce qu'un profil DERIVE (ecrit sur le boitier, ou propose dans profiles/<id>.json) peut porter : catalog_load_user les
 * lit, et refuse tout autre champ. Le generateur de l'interface relit ces listes ici, leur seule definition, pour
 * controler les profils proposes avec les memes regles. */
#define CATALOG_DERIVED_KEYS       "id", "inherits", "name", "description", "brand", "types", "radio", "tx", "instructions", "buttons", "test", "note"
#define CATALOG_DERIVED_RADIO_KEYS "freq_khz", "modulation", "deviation_khz"
#define CATALOG_DERIVED_TX_KEYS    "te_us", "repeat_bit", "rmt", "frame_bits"

/* L'entite Home Assistant d'un type (types[].entity). La FAMILLE (component) est du code : le firmware sait
 * annoncer celles-ci, et seulement celles-ci. La CLASSE (device_class) est une donnee : un type nouveau d'une
 * famille connue (porte de garage, store) se declare sans firmware. Les deux listes sont celles de Home
 * Assistant ; le schema de profiles.json les enumere a l'identique, le generateur refuse toute divergence. */
typedef enum { CAT_COMPONENT_COVER, CAT_COMPONENT_BUTTON, CAT_COMPONENT_COUNT } catalog_component_t;
#define CATALOG_COMPONENTS "cover", "button"
#define CATALOG_COVER_CLASSES "awning", "blind", "curtain", "damper", "door", "garage", "gate", "shade", "shutter", "window"
#define CATALOG_CLASS_MAX 16            /* plus longue classe, zero final compris */
/* Un type de la famille « button » n'a pas d'entite a lui : chacun de ses boutons s'annonce comme une entite button de
 * Home Assistant. Il n'a ni classe, ni position, ni commande de mouvement ; seulement des boutons « pulse ». */

/* ── Les boutons (docs/PROFILES.md, section 5.1 ; issue #134, section 4) ──
 * Le TYPE declare des boutons par defaut ; le PROFIL peut declarer les siens (buttons), qui remplacent ceux du type.
 * Un protocole a boutons imposes (codes) n'emet que ses commandes : le profil y choisit lesquelles montrer et ou. Un
 * protocole a boutons libres (capture) laisse le profil declarer les boutons de la telecommande d'origine, chacun
 * rempli par sa capture. */
#define CATALOG_BUTTONS_MAX    12   /* boutons d'un pave (type ou profil) */
#define CATALOG_BUTTON_POOL    64   /* boutons de tout le catalogue, types et profils, livres et de l'utilisateur */
#define CATALOG_BUTTON_ID_MAX  16   /* identifiant d'un bouton, et cle de sa capture, zero final compris */
#define CATALOG_BUTTON_LABEL_MAX 24 /* libelle d'un bouton pulse (le nom de son entite Home Assistant), zero final compris */
/* Ce que fait un bouton, en plus des commandes (catalog_cmd_t) : parcourir un cycle (pas a pas), ou un appui sans etat
 * (« pulse », entite button de Home Assistant). */
#define CATALOG_BTN_STEP  ((int8_t)CAT_CMD_COUNT)
#define CATALOG_BTN_PULSE ((int8_t)(CAT_CMD_COUNT + 1))
/* Leur nom dans profiles.json, et sur /api/shutter pour l'appui (shutters.h, CMD_PULSE) : une seule declaration. */
#define CATALOG_BUTTON_STEP_NAME  "step"
#define CATALOG_BUTTON_PULSE_NAME "pulse"
/* Cles du document d'une capture de rejeu qui ne sont pas des boutons (cfg_model.h, REPLAY_KEY_*) : la porteuse, la
 * modulation, la deviation. Un bouton ne peut pas porter ces noms, sa capture les ecraserait. Leur seule definition. */
#define CATALOG_REPLAY_KEY_FREQ      "f"
#define CATALOG_REPLAY_KEY_MOD       "m"
#define CATALOG_REPLAY_KEY_DEVIATION "dv"
#define CATALOG_REPLAY_KEYS CATALOG_REPLAY_KEY_FREQ, CATALOG_REPLAY_KEY_MOD, CATALOG_REPLAY_KEY_DEVIATION

typedef struct {
    bool     present;
    int8_t   code[CAT_CMD_COUNT];   /* code de chaque commande ; CATALOG_NO_CODE si le protocole ne l'a pas */
    uint8_t  press_frames;          /* trames emises pour un appui */
    uint32_t press_gap_us;          /* silence entre deux trames ; 0 = celui de l'encodeur */
    bool     profile_modulation;    /* le profil choisit sa modulation (copie) ; sinon modulation l'impose */
    fixed_code_frame_t frame;       /* la forme de sa trame (encodeur a code fixe) ; te_us 0 sinon */
    modulation_t modulation;        /* celle qu'emet l'encodeur natif */
    struct {
        int8_t   code;              /* code de la trame d'enrolement (KeeLoq) ; CATALOG_NO_CODE sinon */
        int8_t   command;           /* commande d'enrolement (Somfy PROG) ; -1 sinon */
        uint8_t  frames_per_burst;
        uint8_t  bursts;
        uint16_t burst_gap_ms;
    } enrol;
} catalog_protocol_t;

typedef struct {
    char name[CATALOG_NAME_MAX];    /* modele de telecommande que l'etape identify reconnait */
    char profile[CATALOG_ID_MAX];   /* le profil qui le reconnait */
} catalog_model_t;

/* Le cycle d'un bouton pas a pas (types[].buttons[].cycle) : ce que fait chaque appui, dans l'ordre, et le delai
 * entre deux appuis enchaines. len 0 : le type n'a pas de bouton pas a pas. up = ouvre, down = ferme. */
typedef struct {
    uint8_t  len;
    int8_t   act[CATALOG_CYCLE_MAX];   /* catalog_cmd_t */
    uint16_t press_gap_ms;
} catalog_cycle_t;

/* Un bouton. */
typedef struct {
    char   id[CATALOG_BUTTON_ID_MAX];       /* stable : l'interface, Home Assistant et le cloud le designent par lui */
    char   label[CATALOG_BUTTON_LABEL_MAX]; /* son libelle ; exige pour un bouton pulse, vide sinon permis */
    int8_t command;                         /* catalog_cmd_t, CATALOG_BTN_STEP ou CATALOG_BTN_PULSE */
    /* La cle de sa trame dans la capture d'un appareil copie : son id, sauf pour un bouton par defaut d'un type qui en
     * declare une autre (« capture », une commande : le bouton du portail range la sienne sous « up »). -1 : son id. */
    int8_t capture_cmd;
} catalog_button_t;

/* Le pave d'un type ou d'un profil : ses boutons (count places a partir de first dans la reserve du catalogue). */
typedef struct {
    uint8_t first, count;
    /* Pour chaque commande, l'indice (dans le pave) du bouton qui la porte : le sien, ou le bouton pas a pas dont le
     * cycle la contient. CATALOG_NO_SLOT : aucun bouton ne la porte, et l'appareil la refuse (docs/PROFILES.md,
     * section 7). */
    int8_t slot[CAT_CMD_COUNT];
    catalog_cycle_t step;           /* son bouton pas a pas, s'il en a un */
} catalog_pad_t;

/* Un type d'appareil (catalogue « types »). */
typedef struct {
    char key[CATALOG_ID_MAX];       /* la cle, ecrite dans la fiche (« volet », « portail ») */
    int  legacy;                    /* mode legacy : numero des fiches v0.2.16, CATALOG_NO_LEGACY sinon */
    bool positional;
    /* Les commandes qu'il exige (commands), un bit par catalog_cmd_t : tout pave de ce type doit les porter, sinon Home
     * Assistant proposerait un ordre que l'appareil refuse. Aucune pour la famille button. */
    uint8_t required;
    catalog_pad_t pad;              /* ses boutons par defaut */
    catalog_component_t component;  /* son entite Home Assistant : la famille... */
    char device_class[CATALOG_CLASS_MAX];   /* ...et la classe (vide pour la famille button) */
} catalog_type_t;

/* Un profil RESOLU (heritage applique) : ce qu'une fiche herite quand elle laisse un reglage a 0. */
typedef struct {
    char              id[CATALOG_ID_MAX];
    char              brand[CATALOG_NAME_MAX];   /* vide si le profil n'a pas de marque */
    char              type[CATALOG_ID_MAX];      /* son premier type */
    catalog_encoder_t encoder;                   /* celui de son protocole */
    bool              enrol;                     /* add = enrol (sinon copy) */
    char              band[CATALOG_BAND_MAX];    /* la radio de la carte qu'il vise (radio.band, « 433 », « 868 ») */
    uint32_t          freq_khz;
    modem_t           modem;                     /* modulation : celle du protocole natif, ou celle du profil (copie) */
    bool              has_modulation;            /* copie : le profil (ou sa base) l'a declaree */
    uint16_t          te_us;                     /* 0 = le profil n'en dit rien */
    int8_t            repeat_bit, rmt;           /* -1 = le profil n'en dit rien */
    uint8_t           frame_bits;                /* 0 = le profil n'en dit rien */
    bool              user;                      /* ecrit par l'utilisateur (catalog_load_user), pas livre */
    bool              own_buttons;               /* il (ou sa base) declare ses boutons ; sinon ceux de son type */
    catalog_pad_t     pad;                       /* ses boutons : les siens, ou ceux de son type */
} catalog_profile_t;

/* Lit le catalogue. 0 si tout est lu ; -1 sinon, avec la raison dans err (et le catalogue vide). */
int catalog_load(const char *json, char *err, size_t errlen);
/* Les profils de l'utilisateur, une liste JSON de profils DERIVES, chargee APRES catalog_load et a la place de la
 * precedente (docs/PROFILES.md, section 5). Chacun herite d'un profil existant (livre, ou utilisateur qui le precede)
 * et ne change que son nom, sa description, sa marque, son type, sa porteuse, ses reglages d'emission, ses textes et
 * son statut de test ; tout autre champ est refuse. La bande de la carte n'est pas controlee ici (unite pure) :
 * l'appelant la controle. strict : le premier refus annule toute la couche (enregistrement), et rend -1 ; sinon
 * chaque profil refuse est saute (demarrage : une mise a jour a pu retirer sa base) et le nombre de refus est rendu.
 * err : la premiere raison. */
int catalog_load_user(const char *json, bool strict, char *err, size_t errlen);
/* Comme catalog_load_user sans strict, mais err dit la raison du profil focus s'il est refuse (la premiere sinon). Sert a
 * enregistrer une liste qui garde des profils deja refuses (base retiree du firmware) sans les compter contre focus. */
int catalog_load_user_focus(const char *json, const char *focus, char *err, size_t errlen);
/* Nombre de profils livres : ceux d'indice superieur sont ceux de l'utilisateur. */
int catalog_builtin_count(void);
/* Vrai si l'encodeur emet depuis une capture (CATALOG_CAPTURE_ENCODERS). */
bool catalog_encoder_captures(catalog_encoder_t enc);
/* Le protocole d'un encodeur, NULL si le catalogue n'est pas lu ou ne le declare pas. */
const catalog_protocol_t *catalog_protocol(catalog_encoder_t enc);
/* Le bouton pas a pas d'un pave, NULL s'il n'en a pas. */
const catalog_button_t *catalog_pad_step_button(const catalog_pad_t *pad);
/* Code d'une commande pour un encodeur, CATALOG_NO_CODE si aucun. */
int catalog_code(catalog_encoder_t enc, catalog_cmd_t cmd);
/* Commande d'un nom (« up », « stop »...), -1 si inconnu. */
int catalog_cmd_of(const char *name);
/* Nom d'une famille d'entites Home Assistant (« cover »), NULL hors borne : le composant de ses topics. */
const char *catalog_component_name(catalog_component_t c);
/* Nom d'une commande (« up »...), NULL hors borne. Cle de la trame captee dans un rejeu. */
const char *catalog_cmd_name(catalog_cmd_t cmd);
/* Modeles reconnus, dans l'ordre du catalogue. L'ordre est un CONTRAT : l'identite d'enrolement
 * garde en NVS le numero de son modele. On ajoute a la fin, on ne reordonne pas. */
int                    catalog_model_count(void);
const catalog_model_t *catalog_model(int i);   /* NULL hors borne */

/* Le bouton d'indice i d'un pave, NULL hors borne. */
const catalog_button_t *catalog_pad_button(const catalog_pad_t *pad, int i);
/* La cle de capture d'un bouton (catalog_button_t.capture_cmd), NULL pour NULL. */
const char *catalog_button_capture(const catalog_button_t *b);
/* L'indice du bouton d'un pave par son id, -1 s'il n'y est pas. */
int catalog_pad_find(const catalog_pad_t *pad, const char *id);
/* Vrai si une cle de capture est une des cles reservees du document de capture (CATALOG_REPLAY_KEYS). */
bool catalog_replay_key_reserved(const char *key);

/* Le type d'une cle, NULL si le catalogue ne le declare pas. */
const catalog_type_t *catalog_type(const char *key);
/* Cle de type bien formee : [a-z][a-z0-9-]*, le motif $defs/TypeKey de profiles.schema.json. Elle part
 * telle quelle dans les attributs publies (cover_attrs.c), qui refusent tout autre caractere. */
bool catalog_key_ok(const char *key);
/* Mode legacy : la cle du type d'un ancien numero, NULL si aucun type ne le porte. */
const char *catalog_type_of_legacy(int code);
/* Le profil d'un identifiant, NULL s'il n'existe pas. */
const catalog_profile_t *catalog_profile(const char *id);
/* Le profil d'indice i (livres d'abord, puis ceux de l'utilisateur), NULL hors borne. */
const catalog_profile_t *catalog_profile_at(int i);
/* Le profil d'une fiche ecrite avant les profils (v0.2.16), d'apres ce qu'elle dit d'elle-meme : son
 * encodeur, enrolee ou copiee, et sa marque. Parmi les profils de cet encodeur et de cette methode, le
 * premier de cette marque, sinon le premier tout court ; NULL s'il n'y en a aucun. Meme regle que
 * l'interface d'avant (profileOf : marque et mecanisme). */
const catalog_profile_t *catalog_profile_infer(catalog_encoder_t enc, bool enrol, const char *brand);
