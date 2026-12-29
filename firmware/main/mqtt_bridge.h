/*
 * MQTT API - OpenProfalux
 *
 * Topics (le pilotage passe par le modele cover dans shutters.c) :
 *   openprofalux/cover/{slug}/set          [sub]  → "OPEN"|"CLOSE"|"STOP"
 *   openprofalux/cover/{slug}/set_position [sub]  → 0..100 (% d'ouverture)
 *   openprofalux/cover/{slug}/state|position [pub, retained]
 *   openprofalux/listen/set|state          [sub/pub] → switch "Ecoute RF permanente"
 *   openprofalux/frames/last|log/{slot}    [pub, retained] → trames captees
 *   openprofalux/ota/pull                  [sub]  → URL .bin (HTTPS)
 *   openprofalux/{device}/state            [pub]  → heartbeat {"last_cmd","rssi","free_heap"}
 *   openprofalux/{device}/status           [pub, retained] → LWT "online"/"offline"
 *   openprofalux/system/status             [pub, retained] → {"fw","target","free_heap"}
 *
 * HA MQTT Discovery : cover entities + switch/capteur publies par shutters.c
 */
#ifndef MQTT_BRIDGE_H
#define MQTT_BRIDGE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Bornes de l'emission (voir mqtt_bridge.c). Un topic, cloud compris (prefixe par le device_id), tient en
 * MQTT_TOPIC_MAX octets, zero final compris. La file d'envoi de chaque connexion garde au plus MQTT_OUTBOX_BUDGET
 * octets de copies (topic et contenu) : un message plus gros n'y entre jamais, il serait perdu a chaque envoi. Les
 * gros messages retenus (liste des horaires, shutters.c) se verifient contre elles a la compilation. */
#define MQTT_TOPIC_MAX      192
#define MQTT_OUTBOX_BUDGET 6144

int  mqtt_bridge_start(const char *broker_uri, const char *client_id, const char *user, const char *pass);
void mqtt_bridge_stop(void);

/* ── Connexion CLOUD additive (broker ISNO en mqtts mTLS), EN PLUS du local, qui reste INTACT. ──
 * Un 2e client MQTT. Les topics cloud sont prefixes par le device_id (openprofalux/{device_id}/...)
 * pour coller a l'ACL du broker. La publication des volets (mqtt_pub_*) part automatiquement sur les
 * DEUX connexions, avec le prefixe pose cote cloud ; les commandes cloud recues sont ramenees a la
 * forme locale et traitees par le meme chemin. cloud_uri vide => cloud non demarre (local seul).
 * Certificats cloud via mqtt_cert_write avec which = "cloud_ca" | "cloud_cert" | "cloud_key". */
int  mqtt_cloud_start(const char *cloud_uri, const char *device_id);
void mqtt_cloud_stop(void);
bool mqtt_cloud_is_connected(void);
/* Demandes faites depuis le serveur web : executees par une tache dediee, jamais dans le
 * gestionnaire HTTP (l'arret d'un client y figeait le serveur). false = demande refusee. */
bool mqtt_cloud_request_start(const char *cloud_uri, const char *device_id);
bool mqtt_cloud_request_stop(void);
/* Comme stop, mais annonce « oublie » : le portail retire le boitier du compte (POST /api/cloud/forget). */
bool mqtt_cloud_request_forget(void);
/* Oubli complet du cloud : annonce « oublie », arret, certificats et configuration effaces. Depuis
 * l'interface (POST /api/cloud/forget) ou sur ordre du portail (boitier retire de son compte). */
void mqtt_cloud_forget_all(void);
/* Mise a jour : met le cloud en pause (memoire), sans rien enregistrer ni annoncer ; true si
 * l'appelant le tient, et doit alors le rendre UNE fois par mqtt_cloud_resume. Plusieurs peuvent le tenir : il ne
 * reprend qu'au dernier (cloud_hold.h). Apres un redemarrage, il repart seul. */
