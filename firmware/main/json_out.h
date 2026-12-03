#pragma once
/* json_out : ecrit un JSON au fil de l'eau dans un tampon borne, sans arbre en memoire. Le texte produit est
 * celui de cJSON_PrintUnformatted, octet pour octet (memes echappements, memes nombres entiers), ce que verifie
 * firmware/test/sched-list contre la vraie cJSON.
 *
 * Pourquoi : un arbre cJSON coute un noeud par valeur, plus une copie de chaque cle et de chaque texte. La liste
 * des horaires de 16 programmes en demandait environ 14 Ko d'un coup, sur un ESP32 sans PSRAM qui n'en a que 30
 * de libres : mesure le 2026-12-03 sur l'ATOM, le tas tombait a 16 o et la liste n'etait plus publiee.
 *
 * Usage en deux passes, comme snprintf : une premiere sans tampon (buf NULL) donne la longueur, puis on ecrit
 * dans un tampon de la juste taille. Le texte est toujours termine par un zero quand cap > 0 ; json_out_end rend
 * la longueur du texte entier, ecrit ou non, et JSON_OUT_BAD si l'imbrication est fausse.
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JSON_OUT_DEPTH 8                 /* niveaux d'imbrication au plus (un bit de virgule par niveau) */
#define JSON_OUT_BAD   ((size_t)-1)      /* imbrication fausse : texte inutilisable */

typedef struct {
    char    *buf;     /* NULL : on ne fait que compter */
    size_t   cap;     /* octets du tampon, zero final compris */
    size_t   len;     /* octets du texte entier, qu'ils tiennent ou non */
    uint32_t comma;   /* bit d : le niveau d a deja une valeur, la suivante prend une virgule */
    uint8_t  depth;
    bool     bad;
} json_out_t;

void json_out_init(json_out_t *j, char *buf, size_t cap);
/* Rend la longueur du texte (sans le zero final), JSON_OUT_BAD si un niveau reste ouvert ou deborde. */
size_t json_out_end(json_out_t *j);

/* Chaque valeur prend une cle dans un objet, NULL dans un tableau ou a la racine. */
void json_out_obj_begin(json_out_t *j, const char *key);
void json_out_obj_end(json_out_t *j);
void json_out_arr_begin(json_out_t *j, const char *key);
void json_out_arr_end(json_out_t *j);
void json_out_str(json_out_t *j, const char *key, const char *value);
void json_out_int(json_out_t *j, const char *key, long long value);
void json_out_bool(json_out_t *j, const char *key, bool value);
