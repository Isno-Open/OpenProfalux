#pragma once
/* Ce que montre l'ecran du mikroBUS, et quand il s'eteint : la partie PURE de l'ecran.
 *
 * Trois ecrans (display_screen_t), choisis par display_pick_screen :
 *  - RESEAU : l'etat du Wi-Fi, l'adresse a taper, le nom .local, le dernier ordre (texte seul).
 *    Tant que le boitier n'est pas sur le reseau de la maison, et quelques secondes apres un
 *    changement de reseau : c'est la qu'on lit l'adresse ;
 *  - RADIO EN DIRECT (par defaut) : une courbe de niveau recu (RSSI) par radio declaree, qui defile
 *    de droite a gauche, et la derniere trame recue ;
 *  - VOLET : le volet du dernier ordre, une fenetre dont les lames suivent sa position, le
 *    pourcentage, une fleche pendant le mouvement. Il prend la main a chaque ordre et la rend
 *    DISPLAY_SHUTTER_HOLD_MS apres la fin du mouvement.
 *
 * L'ecran (display.c) relit l'etat du boitier, le confie a display_scene_build, qui pose le texte
 * (grille de cellules) et le modele du dessin (echantillons des courbes, position du volet) ;
 * display_render_band en calcule les pixels, une bande de DISPLAY_CELL_H rangees a la fois, a
 * partir de ce modele (jamais l'image entiere : 18 Ko de plus en RAM pour un ecran de 96 x 96).
 * display_power dit si l'ecran est allume, attenue ou eteint. Rien ici ne touche au materiel : le
 * module se compile et s'eprouve sur le poste (firmware/test/display), comme les autres bancs du
 * depot.
 *
 * Le texte est en ASCII : la police (font5x7) n'a que les caracteres imprimables. Les lettres
 * accentuees d'un nom de volet sont ramenees a leur lettre de base (display_ascii). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* Une cellule de texte : 5 x 7 points de police, une colonne et une ligne d'espacement. */
#define DISPLAY_CELL_W      6
#define DISPLAY_CELL_H      8
/* Bornes des tableaux de la vue, pas la taille de l'ecran : elle vient de sa declaration
 * (DISPLAY_WIDTH, DISPLAY_HEIGHT, engendres depuis boards/mikrobus/<ecran>.json). */
#define DISPLAY_COLS_MAX    32
#define DISPLAY_ROWS_MAX    16
/* Lignes de texte qu'il faut a la mise en page ; un ecran plus petit est refuse (display_view_build). */
#define DISPLAY_ROWS_NEEDED 11

/* Marque d'un texte coupe : la police n'a pas de points de suspension (« … »). */
#define DISPLAY_ELLIPSIS    ".."

#define DISPLAY_NAME_LEN    24   /* = SH_ID_LEN (shutters.h), verifie par display.c */
#define DISPLAY_HOST_LEN    33   /* nom mDNS sans .local, = celui de wifi_bridge */
#define DISPLAY_IP_LEN      16   /* "255.255.255.255" et son zero */

/* Sans activite (ordre de volet, trame recue, changement de reseau), l'ecran s'attenue puis
 * s'eteint : un OLED qui montre le meme texte des heures y garde sa trace. */
#define DISPLAY_DIM_AFTER_MS   (60u * 1000u)        /* 1 min allume */
#define DISPLAY_OFF_AFTER_MS   (10u * 60u * 1000u)  /* puis attenue jusqu'a 10 min, puis eteint */

/* Duree pendant laquelle l'ecran du volet garde la main apres l'ordre, ou apres la fin du mouvement
 * s'il dure plus longtemps. Ensuite, retour a la radio en direct. */
#define DISPLAY_SHUTTER_HOLD_MS (10u * 1000u)
/* Duree pendant laquelle l'ecran du reseau reste apres un changement (adresse obtenue, reseau
 * perdu puis retrouve) : le temps de lire l'adresse, meme sur le reseau de la maison. */
#define DISPLAY_NET_HOLD_MS     (10u * 1000u)

/* Courbes de niveau recu. Une colonne de points = un echantillon ; le plus recent a droite. */
#define DISPLAY_TRACES_MAX     3      /* radios montrees au plus (bornes des tableaux) */
#define DISPLAY_TRACE_LEN_MAX  128    /* echantillons par courbe au plus : la largeur de l'ecran s'y tient */
#define DISPLAY_BAND_LEN       8      /* etiquette de bande : "868", "433" */
/* Echelle verticale des courbes, en dBm. Le CC1101 rend de -138 a -10 dBm ; dans une maison, le
 * bruit de fond se lit vers -100 et une telecommande proche monte au-dessus de -40. Ce qui sort de
 * l'echelle est ramene au bord. C'est un choix de lisibilite, pas un releve. */
