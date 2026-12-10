#pragma once
/* improv_codec : le protocole Improv Wi-Fi sur liaison serie, cote appareil.
 *
 * C'est ce que parle l'outil de la page d'installation (ESP Web Tools) : une fois le firmware
 * ecrit, il demande a la carte qui elle est, lui propose la liste des reseaux, lui envoie le
 * Wi-Fi, et affiche l'adresse qu'elle rend. Specification : https://www.improv-wifi.com/serial/ ;
 * les deux points qu'elle ne fixe pas (fin de paquet, sommes) sont pris dans le client de
 * reference @improv-wifi/serial-sdk 3.0.0, celui que la page embarque.
 *
 * Un paquet : « IMPROV », version (1), type, longueur, donnees, somme. La somme est l'octet de
 * poids faible de l'addition de tous les octets qui la precedent. Le client termine ses paquets
 * par un saut de ligne ; il reconnait les notres parce qu'ils COMMENCENT une ligne, d'ou le saut
 * de ligne ecrit avant et apres chacun (improv_frame).
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC, cf firmware/test/improv.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Valeurs du protocole, sur le fil. */
typedef enum { IMPROV_TYPE_STATE = 0x01, IMPROV_TYPE_ERROR = 0x02, IMPROV_TYPE_RPC = 0x03, IMPROV_TYPE_RESULT = 0x04 } improv_type_t;
typedef enum { IMPROV_STATE_STOPPED = 0x00, IMPROV_STATE_READY = 0x02, IMPROV_STATE_PROVISIONING = 0x03, IMPROV_STATE_PROVISIONED = 0x04 } improv_state_t;
typedef enum { IMPROV_ERR_NONE = 0x00, IMPROV_ERR_INVALID_RPC = 0x01, IMPROV_ERR_UNKNOWN_RPC = 0x02,
               IMPROV_ERR_UNABLE_TO_CONNECT = 0x03, IMPROV_ERR_UNKNOWN = 0xFF } improv_error_t;
typedef enum { IMPROV_CMD_WIFI_SETTINGS = 0x01, IMPROV_CMD_GET_STATE = 0x02, IMPROV_CMD_DEVICE_INFO = 0x03,
               IMPROV_CMD_SCAN = 0x04 } improv_cmd_t;

/* Reponse du balayage des reseaux a la question « faut-il une clef ? ». */
#define IMPROV_AUTH_YES "YES"
#define IMPROV_AUTH_NO  "NO"

#define IMPROV_DATA_MAX   255                       /* la longueur tient sur un octet */
#define IMPROV_FRAME_MAX  (1 + 9 + IMPROV_DATA_MAX + 1 + 1)   /* saut, entete, donnees, somme, saut */

/* ---- Reception : un octet a la fois ------------------------------------------------------- */

typedef struct {
    uint8_t buf[9 + IMPROV_DATA_MAX + 1];
    size_t  n;
} improv_parser_t;

typedef enum {
    IMPROV_RX_NONE = 0,   /* rien de complet : continuer a nourrir */
    IMPROV_RX_COMMAND,    /* une commande RPC complete et valide est disponible */
    IMPROV_RX_BAD,        /* paquet Improv recu mais faux (somme, version, forme) : repondre INVALID_RPC */
} improv_rx_t;

typedef struct {
    uint8_t        cmd;       /* improv_cmd_t, ou une valeur inconnue */
    const uint8_t *data;      /* donnees de la commande, dans le tampon du parseur */
    uint8_t        len;
} improv_command_t;

void improv_parser_init(improv_parser_t *p);
/* Nourrit le parseur. Tout ce qui n'est pas un paquet Improv (journal, frappe au clavier) est
 * ignore en silence. `out` n'est rempli que pour IMPROV_RX_COMMAND, et reste valable jusqu'a
 * l'octet suivant. */
improv_rx_t improv_parser_feed(improv_parser_t *p, uint8_t byte, improv_command_t *out);

/* Les deux chaines de « send Wi-Fi settings » : [len][ssid][len][pass]. false si la forme est
 * fausse ou si une chaine ne tient pas dans son tampon (jamais tronquee). */
bool improv_parse_wifi(const improv_command_t *c, char *ssid, size_t ssid_cap, char *pass, size_t pass_cap);

/* ---- Emission : chaque fonction rend la longueur ecrite dans `out`, 0 si ca ne tient pas --- */

size_t improv_frame_state(uint8_t *out, size_t cap, improv_state_t state);
size_t improv_frame_error(uint8_t *out, size_t cap, improv_error_t error);
/* Resultat d'une commande : une liste de chaines (eventuellement vide, c'est la fin d'un balayage). */
size_t improv_frame_result(uint8_t *out, size_t cap, uint8_t cmd, const char *const *strings, size_t count);
