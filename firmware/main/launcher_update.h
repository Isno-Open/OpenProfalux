#pragma once
/* La mise a jour par le launcher ISNO.
 *
 * Sur une carte ISNO, le firmware n'a qu'un emplacement et ne peut pas s'ecrire par-dessus lui-meme (ota_by_launcher,
 * ota.h). « Mettre a jour » depose alors une demande et rend la main au launcher, qui prend la derniere image au hub,
 * l'installe et relance. Le contrat appartient au launcher (son isno_core/update_request.h, decrit dans
 * docs/MISE-A-JOUR-SUR-DEMANDE.md) ; les noms ci-dessous en sont la copie, ce sont des valeurs sur le fil. */
#include <stdbool.h>
#include "esp_err.h"

#define LAUNCHER_UPDATE_NS       "isno_update"
#define LAUNCHER_UPDATE_KEY_CAN  "can"
#define LAUNCHER_UPDATE_KEY_SLUG "slug"
#define LAUNCHER_UPDATE_KEY_TRY  "try"
#define LAUNCHER_UPDATE_CONTRACT 1
/* La note de demarrage du launcher (partition data) : effacee, la carte repart toujours sur lui. */
#define LAUNCHER_NOTE_SUBTYPE    0x42

/* Ce launcher sait-il mettre a jour sur demande ? Faux : launcher anterieur, ou carte sans launcher. */
bool launcher_update_offered(void);
/* Depose la demande pour ce projet du catalogue et rend la main. Ne redemarre PAS : a l'appelant de le faire, une fois
 * sa reponse partie. Rien n'est change si la demande ne peut pas s'ecrire. */
esp_err_t launcher_update_request(const char *slug);
