#pragma once
/* Le retour au launcher ISNO par un appui long sur le bouton de la carte (button_hold.h).
 *
 * Le contrat appartient au launcher (isno-launcher, docs/GARDE-FOU-BOOT-C2.md, paragraphe 4) :
 * le chargeur de la carte lit, a chaque demarrage, une note dans la partition `lchr_boot`
 * (donnees, sous-type 0x42, un secteur). Une note illisible vaut NONE, et NONE demarre le
 * launcher. Pour y revenir, ce firmware trouve la partition PAR SON SOUS-TYPE (jamais par une
 * adresse : la table est celle du launcher, pas la notre), efface son secteur, ATTEND QUE LE
 * BOUTON SOIT RELACHE, puis redemarre (contrat : isno-launcher, docs/RETOUR-AU-LAUNCHER.md). Sur
 * la Super le bouton est GPIO0, la broche d'amorcage : redemarrer doigt pose envoie la carte en
 * mode telechargement (button_hold.h).
 * L'image reste dans son emplacement : le client peut la relancer depuis la page du launcher.
 *
 * Sans partition `lchr_boot`, il n'y a pas de launcher sur la carte (flashee par USB) : rien
 * n'est ecoute, le bouton ne fait rien. Sans bouton declare (`ui.button` a -1), non plus.
 *
 * Meme geste et meme contrat dans OpenXtraflame.
 */

/* Le sous-type de `lchr_boot` : une valeur sur le fil, copie du contrat du launcher. */
#define LAUNCHER_BOOT_NOTE_SUBTYPE 0x42

/* Le niveau de la broche quand le bouton est appuye : le format de declaration de carte dit
 * qu'il tire la broche a la masse (isno-launcher, board_button.h). */
#define BUTTON_PRESSED_LEVEL 0

#include <stdbool.h>

/* La carte est-elle une carte ISNO avec son launcher ? Les deux, a l'execution : la carte se
 * declare ISNO (`registry_model`, BOARD_IS_ISNO engendre) ET la partition `lchr_boot` existe.
 * Seul critere du retour au launcher, par le bouton comme par la page web : ailleurs (ATOM Lite,
 * carte flashee par USB), ni geste, ni bouton dans la page, ni route. */
bool launcher_return_available(void);

/* Efface la note du launcher : au prochain demarrage, le chargeur lance le launcher. La SEULE
 * fonction qui le fait, pour le bouton comme pour la page. Rend faux si la carte n'a pas de
 * launcher ou si l'effacement a echoue (note intacte : redemarrer relancerait OpenProfalux). Ne
 * redemarre pas : c'est a l'appelant de le faire, au bon moment (bouton relache, reponse partie). */
bool launcher_return_erase(void);

/* Ecoute le bouton declare, si la carte en a un ET si le launcher est la. A appeler apres
 * status_led_start : l'appui long se voit sur la LED. */
void launcher_return_start(void);