#define DISPLAY_RSSI_FLOOR_DBM (-110)
#define DISPLAY_RSSI_CEIL_DBM  (-30)
/* Pas d'echantillon pour cette colonne : radio pas a l'ecoute (ecoute coupee, emission, autre
 * radio en service). Rien n'est dessine : un trou dit la verite, une valeur inventee non. */
#define DISPLAY_RSSI_NONE      INT8_MIN

/* Avant cette date (2024-01-01), l'horloge n'a pas ete mise a l'heure (SNTP) : l'heure d'un ordre ne
 * se dit pas, seulement son anciennete. */
#define DISPLAY_CLOCK_VALID_EPOCH 1704067200

typedef enum {
    DISPLAY_NET_SETUP = 0,     /* aucun reseau configure : point d'acces de configuration */
    DISPLAY_NET_SEARCHING,     /* reseau configure, pas encore d'adresse */
    DISPLAY_NET_CONNECTED,     /* adresse obtenue sur le reseau de la maison */
    DISPLAY_NET_FALLBACK,      /* reseau perdu : point d'acces de secours, le client cherche toujours */
} display_net_t;

typedef enum {
    DISPLAY_ACTION_NONE = 0,   /* pas un ordre de mouvement (ou ordre inconnu) : rien a montrer */
    DISPLAY_ACTION_OPEN,
    DISPLAY_ACTION_CLOSE,
    DISPLAY_ACTION_STOP,
    DISPLAY_ACTION_POSITION,   /* value = % de fermeture vise */
} display_action_t;

typedef enum {
    DISPLAY_POWER_ON = 0,
    DISPLAY_POWER_DIM,
    DISPLAY_POWER_OFF,
} display_power_t;

typedef enum {
    DISPLAY_SCREEN_NETWORK = 0,   /* etat du Wi-Fi et adresse (texte) */
    DISPLAY_SCREEN_RADIO,         /* courbes de niveau et derniere trame : l'ecran par defaut */
    DISPLAY_SCREEN_SHUTTER,       /* le volet du dernier ordre */
} display_screen_t;

/* Sens du mouvement d'un volet, tel que l'ecran le montre. */
typedef enum {
    DISPLAY_MOVE_STILL = 0,
    DISPLAY_MOVE_OPENING,
    DISPLAY_MOVE_CLOSING,
} display_move_t;

/* D'ou vient le mouvement que montre l'ecran du volet : une fleche a cote de la bande le dit. */
typedef enum {
    DISPLAY_ORIGIN_NONE = 0,
    DISPLAY_ORIGIN_TX,         /* emission : ordre envoye par la carte au volet (fleche sortante) */
    DISPLAY_ORIGIN_RX,         /* reception : telecommande associee captee (fleche entrante) */
} display_origin_t;

/* Protocole d'une trame recue, quand le firmware le reconnait. */
typedef enum {
    DISPLAY_PROTO_NONE = 0,
    DISPLAY_PROTO_KEELOQ,      /* trame HCS30x / KeeLoq de 66 bits */
    DISPLAY_PROTO_SOMFY_RTS,   /* trame Somfy RTS (radio 433) */
    DISPLAY_PROTO_CAME_TOP432, /* code fixe CAME TOP-432 (radio 433) */
} display_proto_t;

/* Couleur d'un texte ou d'un trait. La valeur RGB565 de chacune est dans display_view.c. */
typedef enum {
    DISPLAY_COLOR_VALUE = 0,   /* ce qu'on lit : adresse, nom, ordre */
    DISPLAY_COLOR_LABEL,       /* intitule, ou absence de valeur */
    DISPLAY_COLOR_OK,          /* reseau connecte, volet en mouvement, pourcentage */
    DISPLAY_COLOR_WARN,        /* reseau absent ou perdu */
    DISPLAY_COLOR_TRACE_0,     /* courbe de la radio de plus basse frequence (433 sur la Super) */
    DISPLAY_COLOR_TRACE_1,     /* radio suivante (868 sur la Super) */
    DISPLAY_COLOR_TRACE_2,
    DISPLAY_COLOR_RULE,        /* filets de separation, fond du pied de page */
    DISPLAY_COLOR_FRAME,       /* cadre de la fenetre */
    DISPLAY_COLOR_SLAT,        /* lame de volet */
    DISPLAY_COLOR_SLAT_GAP,    /* lisere d'un point entre deux lames */
    DISPLAY_COLOR_GLASS,       /* vitre : ciel, la partie de la fenetre que le volet ne couvre pas */
    DISPLAY_COLOR_ORIGIN_TX,   /* fleche sortante : la carte a emis l'ordre */
    DISPLAY_COLOR_ORIGIN_RX,   /* fleche entrante : une telecommande a ete captee */
    DISPLAY_COLOR_COUNT
} display_color_t;

