#pragma once
/* Décisions du cloud sorties des handlers pour être testables sur PC (unités PURES, aucune
 * dépendance ESP-IDF) : cf firmware/test/cloud-enroll.
 *  - cloud_bundle_ok : le bundle reçu à l'appairage est-il exploitable (pas de provisioning à
 *    moitié fait) ? Utilisé par le handler /api/cloud/pair.
 *  - cloud_want       : le cloud doit-il tourner ? Utilisé au boot ET par /api/cloud/toggle. */
#include <stdbool.h>

/* Vrai si les cinq champs du bundle d'enrôlement sont présents ET non vides. */
bool cloud_bundle_ok(const char *device_id, const char *broker_url,
                     const char *ca, const char *cert, const char *key);

/* Vrai si le cloud doit être actif : Wi-Fi up, URL broker posée, et interrupteur (cloud_on) actif. */
bool cloud_want(bool wifi_up, const char *cloud_uri, bool cloud_on);

/* Ce que vaut l'enregistrement des certificats d'un nouvel appairage. Vocabulaire du journal et
 * de l'interface (voir cloud_certs_word). */
typedef enum {
    CLOUD_CERTS_SAVED,     /* les trois certificats neufs sont en memoire */
    CLOUD_CERTS_REFUSED,   /* pas la place : rien de neuf, les anciens sont remis, l'identite d'avant reste */
    CLOUD_CERTS_LOST,      /* pas la place, et les anciens n'ont pas pu etre remis : plus d'identite */
} cloud_certs_result_t;

/* Les trois emplacements des certificats cloud, dans l'ordre CA, certificat, cle. */
#define CLOUD_CERT_SLOTS 3
extern const char *const CLOUD_CERT_SLOT[CLOUD_CERT_SLOTS];

/* La memoire ou vivent les certificats, vue comme deux operations : lire (PEM alloue, a liberer,
 * NULL si absent) et ecrire (0 si ecrit ; une chaine vide efface). Le firmware branche la NVS,
 * le banc de test une memoire de taille bornee. */
typedef struct {
    void *ctx;
    char *(*read)(void *ctx, const char *slot);
    int   (*write)(void *ctx, const char *slot, const char *pem);
} cloud_cert_store_t;

/* Remplace les certificats cloud par ceux d'un nouvel appairage, en tout ou rien.
 *
 * Mesure du 2026-12-01 sur l'ATOM : 31 entrees NVS libres, quand les trois PEM neufs en demandent
 * environ 130. La NVS ecrit la nouvelle valeur AVANT d'effacer l'ancienne : par-dessus les anciens
 * certificats, l'ecriture echouait sans bruit, le boitier prenait le nouvel identifiant et se
 * presentait avec l'ancien certificat (ou sans aucun sur un boitier neuf : « Protocol error » au
 * broker toutes les 16 s, sans fin).
 *
 * D'ou l'ordre : garder les anciens en RAM, les effacer pour faire la place, ecrire les neufs. Si
 * un seul echoue, les neufs partiels sont effaces et les anciens remis : l'identite d'avant survit. */
cloud_certs_result_t cloud_store_certs(const cloud_cert_store_t *store,
                                       const char *ca, const char *cert, const char *key);

/* Le mot du fil pour un resultat (journal, reponse de /api/cloud/pair). */
const char *cloud_certs_word(cloud_certs_result_t r);
