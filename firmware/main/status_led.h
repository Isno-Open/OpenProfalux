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
 *   bleu fixe           connecte.
 * Le rouge est celui du MATERIEL (R92 sur la Super) quand la carte n'a aucun logiciel : un
 * firmware ne le montre jamais, et l'eteint des qu'il prend les broches.
 *
 * Pourquoi magenta CLIGNOTANT pour le point d'acces : c'est le meme etat pour le client (« il
 * faut me donner un reseau ») que le magenta fixe, d'ou la meme couleur ; le clignotement dit
 * qu'une action est attendue MAINTENANT et possible (le reseau OpenProfalux_XXXX est visible),
 * exactement comme le bleu clignotant dit « je travaille, attends ». Aucune nouvelle couleur a
 * apprendre.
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

/* Ce que la LED annonce. Un seul etat a la fois, deduit par status_led_derive. */
typedef enum {
    STATUS_WIFI_UNCONFIGURED = 0,
    STATUS_WIFI_SETUP_AP,
    STATUS_WIFI_CONNECTING,
    STATUS_WIFI_CONNECTED,
    STATUS_COUNT,
} status_led_status_t;

typedef enum {
    STATUS_LED_STEADY = 0,
    STATUS_LED_BLINK,
} status_led_rhythm_t;

typedef struct {
    status_led_color_t  color;
    status_led_rhythm_t rhythm;
} status_led_look_t;

/* Demi-periode du clignotement : allumee 500 ms, eteinte 500 ms, comme le launcher. Un choix
 * d'interface, pas une propriete de la carte. */
#define STATUS_LED_BLINK_HALF_MS 500u

/*
 * L'eclat de reception : en bleu fixe (connecte), chaque trame radio CONFIRMEE (shutters_on_rx,
 * nouvel appui) fait un bref CREUX, la LED s'eteint STATUS_LED_RX_DIP_MS puis revient au bleu
 * fixe. On verifie ainsi la reception sans ecran.
 *
 * Pourquoi un creux, et pas une autre forme :
 *   - aucune couleur nouvelle : le magenta dit « pas de reseau », le rouge appartient au
 *     materiel ; une couleur de plus serait un etat de plus a apprendre ;
 *   - pas une surbrillance du bleu : la luminosite est une valeur DECLAREE par la carte
 *     (`ui.led_brightness`), en inventer une seconde serait une valeur materielle de plus, et a
 *     3 % de bleu une surbrillance discrete se voit mal ;
 *   - pas un clignotement : le bleu clignotant (500 ms allume, 500 ms eteint) est reserve par le
 *     launcher a « connexion en cours ». Le creux dure au plus le quart de la phase eteinte du
 *     clignotement, et il n'est jamais periodique de lui-meme : il ne revient qu'avec une
 *     trame, au plus une fois par fenetre de garde, elle-meme au moins une periode complete de
 *     clignotement (assertions ci-dessous). Meme sous une rafale continue, la LED reste allumee
 *     presque tout le temps, rien qui ressemble au rythme moitie allume, moitie eteint.
 * Le creux n'a lieu qu'en bleu fixe : jamais en magenta, jamais pendant le bleu clignotant (une
 * extinction de plus y brouillerait le rythme), et si le lien tombe pendant le creux, l'etat
 * reprend aussitot sa propre apparence.
 */
#define STATUS_LED_RX_DIP_MS   60u
/* La fenetre de garde : apres un creux, les trames suivantes n'en refont pas pendant ce temps.
 * Une telecommande repete sa trame tant qu'on appuie, et une rafale ne doit pas faire une
 * guirlande : au plus un creux par appui. */
#define STATUS_LED_RX_GUARD_MS 1500u

/* La garde doit couvrir le creux, et tenir le creux loin du rythme du clignotement : au plus un
 * creux par periode complete de clignotement. */
_Static_assert(STATUS_LED_RX_GUARD_MS > STATUS_LED_RX_DIP_MS, "garde plus courte que le creux");
_Static_assert(STATUS_LED_RX_GUARD_MS >= 2u * STATUS_LED_BLINK_HALF_MS,
               "creux plus frequents que le clignotement : on les lirait comme bleu clignotant");
_Static_assert(STATUS_LED_RX_DIP_MS * 4u <= STATUS_LED_BLINK_HALF_MS,
               "creux trop long : il ressemblerait a la phase eteinte du clignotement");

/* L'eclat en cours, tenu par la tache de la LED. Mis a zero, aucun eclat. */
typedef struct {
    bool     guarded;    /* un creux a commence il y a moins de STATUS_LED_RX_GUARD_MS */
    uint32_t start_ms;   /* son debut */
} status_led_rx_flash_t;

/*
 * Un pas de l'eclat, a chaque tour de la tache. `rx` : une trame confirmee est arrivee depuis le
 * pas precedent. Rend vrai si la LED doit etre eteinte (creux) a l'instant `now_ms`.
 * Une trame hors bleu fixe, ou pendant la garde, est oubliee : elle ne fait pas de creux plus
 * tard. La garde expire d'elle-meme, ce qui tient aussi le debordement de l'horloge (49 jours).
 */
bool status_led_rx_flash_step(status_led_rx_flash_t *f, status_led_status_t status, bool rx,
                              uint32_t now_ms);

/* L'etat a montrer, deduit du lien reseau. */
status_led_status_t status_led_derive(status_led_link_t link);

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
