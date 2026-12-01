/* Appairage cloud « a la Netflix » (autorisation d'appareil, RFC 8628), cote boitier.
 *
 * Le boitier demande un code au portail (POST <serveur>/api/device/start), l'interface locale affiche
 * le QR code et le code court ; l'utilisateur scanne avec son telephone (ou saisit le code sur
 * <serveur>/lier) et confirme depuis son compte. Pendant ce temps une tache interroge le portail
 * (POST /api/device/poll) ; une fois confirme, le portail rend le certificat UNE fois : le boitier
 * l'enregistre et demarre le cloud, comme l'appairage par code (/api/cloud/pair).
 * Cote portail : OpenCloudApp, web/src/routes/api/device/{start,poll,approve}. */
#ifndef CLOUD_GRANT_H
#define CLOUD_GRANT_H
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "cloud_enroll.h"   /* cloud_cert_store_t */

/* Famille de ce firmware pour le portail (champ firmware des boitiers) : le plugin qui sait le lire. */
#define CLOUD_FAMILY "openprofalux"

/* Etat d'un appairage en cours, lu par l'interface (GET /api/cloud/grant). Vocabulaire sur le fil. */
typedef enum { GRANT_IDLE, GRANT_PENDING, GRANT_READY, GRANT_EXPIRED, GRANT_DENIED, GRANT_ERROR, GRANT_NO_ROOM } grant_state_t;

/* Commence un appairage (remplace celui en cours) : rend 0 et remplit le JSON a renvoyer a
 * l'interface ({user_code, uri, expires_in}), ou un code HTTP du portail / -1 en cas d'echec. */
int cloud_grant_start(const char *server, char *out, size_t len);

/* Etat courant en JSON : {"state":"pending","user_code":"...","uri":"...","device_id":"..."} */
void cloud_grant_status(char *out, size_t len);

/* Issue de l'enregistrement d'un paquet d'enrolement. Mot du fil : cloud_apply_word. */
typedef enum {
    CLOUD_APPLY_OK,          /* certificats ecrits, configuration posee, client demarre */
    CLOUD_APPLY_INCOMPLETE,  /* paquet incomplet : rien n'est touche */
    CLOUD_APPLY_NO_ROOM,     /* memoire de reglages pleine : rien n'est touche, l'appairage d'avant reste */
    CLOUD_APPLY_LOST,        /* memoire pleine et anciens certificats perdus : le cloud est oublie */
    CLOUD_APPLY_NO_MEMORY,   /* memoire vive insuffisante pour copier les anciens : rien n'est touche */
} cloud_apply_t;
const char *cloud_apply_word(cloud_apply_t r);

/* Enregistre le paquet d'enrolement rendu par le portail (device_id, broker_url, ca, cert, key),
 * en tout ou rien (cloud_store_certs) : la configuration cloud n'est posee, et le client
 * demarre, que si les trois certificats sont ecrits. Partage avec /api/cloud/pair. Rend le
 * device_id dans dev quand c'est CLOUD_APPLY_OK. */
cloud_apply_t cloud_apply_bundle(cJSON *bundle, char *dev, size_t dev_len);

/* Les certificats en NVS vus par cloud_store_certs et certs_replace (cloud et MQTT local). */
const cloud_cert_store_t *nvs_cert_store(void);

/* POST JSON vers url (TLS par le bundle de certificats) : rend le statut HTTP et la reponse
 * (*resp, a liberer, NULL si rien), ou 0 si la connexion a echoue. */
int cloud_http_post(const char *url, const char *payload, char **resp);

#endif
