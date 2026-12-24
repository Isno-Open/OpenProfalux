#pragma once
/* Une identite io (cle, profil, compteur) en UNE ligne de texte, pour la sauvegarde. Sans elle, un volet io restaure
 * sur un autre boitier apparait dans la liste et ne peut rien commander (issue #87, joe288, 23/12/2026).
 *
 * Forme : « 1,<source>,<cle>,<compteur>,<dest commande>,<dest enrolement>,<haut>,<stop>,<bas>,<basse conso>,<fabricant>,
 * <statut> », tout en hexadecimal sauf la version et le compteur. Pur : ni NVS, ni radio, ni allocation.
 * ⚠️ La ligne porte la CLE du volet : elle ne va que dans la sauvegarde, jamais au journal. */
#include <stddef.h>
#include "io_store.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 12 champs : 1 + 6 + 32 + 5 + 6 + 6 + 3 x 42 + 3 x 2, les virgules et le zero final. */
#define IO_IDENTITY_TEXT_MAX 208

bool io_identity_format(const io_identity_t *id, char *out, size_t n);
/* Tout ou rien : un champ en trop, en moins, mal forme ou hors bornes rend false. */
bool io_identity_parse(const char *text, io_identity_t *out);

#ifdef __cplusplus
}
#endif
