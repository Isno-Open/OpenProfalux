#pragma once
/* Ecran du mikroBUS (OLED C Click, SSD1351) : la radio en direct (une courbe de niveau par radio
 * declaree, la derniere trame recue), le volet du dernier ordre pendant et apres son mouvement, et
 * l'etat du Wi-Fi tant que le boitier n'est pas sur le reseau de la maison (voir display_view.h).
 *
 * C'est une OPTION, coupee par defaut (cle NVS « display » du namespace cfg, reglage Systeme >
 * Appareil) : une Click se branche et se debranche, et le SSD1351 ne se relit pas en SPI, donc rien
 * ne dit qu'il est la. Tant que l'option est coupee, aucune broche du mikroBUS n'est touchee.
 *
 * Sur une carte sans mikroBUS (BOARD_HAS_MIKROBUS 0), tout est vide et display_available() rend
 * false. Ce qui s'affiche se decide dans display_view.c (pur, eprouve sur le poste). */
#include <stdbool.h>

#include <stddef.h>

#include "display_png.h"    /* display_png_write_t */
#include "display_view.h"   /* display_frame_t */

/* Cle NVS du reglage, namespace cfg (lue par main.c, ecrite par /api/config). */
#define DISPLAY_NVS_KEY "display"

/* La carte a un mikroBUS, donc l'option a un sens (l'interface ne la montre que dans ce cas). */
bool display_available(void);
/* L'etat du boitier : reseau, dernier ordre et position de son volet, derniere trame. Ecran allume ou non. Tout a zero
 * sans mikroBUS. */
void display_state(display_state_t *out);
/* Allume (premier appel : prend les broches et le bus) ou eteint l'ecran. Sans effet sans mikroBUS. */
void display_set_enabled(bool on);
/* Un ordre de volet vient de partir (shutters_cmd_synced) : il s'affiche, et l'ecran se rallume.
 * cmd : SH_CMD_* (shutter_cmd.h) ; value : % de fermeture pour SH_CMD_POS. Sur ecran coupe, l'ordre
 * est seulement retenu, pour etre montre si l'option est activee ensuite. */
void display_note_command(const char *id, const char *cmd, int value);
/* Une trame vient d'etre recue (shutters_on_rx) : elle s'affiche en bas de l'ecran de la radio, et
 * l'ecran se rallume. Ne touche pas a la radio. */
void display_note_frame(const display_frame_t *f);
/* Une telecommande associee vient de mettre le volet id en mouvement (shutters_on_rx, hors de notre
 * propre echo) : l'ecran passe sur ce volet exactement comme apres un ordre envoye par la carte.
 * action : DISPLAY_ACTION_OPEN ou DISPLAY_ACTION_CLOSE. Ne touche pas a la radio. */
void display_note_remote(const char *id, display_action_t action);

/* ── Copie d'ecran (GET /api/display.png) ──
 * Ce que montre l'ecran a cet instant, redessine par le meme code (display_render_band) a partir de
 * la scene affichee, sous le verrou du rendu, et envoye en PNG agrandi DISPLAY_CAPTURE_SCALE fois au
 * plus proche voisin (display_png.h). Une dalle eteinte (anti-marquage) donne une image noire ; une
 * dalle attenuee donne les couleurs pleines (l'attenuation est un contraste de la dalle, pas des
 * pixels). */
#define DISPLAY_CAPTURE_SCALE 6
typedef enum {
    DISPLAY_CAPTURE_OK = 0,
    DISPLAY_CAPTURE_OFF,          /* pas d'ecran : carte sans mikroBUS, ou option coupee */
    DISPLAY_CAPTURE_NOT_YET,      /* ecran allume, mais rien d'entierement affiche encore */
    DISPLAY_CAPTURE_NO_MEM,       /* pas la memoire du tampon de l'image */
    DISPLAY_CAPTURE_SEND_FAILED,  /* l'envoi (write) a echoue en cours de route */
} display_capture_t;
/* Envoie la copie d'ecran par write ; rend un display_capture_t. */
int display_capture_png(display_png_write_t write, void *ctx);
/* Taille exacte du PNG que display_capture_png envoie (0 sans ecran). */
size_t display_capture_size(void);
