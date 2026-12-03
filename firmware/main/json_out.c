/* json_out : voir json_out.h. */
#include "json_out.h"

#include <stdio.h>

void json_out_init(json_out_t *j, char *buf, size_t cap) {
    *j = (json_out_t){ .buf = buf, .cap = buf ? cap : 0 };
    if (j->cap) j->buf[0] = '\0';
}

/* Un octet de plus au texte, ecrit s'il reste la place du zero final apres lui. */
static void put(json_out_t *j, char c) {
    if (j->len + 1 < j->cap) j->buf[j->len] = c;
    j->len++;
}
static void put_raw(json_out_t *j, const char *s) { while (*s) put(j, *s++); }

/* Une chaine entre guillemets, echappee comme cJSON (print_string_ptr) : guillemet, barre oblique inverse et les
 * cinq controles nommes par leur lettre, les autres octets sous 32 en \u00xx minuscule ; tout le reste tel quel,
 * UTF-8 compris. */
static void put_string(json_out_t *j, const char *s) {
    put(j, '"');
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        if (*p > 31 && *p != '"' && *p != '\\') { put(j, (char)*p); continue; }
        put(j, '\\');
        switch (*p) {
            case '"':  put(j, '"');  break;
            case '\\': put(j, '\\'); break;
            case '\b': put(j, 'b');  break;
            case '\f': put(j, 'f');  break;
            case '\n': put(j, 'n');  break;
            case '\r': put(j, 'r');  break;
            case '\t': put(j, 't');  break;
            default: { char u[6]; snprintf(u, sizeof(u), "u%04x", *p); put_raw(j, u); }
        }
    }
    put(j, '"');
}

/* Avant chaque valeur : la virgule si le niveau en a deja une, puis la cle s'il y en a une. */
static void value_start(json_out_t *j, const char *key) {
    uint32_t bit = 1u << j->depth;
    if (j->comma & bit) put(j, ',');
    j->comma |= bit;
    if (key) { put_string(j, key); put(j, ':'); }
}

static void open_level(json_out_t *j, const char *key, char c) {
    value_start(j, key);
    put(j, c);
    if (j->depth + 1 >= JSON_OUT_DEPTH) { j->bad = true; return; }
    j->depth++;
    j->comma &= ~(1u << j->depth);
}
static void close_level(json_out_t *j, char c) {
    if (!j->depth) { j->bad = true; return; }
    j->depth--;
    put(j, c);
}

void json_out_obj_begin(json_out_t *j, const char *key) { open_level(j, key, '{'); }
void json_out_obj_end(json_out_t *j)                    { close_level(j, '}'); }
void json_out_arr_begin(json_out_t *j, const char *key) { open_level(j, key, '['); }
void json_out_arr_end(json_out_t *j)                    { close_level(j, ']'); }

void json_out_str(json_out_t *j, const char *key, const char *value) { value_start(j, key); put_string(j, value); }
void json_out_bool(json_out_t *j, const char *key, bool value) { value_start(j, key); put_raw(j, value ? "true" : "false"); }
/* Un entier s'ecrit comme cJSON l'ecrit : ses chiffres, sans exposant (exact jusqu'a 15 chiffres, %1.15g). */
void json_out_int(json_out_t *j, const char *key, long long value) {
    char n[24];
    snprintf(n, sizeof(n), "%lld", value);
    value_start(j, key);
    put_raw(j, n);
}

size_t json_out_end(json_out_t *j) {
    if (j->cap) j->buf[j->len < j->cap ? j->len : j->cap - 1] = '\0';
    return j->bad || j->depth ? JSON_OUT_BAD : j->len;
}
