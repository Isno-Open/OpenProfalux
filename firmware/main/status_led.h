/*
 * La LED d'etat d'OpenProfalux : ce qu'elle dit, et comment elle le dit.
 *
 * Meme code couleur que le launcher ISNO (isno-launcher, isno_core/status_led.h, valide par
 * Olivier le 2026-12-18), pour que la carte parle la meme langue avant et apres le lancement :
 *   magenta fixe        aucun reseau Wi-Fi configure ;
 *   magenta clignotant  point d'acces de configuration leve, en attente du client (propre a
 *                       OpenProfalux : le launcher configure par Bluetooth, pas par point d'acces) ;
 *   bleu clignotant     connexion Wi-Fi en cours, ou lien perdu qui se retente (mode secours
 *                       compris : le reseau est configure, le boitier le cherche) ;
 *   bleu fixe           connecte ;
 *   magenta tres rapide appui long en cours sur le bouton (button_hold.h) : relacher annule,
 *                       tenir 3 s ramene au launcher. Prioritaire sur le Wi-Fi ;
 *   magenta fixe        apres les 3 s : retour accepte, note effacee, « relache le bouton ». Le
 *                       redemarrage attend le relachement (GPIO0 est la broche d'amorcage).
 * Le rouge est celui du MATERIEL (R92 sur la Super) quand la carte n'a aucun logiciel : un
 * firmware ne le montre jamais, et l'eteint des qu'il prend les broches.
 *
 * Pourquoi magenta CLIGNOTANT pour le point d'acces : c'est le meme etat pour le client (« il
 * faut me donner un reseau ») que le magenta fixe, d'ou la meme couleur ; le clignotement dit
 * qu'une action est attendue MAINTENANT et possible (le reseau OpenProfalux_XXXX est visible),
 * exactement comme le bleu clignotant dit « je travaille, attends ». Aucune nouvelle couleur a
 * apprendre, et le vert, que le launcher n'allume jamais, reste libre.
 *
 * Pourquoi magenta FIXE apres les 3 s : l'arret net du clignotement rapide dit « c'est pris »,
 * sans nouvelle couleur ; c'est aussi le magenta fixe d'une carte sans reseau, mais il ne dure que
 * le temps de lever le doigt, juste apres le clignotement rapide qui l'annonce.
 *
 * Pourquoi magenta TRES RAPIDE (100 ms) pendant l'appui long : le magenta est la couleur par
 * laquelle le launcher accueille le client, celle qu'il va retrouver ; le rythme rapide ne se
 * confond avec aucun etat (tous a 500 ms) et dit « quelque chose se prepare, maintenant ». Le
 * rouge est au materiel, et le vert est declare a 0 % sur la Super (`led_brightness_pct`) : il
 * ne se verrait pas.
 *
 * Tout ce qui DECIDE est ici, sans la puce : l'etat se deduit du lien Wi-Fi, la couleur se lit
 * dans UNE table, et le rapport cyclique tient compte de la polarite et de la luminosite
 * DECLAREES par la carte (boards/<carte>.json, `ui`). Le pilote (status_led_target.c) ne fait
 * que poser ces valeurs sur les broches. Se compile sur l'hote : banc firmware/test/status-led.
 */
#ifndef STATUS_LED_H
#define STATUS_LED_H

#include <stdbool.h>
#include <stdint.h>

/* La sorte de LED d'etat que la carte declare (`ui.led_rgb_kind`). board_pins.h, engendre par
 * tools/gen_board.py, en pose une dans LED_RGB_KIND. Une carte sans `ui.led_rgb` est en NONE :
 * aucune LED d'etat pilotee, et ce n'est pas une erreur. */
typedef enum {
    STATUS_LED_KIND_NONE = 0,
    STATUS_LED_KIND_RGB_DISCRETE,   /* trois broches, une par couleur */
} status_led_kind_t;

/* Les canaux d'une LED RGB. */
typedef enum {
    STATUS_LED_CH_RED = 0,
    STATUS_LED_CH_GREEN,
    STATUS_LED_CH_BLUE,
    STATUS_LED_CH_COUNT,
} status_led_channel_t;

