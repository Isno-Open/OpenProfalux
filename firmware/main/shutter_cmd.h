#pragma once
/* Les ordres de volet tels qu'ils circulent entre l'interface, Home Assistant, les horaires et
 * shutters_cmd / shutters_cmd_synced (shutters.h). Ce sont des valeurs sur le fil (le corps de
 * /api/cmd les porte) : elles se nomment ici une fois. En-tete sans dependance, compile aussi sur le
 * poste (banc des entites, firmware/test/entities). */
#define SH_CMD_UP    "up"     /* ouvrir : monter jusqu'en haut */
#define SH_CMD_DOWN  "down"   /* fermer : descendre jusqu'en bas */
#define SH_CMD_STOP  "stop"   /* arreter le mouvement */
#define SH_CMD_POS   "pos"    /* aller a une position, en % de FERMETURE (0 = ouvert, 100 = ferme) */
