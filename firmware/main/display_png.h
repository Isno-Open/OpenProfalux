#pragma once
/* Copie d'ecran de l'ecran du mikroBUS en PNG, PURE (aucune dependance ESP-IDF) : eprouvee sur le
 * poste par firmware/test/display.
 *
 * L'image source est celle que display.c envoie au SSD1351 : RGB565, octet de poids fort en tete,
 * rangee par rangee (display_render_band, bande apres bande). Le PNG est agrandi au plus proche
 * voisin (chaque point devient un carre de scale x scale, pixels nets) et ENCODE EN FLUX : jamais
 * l'image agrandie entiere en memoire, seulement le tampon de travail que l'appelant fournit.
 * Le flux deflate est en blocs « stored » (non compresses) : un PNG valide, sans table de
 * compression ni tampon de fenetre, au prix de la taille (environ 1 Mo pour 576 x 576). */
#include <stddef.h>
#include <stdint.h>

/* Recoit un morceau du PNG ; 0 pour continuer, autre chose arrete l'encodage. */
typedef int (*display_png_write_t)(const uint8_t *buf, size_t len, void *ctx);

/* Taille exacte du PNG d'une image w x h agrandie scale fois (0 si les dimensions sont refusees). */
size_t display_png_size(int w, int h, int scale);

/* Encode l'image src (w x h points, RGB565 poids fort en tete) agrandie scale fois. work : tampon
 * de travail de work_len octets (au moins DISPLAY_PNG_WORK_MIN), vide par write a chaque fois qu'il
 * est plein. Rend 0, -1 sur des arguments refuses, ou la valeur non nulle rendue par write. */
#define DISPLAY_PNG_WORK_MIN 64

/* Types des blocs PNG emis (4 octets, sans zero final a l'ecriture) : declares une fois, pour
 * l'encodeur et pour le banc qui relit le fichier. */
#define DISPLAY_PNG_CHUNK_IHDR "IHDR"
#define DISPLAY_PNG_CHUNK_IDAT "IDAT"
#define DISPLAY_PNG_CHUNK_IEND "IEND"
#define DISPLAY_PNG_CHUNK_TYPE_LEN 4
int display_png_encode(const uint8_t *src, int w, int h, int scale, uint8_t *work, size_t work_len,
                       display_png_write_t write, void *ctx);