/* Les couleurs montrees, et rien d'autre. */
typedef enum {
    STATUS_LED_COLOR_OFF = 0,
    STATUS_LED_COLOR_MAGENTA,
    STATUS_LED_COLOR_BLUE,
    STATUS_LED_COLOR_COUNT,
} status_led_color_t;

/* Le lien reseau tel que wifi_bridge.c le vit. */
typedef enum {
    /* Aucun reseau enregistre, point d'acces pas (encore) leve. */
    STATUS_LINK_UNCONFIGURED = 0,
    /* Aucun reseau enregistre, point d'acces de configuration leve. */
    STATUS_LINK_SETUP_AP,
    /* Client lance vers le reseau enregistre, lien perdu qui se retente, ou mode secours. */
    STATUS_LINK_CONNECTING,
    /* Adresse IP obtenue. */
    STATUS_LINK_CONNECTED,
    STATUS_LINK_COUNT,
} status_led_link_t;

/* Ou en est le geste de retour au launcher (button_hold.h). */
typedef enum {
    STATUS_RETURN_NONE = 0,   /* pas d'appui long */
    STATUS_RETURN_HOLDING,    /* appui en cours, moins de 3 s */
    STATUS_RETURN_ACCEPTED,   /* note effacee : relacher pour redemarrer */
} status_led_return_t;

/* Ce que la LED annonce. Un seul etat a la fois, deduit par status_led_derive. */
typedef enum {
    STATUS_WIFI_UNCONFIGURED = 0,
    STATUS_WIFI_SETUP_AP,
    STATUS_WIFI_CONNECTING,
    STATUS_WIFI_CONNECTED,
    STATUS_BUTTON_HOLD,       /* appui long en cours vers le launcher */
    STATUS_BUTTON_RELEASE,    /* retour accepte, attendre le relachement */
    STATUS_COUNT,
} status_led_status_t;

typedef enum {
    STATUS_LED_STEADY = 0,
    STATUS_LED_BLINK,
    STATUS_LED_BLINK_FAST,
} status_led_rhythm_t;

typedef struct {
    status_led_color_t  color;
    status_led_rhythm_t rhythm;
} status_led_look_t;

/* Demi-periode du clignotement : allumee 500 ms, eteinte 500 ms, comme le launcher. Un choix
 * d'interface, pas une propriete de la carte. */
#define STATUS_LED_BLINK_HALF_MS 500u
/* Le clignotement rapide de l'appui long : 100 ms, cinq fois plus vite, sans doute possible. */
#define STATUS_LED_BLINK_FAST_HALF_MS 100u

/* L'etat a montrer : le geste de retour s'il est en cours (`ret`), le lien reseau sinon. */
status_led_status_t status_led_derive(status_led_link_t link, status_led_return_t ret);

/* LA table etat vers couleur et rythme. Un etat hors table rend OFF fixe. */
status_led_look_t status_led_look(status_led_status_t status);

/* Le canal `ch` brille-t-il dans la couleur `color` ? */
bool status_led_color_has(status_led_color_t color, status_led_channel_t ch);

/* La couleur a poser a l'instant `now_ms` : OFF pendant la phase eteinte d'un clignotement,
 * la couleur sinon. */
status_led_color_t status_led_color_at(status_led_look_t look, uint32_t now_ms);

/*
 * Le rapport cyclique d'un canal, sur une echelle de 0 a `duty_full` (100 %).
 * `lit` : le canal doit briller. `brightness_pct` : luminosite declaree, bornee a 100.
 * `active_high` : polarite declaree ; une LED a anode commune (allumee a l'etat BAS) s'eteint
 * en tenant sa broche haute, donc a `duty_full`.
 */
uint32_t status_led_duty(bool lit, unsigned brightness_pct, bool active_high, uint32_t duty_full);

/* Le rapport cyclique du canal `ch` pour montrer `color` : status_led_color_has puis
 * status_led_duty, le seul calcul que fait le pilote. */
uint32_t status_led_channel_duty(status_led_color_t color, status_led_channel_t ch,
                                 unsigned brightness_pct, bool active_high, uint32_t duty_full);

/* Pour les journaux. Ne jamais s'en servir pour decider. */
const char *status_led_status_str(status_led_status_t status);

#endif /* STATUS_LED_H */