bool mqtt_cloud_pause(void);
/* Publie vers le cloud SEUL (topic local reecrit), si actif. Rend MQTT_PUB_QUEUED, MQTT_PUB_OFFLINE ou MQTT_PUB_LOST. */
int mqtt_pub_cloud(const char *topic, const char *payload, int qos, int retain);
/* Millisecondes depuis la derniere connexion du cloud ; UINT32_MAX si deconnecte ou jamais connecte. */
uint32_t mqtt_cloud_connected_age_ms(void);
void mqtt_cloud_resume(void);

/* Une connexion TLS de passage (verification GitHub, liste des cartes Click) : le tour de poignee de main,
 * PUIS la pause du cloud, dont la liaison tient ~25 Ko. Mesure du 2026-12-29 sur une Super (deux radios, ecran,
 * cloud actif) : une seule de ces connexions faisait tomber la memoire libre de 30 Ko a 668 o, et a 348 o en
 * 0.2.24, ou une mise a jour par fichier etait alors refusee. Le tour d'abord : ainsi le cloud qui repart attend
 * que la connexion suivante ait rendu le sien. */
typedef struct { bool turn, paused; } tls_guest_t;
tls_guest_t tls_guest_begin(void);
void tls_guest_end(tls_guest_t guest);
/* Nom donne au boitier sur le portail (cle NVS « cloud_name », cfg) : 60 caracteres UTF-8 au plus. */
#define CLOUD_NAME_NVS_KEY "cloud_name"
#define CLOUD_NAME_MAX     244   /* 60 caracteres de 4 octets au plus, et le zero final */
/* Republie « online » sur les connexions etablies (battement : filet contre un ancien testament). */
void mqtt_pub_presence(void);

/* Certificats TLS pour mqtts, stockes en SPIFFS (partition storage, 960 Ko) et non en
 * NVS : la NVS de 16 Ko est deja trop juste pour la config des volets, exactement comme
 * pour le ring de trames. which = "ca" (autorite du broker) | "cert" (client) | "key"
 * (cle privee client). mqtt_bridge_start lit ces fichiers tout seul quand l'URI est en
 * mqtts://. Ecrit le PEM tel quel ; longueur 0 efface le certificat. */
int    mqtt_cert_write(const char *which, const char *pem);
/* Lit un certificat PEM dans *pem (alloue, termine par \0, a liberer) : 0 lu, 1 absent, -1 illisible
 * (lecture NVS ou memoire vive en echec). Absent et illisible ne se confondent pas. */
int    mqtt_cert_load(const char *which, char **pem);
/* Efface les certificats du MQTT local (CA, client, cle) si l'URI n'est pas en TLS : ils ne
 * servent a rien et prennent la place dont un appairage cloud a besoin. Appele au demarrage et a
 * chaque enregistrement de la configuration MQTT. */
void   mqtt_local_certs_drop_if_unused(const char *uri);
/* Les emplacements des certificats du MQTT local, dans l'ordre CA, certificat client, cle. */
#define MQTT_LOCAL_CERT_SLOTS 3
enum { MQTT_LOCAL_CA, MQTT_LOCAL_CERT, MQTT_LOCAL_KEY };
extern const char *const MQTT_LOCAL_CERT_SLOT[MQTT_LOCAL_CERT_SLOTS];
size_t mqtt_cert_len(const char *which);

/* Issue d'une publication : deposee dans la file d'envoi, connexion absente (elle republie tout a son retour),
 * ou perdue alors que la connexion est la (memoire, file pleine) : celle-la, l'emetteur peut la retenter. */
#define MQTT_PUB_QUEUED   0
#define MQTT_PUB_OFFLINE -1
#define MQTT_PUB_LOST    -2

/* Publish */
int  mqtt_pub_state(const char *device_name, const char *json);
int  mqtt_pub_system_status(void);
/* Publish générique (topic libre). qos/retain passés tels quels. Vers le broker local et le cloud : MQTT_PUB_LOST
 * si l'un des deux l'a perdu, sinon l'issue du local (MQTT_PUB_QUEUED, MQTT_PUB_OFFLINE). */
