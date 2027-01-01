#pragma once
/* bubendorff_tx : emission radio Bubendorff (codec : bubendorff.h), branchee sur emit_virt (shutters.c). */
#include "bubendorff.h"

/* Un appui = deux envois identiques, soit environ 1,8 s d'antenne. */
#define BUB_TX_BURSTS 2

/* Traduit un bouton PFX_BTN_* en commande Bubendorff. */
bub_cmd_t bub_tx_cmd_from_button(uint8_t pfx_btn);

/* Emet un appui. freq_khz = porteuse de l'appareil (0 = BUB_FREQ_KHZ). 0 si au moins un envoi est parti
 * (le volet a pu l'entendre), -1 si rien n'est parti. */
int bub_tx_emit(const bub_remote_t *r, uint16_t counter, bub_cmd_t cmd, uint32_t freq_khz);
