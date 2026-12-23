#pragma once
/* Ce dont le boitier se souvient de son activite : le dernier ordre de volet, la derniere trame recue, l'etat du
 * reseau. entities.c en donne les valeurs a qui les demande par leur nom ; rien ici ne sait qui les montre.
 *
 * Les types et les deux traductions sont purs, eprouves sur le poste (firmware/test/entities) ; l'appel qui note
 * chaque evenement l'est par firmware/test/box-state. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "shutter_cmd.h"

#define BOX_NAME_LEN    24   /* = SH_ID_LEN (shutters.h), verifie par box_state.c */
#define BOX_HOST_LEN    33   /* nom mDNS sans .local, = celui de wifi_bridge */
#define BOX_IP_LEN      16   /* "255.255.255.255" et son zero */

/* Avant cette date (2024-01-01), l'horloge n'a pas ete mise a l'heure (SNTP) : l'heure d'un ordre ne
 * se dit pas. */
#define BOX_CLOCK_VALID_EPOCH 1704067200

typedef enum {
    BOX_NET_SETUP = 0,     /* aucun reseau configure : point d'acces de configuration */
    BOX_NET_SEARCHING,     /* reseau configure, pas encore d'adresse */
    BOX_NET_CONNECTED,     /* adresse obtenue sur le reseau de la maison */
    BOX_NET_FALLBACK,      /* reseau perdu : point d'acces de secours, le client cherche toujours */
} box_net_t;

typedef enum {
    BOX_ACTION_NONE = 0,   /* pas un ordre de mouvement (ou ordre inconnu) : rien a retenir */
    BOX_ACTION_OPEN,
    BOX_ACTION_CLOSE,
    BOX_ACTION_STOP,
    BOX_ACTION_POSITION,   /* value = % de fermeture vise */
} box_action_t;

/* Sens du mouvement d'un volet. */
typedef enum {
    BOX_MOVE_STILL = 0,
    BOX_MOVE_OPENING,
    BOX_MOVE_CLOSING,
} box_move_t;

/* D'ou vient le mouvement d'un volet. */
typedef enum {
    BOX_ORIGIN_NONE = 0,
    BOX_ORIGIN_TX,         /* emission : ordre envoye par la carte au volet (fleche sortante) */
    BOX_ORIGIN_RX,         /* reception : telecommande associee captee (fleche entrante) */
} box_origin_t;

/* Protocole d'une trame recue, quand le firmware le reconnait. */
typedef enum {
    BOX_PROTO_NONE = 0,
    BOX_PROTO_KEELOQ,      /* trame HCS30x / KeeLoq de 66 bits */
    BOX_PROTO_SOMFY_RTS,   /* trame Somfy RTS (radio 433) */
    BOX_PROTO_CAME_TOP432, /* code fixe CAME TOP-432 (radio 433) */
} box_proto_t;

/* Ce qu'on sait de la derniere trame recue (shutters.c la decrit). */
typedef struct {
    bool has;                            /* une trame a ete recue depuis le demarrage */
    uint8_t radio;                       /* index de la radio qui l'a recue (cc1101) */
    box_proto_t proto;
    char name[BOX_NAME_LEN];         /* volet qui porte cette telecommande ; "" = aucun (le protocole s'affiche) */
    box_action_t action;             /* bouton reconnu par un volet appris ; NONE = inconnu */
    uint8_t button;                      /* code du bouton, montre quand il n'est pas reconnu */
    int8_t rssi_dbm;
} box_frame_t;

/* Le volet du dernier ordre. */
typedef struct {
    int radio;                           /* radio de la derniere emission ; -1 = inconnue */
    int closed_pct;                      /* % de fermeture (0 = ouvert) ; -1 = pas de position (centrale, zone) */
    box_move_t move;
    box_origin_t origin;             /* emission par la carte, ou reception d'une telecommande */
} box_shutter_t;

/* Tout ce qu'on retient. */
typedef struct {
    box_net_t net;
    char ip[BOX_IP_LEN];            /* adresse a joindre : celle du reseau, ou du point d'acces ; "" = aucune */
    char host[BOX_HOST_LEN];        /* nom mDNS, sans .local */
    bool has_cmd;                        /* un ordre a ete envoye depuis le demarrage */
    char cmd_name[BOX_NAME_LEN];     /* volet vise */
    box_action_t action;
    int value;                           /* BOX_ACTION_POSITION : % de fermeture */
    time_t cmd_time;                     /* heure de l'ordre (horloge du boitier) */
    uint32_t cmd_uptime_s;               /* secondes depuis le demarrage, a l'ordre */
    box_shutter_t shutter;           /* le volet de l'ordre */
    box_frame_t frame;               /* la derniere trame recue */
    time_t frame_time;                   /* son heure (horloge du boitier) */
    uint32_t frame_uptime_s;             /* et les secondes depuis le demarrage */
} box_state_t;

/* L'ordre tel qu'il circule (SH_CMD_*) ; NONE : rien a retenir (programmation, ordre inconnu). */
static inline box_action_t box_action_from_cmd(const char *cmd) {
    if (!cmd) return BOX_ACTION_NONE;
    if (strcmp(cmd, SH_CMD_UP) == 0) return BOX_ACTION_OPEN;
    if (strcmp(cmd, SH_CMD_DOWN) == 0) return BOX_ACTION_CLOSE;
    if (strcmp(cmd, SH_CMD_STOP) == 0) return BOX_ACTION_STOP;
    if (strcmp(cmd, SH_CMD_POS) == 0) return BOX_ACTION_POSITION;
    return BOX_ACTION_NONE;
}
/* Sens du volet (shutters_motion) : +1 monte (ouvre), -1 descend (ferme), 0 arret. */
static inline box_move_t box_move_from_dir(int dir) {
    return dir > 0 ? BOX_MOVE_OPENING : dir < 0 ? BOX_MOVE_CLOSING : BOX_MOVE_STILL;
}

/* L'etat a cet instant : reseau, dernier ordre et position de son volet, derniere trame. Prend le LOCK des volets. */
void box_state(box_state_t *out);
/* Un ordre de volet vient de partir (shutters_cmd_synced). cmd : SH_CMD_* ; value : % de fermeture pour SH_CMD_POS. */
void box_note_command(const char *id, const char *cmd, int value);
/* Une telecommande associee vient de mettre le volet id en mouvement (hors de notre propre echo). */
void box_note_remote(const char *id, box_action_t action);
/* Une trame vient d'etre recue. */
void box_note_frame(const box_frame_t *f);
