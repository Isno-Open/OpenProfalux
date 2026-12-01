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
    CLOUD_CERTS_UNREAD,    /* un ancien n'a pas pu etre lu (memoire vive) : rien n'est efface ni ecrit */
} cloud_certs_result_t;

/* Les mots du fil de ces resultats, declares une fois (table du firmware, interface, banc). */
#define CLOUD_WORD_SAVED   "saved"
#define CLOUD_WORD_NO_ROOM "no_room"
#define CLOUD_WORD_LOST    "lost"
#define CLOUD_WORD_UNREAD  "no_memory"

/* Les trois emplacements des certificats cloud, dans l'ordre CA, certificat, cle. */
#define CLOUD_CERT_SLOTS 3
extern const char *const CLOUD_CERT_SLOT[CLOUD_CERT_SLOTS];

/* Ce que rend la lecture d'un certificat. ⚠️ Absent et illisible ne se confondent pas : un ancien
 * certificat qu'on n'a pas pu lire (tas plein) serait efface sans copie pour le remettre (revue
 * Codex de la PR #165). */
typedef enum { CERT_READ_OK, CERT_READ_ABSENT, CERT_READ_FAILED } cert_read_t;

/* La memoire ou vivent les certificats, vue comme deux operations : lire (*pem alloue, a liberer,
 * quand CERT_READ_OK) et ecrire (0 si ecrit ; une chaine vide efface). Le firmware branche la
 * NVS, le banc de test une memoire de taille bornee. */
typedef struct {
    void *ctx;
    cert_read_t (*read)(void *ctx, const char *slot, char **pem);
    int         (*write)(void *ctx, const char *slot, const char *pem);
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
 * un seul echoue, les neufs partiels sont effaces et les anciens remis : l'identite d'avant survit.
 * Un ancien qu'on ne peut pas lire arrete tout AVANT le moindre effacement (CLOUD_CERTS_UNREAD). */
cloud_certs_result_t cloud_store_certs(const cloud_cert_store_t *store,
                                       const char *ca, const char *cert, const char *key);

/* La meme regle pour n emplacements quelconques (n <= 3) : les certificats du MQTT local passent
 * aussi par la (mesure du 2026-12-01 : une CA locale de 1 123 o ne remplacait pas l'ancienne de
 * 1 759 o, NVS a 11 entrees libres, et l'enregistrement repondait ok). Une chaine vide efface. */
cloud_certs_result_t certs_replace(const cloud_cert_store_t *store, const char *const *slots,
                                   const char *const *fresh, int n);

/* Le mot du fil pour un resultat (journal, reponse de /api/cloud/pair). */
const char *cloud_certs_word(cloud_certs_result_t r);