int  mqtt_pub_raw(const char *topic, const char *payload, int qos, int retain);
/* Publie un message RETENU en QoS 0, directement depuis payload, sans aucune copie (ni file differee, ni file
 * d'envoi par connexion) : vers le broker local et le cloud, ou le cloud seul. Pour les gros messages (liste des
 * horaires, 2,8 Ko pour 16 programmes) : passes par les files, ils etaient copies trois fois (file differee, puis
 * une copie par connexion), et la copie manquait de memoire juste apres une reconnexion (mesure du 2026-12-03 sur
 * l'ATOM : « message perdu (openprofalux/sched/list) » a chaque reconnexion, sans plus grand bloc libre de 3 Ko).
 * Jamais depuis une tache esp-mqtt (verrous croises, voir mqtt_bridge.c) ni sous le LOCK des volets. Rend
 * MQTT_PUB_LOST si une connexion etablie l'a perdu, sinon MQTT_PUB_QUEUED (envoye) ou MQTT_PUB_OFFLINE. */
int mqtt_pub_retained_direct(const char *topic, const char *payload, bool cloud_only);
/* Attend, au plus timeout_ms, que les deux connexions (locale et cloud) aient tout envoye : leur file vide, aucune
 * publication en cours, et plus rien dans la file d'esp-mqtt (QoS 1 en attente d'accuse du broker). Vrai si c'est le
 * cas (une connexion absente n'a rien en route), faux au bout du delai. Pour qui publie en rafale (annonces HA des
 * appareils et des horaires, republication vers le cloud) : chaque lot attend que le precedent soit parti et accuse.
 * Mesure du 2026-12-03 sur l'ATOM (memstage) : ce qui manque au tas pendant une rafale, ce ne sont pas les copies
 * en file (2 Ko au plus) mais les trames en vol, chacune avec son tampon d'emission Wi-Fi (1 696 o), son
 * chiffrement (1 532 o) et ses pbufs TCP ; attendre l'accuse, c'est attendre qu'elles soient rendues. */
bool mqtt_wait_drained(uint32_t timeout_ms);
/* Attente d'un lot, au plus : au-dela de l'accuse d'un message par un Wi-Fi lent (300 ms de RTT mesures sur
 * l'ATOM, et les retransmissions TCP de 1 s). Passe le delai, l'emetteur publie quand meme. */
#define MQTT_DRAIN_WAIT_MS 3000
/* Build de diagnostic : taille reelle des files (esp-mqtt et envoi) dans le journal. Vide sinon. */
void mqtt_diag_outbox_log(void);
/* Pile restee libre au plus bas (octets) des taches d'envoi par file. */
uint32_t mqtt_outbox_stack_free(void);
/* Coupures du cloud (connecte -> deconnecte) et erreurs de connexion, depuis le demarrage. */
uint32_t mqtt_cloud_drops(void);
uint32_t mqtt_cloud_errors(void);

/* Callback registered by main - dispatched based on topic */
typedef struct {
    void (*on_message)(const char *topic, const char *data, int len); /* cover HA : openprofalux/cover/# */
    void (*on_ota_pull)(const char *url);                             /* openprofalux/ota/pull */
    void (*on_connected)(void);                                       /* broker connecte : publier la decouverte */
    void (*on_disconnected)(void);                                    /* broker perdu : statut hors ligne */
    void (*on_cloud_connected)(void);                                 /* cloud connecte : republier l'etat des appareils */
    char *(*export_backup)(void);                                     /* sauvegarde demandee par le portail : JSON a liberer, NULL si echec */
} mqtt_handlers_t;

/* Le message local en cours de traitement est-il un message CONSERVE, donc d'age inconnu ? A lire dans on_message. */
bool mqtt_rx_retained(void);

int  mqtt_bridge_set_handlers(const mqtt_handlers_t *h);

#endif