/* Ce qu'on sait de la derniere trame recue (shutters.c la note, display.c la garde). */
typedef struct {
    bool has;                            /* une trame a ete recue depuis le demarrage */
    uint8_t radio;                       /* index de la radio qui l'a recue (cc1101) */
    display_proto_t proto;
    char name[DISPLAY_NAME_LEN];         /* volet qui porte cette telecommande ; "" = aucun (le protocole s'affiche) */
    display_action_t action;             /* bouton reconnu par un volet appris ; NONE = inconnu */
    uint8_t button;                      /* code du bouton, montre quand il n'est pas reconnu */
    int8_t rssi_dbm;
} display_frame_t;

/* Le volet du dernier ordre, tel que l'ecran le dessine. */
typedef struct {
    int radio;                           /* radio de la derniere emission ; -1 = inconnue */
    int closed_pct;                      /* % de fermeture (0 = ouvert) ; -1 = pas de position (centrale, zone) */
    display_move_t move;
    display_origin_t origin;             /* emission par la carte, ou reception d'une telecommande */
} display_shutter_t;

/* Une courbe : les derniers echantillons d'une radio, en anneau. */
typedef struct {
    char band[DISPLAY_BAND_LEN];         /* etiquette, tiree de la declaration de la radio */
    uint32_t low_khz;                    /* bas de bande declare : ordonne les courbes */
    uint8_t radio;                       /* index de la radio (cc1101) */
    uint8_t color;                       /* display_color_t */
    uint32_t last_seq;                   /* dernier echantillon pris (cc1101_rx_level) */
    uint16_t head;                       /* prochaine case ecrite = la plus ancienne */
    int8_t dbm[DISPLAY_TRACE_LEN_MAX];
} display_trace_t;

typedef struct {
    int n;                               /* courbes montrees */
    int len;                             /* echantillons par courbe : la largeur de l'ecran */
    display_trace_t t[DISPLAY_TRACES_MAX];
} display_traces_t;

/* Une radio telle que la carte la declare (cc1101_radio_info). */
typedef struct {
    const char *band;                    /* "868", "433", ou "" si la carte ne la nomme pas */
    uint32_t low_khz, high_khz;
} display_radio_decl_t;

/* L'etat du boitier tel que l'ecran le montre. */
typedef struct {
    display_net_t net;
    char ip[DISPLAY_IP_LEN];            /* adresse a joindre : celle du reseau, ou du point d'acces ; "" = aucune */
    char host[DISPLAY_HOST_LEN];        /* nom mDNS, sans .local */
    bool has_cmd;                        /* un ordre a ete envoye depuis le demarrage */
    char cmd_name[DISPLAY_NAME_LEN];     /* volet vise */
    display_action_t action;
    int value;                           /* DISPLAY_ACTION_POSITION : % de fermeture */
    time_t cmd_time;                     /* heure de l'ordre (horloge du boitier) */
    uint32_t cmd_uptime_s;               /* secondes depuis le demarrage, a l'ordre */
    display_shutter_t shutter;           /* le volet de l'ordre, pour l'ecran du volet */
    display_frame_t frame;               /* la derniere trame recue, pour l'ecran de la radio */
    time_t frame_time;                   /* son heure (horloge du boitier) */
    uint32_t frame_uptime_s;             /* et les secondes depuis le demarrage */
} display_state_t;

/* Le texte de l'ecran, en grille de cellules. Une ligne a deux couleurs au plus : color jusqu'a la
 * colonne split (exclue), color_right ensuite ; split = 0 : toute la ligne en color. */
typedef struct {
    int cols, rows;
    char text[DISPLAY_ROWS_MAX][DISPLAY_COLS_MAX + 1];
    uint8_t color[DISPLAY_ROWS_MAX];     /* display_color_t */
    uint8_t color_right[DISPLAY_ROWS_MAX];
    uint8_t split[DISPLAY_ROWS_MAX];
} display_view_t;

/* Tout ce qu'il faut pour calculer les pixels d'une bande : le texte, et le modele du dessin. */
typedef struct {
    display_screen_t screen;
    int width, height;                   /* en points */
    display_view_t text;
    const display_traces_t *traces;      /* ecran de la radio : les courbes (non copiees) */
    display_shutter_t shutter;           /* ecran du volet */
} display_scene_t;

/* Ce qui decide de l'ecran montre. Les instants sont en ms, sur une horloge qui peut faire le tour
 * de 32 bits. */
typedef struct {
    display_net_t net;
    bool has_cmd;                        /* un ordre de volet a ete envoye */
    bool moving;                         /* le volet de cet ordre bouge encore */
    uint32_t now_ms;
    uint32_t shutter_ms;                 /* dernier ordre, ou dernier instant ou le volet bougeait */
    uint32_t net_change_ms;              /* dernier changement de reseau */
} display_pick_t;

/* L'ordre tel qu'il part vers shutters_cmd (SH_CMD_*, shutter_cmd.h). Un autre ordre (prog, ou
 * inconnu) rend DISPLAY_ACTION_NONE : il ne s'affiche pas. */
display_action_t display_action_from_cmd(const char *cmd);

/* Allume, attenue ou eteint, selon le temps passe depuis la derniere activite (horloge en ms qui
 * peut faire le tour de 32 bits). */
display_power_t display_power(uint32_t now_ms, uint32_t last_activity_ms);

/* Copie un texte UTF-8 en ASCII imprimable : lettres accentuees ramenees a leur base (e pour é, oe
 * pour œ), tout autre caractere hors ASCII remplace par '?'. Toujours termine par un zero. */
void display_ascii(const char *utf8, char *out, size_t cap);

/* La vue de l'etat s, a l'heure now et au temps de fonctionnement uptime_s, sur un ecran de cols x
 * rows cellules. Rend le nombre de lignes ecrites, ou -1 si l'ecran est trop petit
 * (rows < DISPLAY_ROWS_NEEDED, cols < 16) ou trop grand pour la vue : rien n'est alors ecrit. */
int  display_view_build(const display_state_t *s, time_t now, uint32_t uptime_s, int cols, int rows,
                        display_view_t *out);
bool display_view_equal(const display_view_t *a, const display_view_t *b);

/* Valeur RGB565 d'une couleur de ligne. */
uint16_t display_color_rgb565(display_color_t c);

/* Les pixels de la ligne de texte `row` de la vue, sur `width` points de large et DISPLAY_CELL_H de
 * haut, en RGB565 octet de poids fort en tete (l'ordre ou le SSD1351 les attend sur le fil).
 * buf : width * DISPLAY_CELL_H * 2 octets. */
void display_render_row(const display_view_t *v, int row, int width, uint8_t *buf);

/* ── Choix de l'ecran ── */
/* Reseau tant que le boitier n'est pas sur le reseau de la maison ; volet pendant le mouvement et
 * DISPLAY_SHUTTER_HOLD_MS apres ; reseau DISPLAY_NET_HOLD_MS apres un changement de reseau ;
 * radio en direct sinon. */
display_screen_t display_pick_screen(const display_pick_t *p);
/* Sens du mouvement, depuis la convention de shutters.c (+1 monte, -1 descend, 0 arret). */
display_move_t display_move_from_dir(int dir);

/* ── Courbes ── */
/* Les courbes des n radios declarees, de la plus basse frequence a la plus haute, une couleur par
 * rang (DISPLAY_COLOR_TRACE_0, puis 1, 2). len : echantillons par courbe (la largeur de l'ecran).
 * Rend le nombre de courbes, ou -1 (rien n'est ecrit de sur) si n ou len sortent des bornes. */
int  display_traces_init(display_traces_t *ts, const display_radio_decl_t *radios, int n, int len);
/* Ajoute a la courbe de rang `rank` l'echantillon de numero seq (cc1101_rx_level) : sa valeur s'il
 * est nouveau, DISPLAY_RSSI_NONE s'il a deja ete pris ou s'il n'y en a jamais eu (seq 0). */
void display_traces_sample(display_traces_t *ts, int rank, uint32_t seq, int8_t dbm);
/* Rang de la courbe de la radio `radio`, ou -1. */
int  display_traces_rank(const display_traces_t *ts, int radio);
/* La courbe a-t-elle au moins un echantillon a l'ecran ? */
bool display_trace_has_samples(const display_traces_t *ts, int rank);
/* Ordonnee (en points, top..bottom) d'un niveau en dBm : le plancher en bas, le plafond en haut. */
int  display_rssi_y(int dbm, int top, int bottom);

/* ── Scene et pixels ── */
/* La scene de l'ecran `screen` pour l'etat s, sur un ecran de width x height points. traces : les
 * courbes (ecran de la radio, NULL ailleurs). Rend 0, ou -1 si l'ecran est trop petit ou trop grand
 * pour la mise en page (rien de sur n'est alors ecrit). */
int  display_scene_build(const display_state_t *s, const display_traces_t *traces, display_screen_t screen,
                         time_t now, uint32_t uptime_s, int width, int height, display_scene_t *out);
/* Les pixels de la bande `band` de la scene (rangees band * DISPLAY_CELL_H a band * DISPLAY_CELL_H
 * + DISPLAY_CELL_H - 1), au format de display_render_row. buf : width * DISPLAY_CELL_H * 2 octets. */
void display_render_band(const display_scene_t *sc, int band, uint8_t *buf);
