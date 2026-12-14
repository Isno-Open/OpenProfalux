#pragma once
/* mqtt_rx : reassemblage d'un message MQTT recu en plusieurs morceaux.
 *
 * esp-mqtt livre un message plus grand que son tampon (1 Ko par defaut) en plusieurs evenements DATA : seul le
 * premier porte le topic, les suivants n'ont que leur position (current_data_offset) dans le total
 * (total_data_len). Traiter chaque morceau comme un message entier envoyait un JSON coupe au gestionnaire, et les
 * morceaux suivants, sans topic, nulle part. C'est le cas de la liste des horaires (sched/set, environ 2 Ko pour 16
 * programmes). Plutot que de grossir le tampon de chaque client pour tous les messages, on reassemble ici, sur le
 * tas, seulement ce qui arrive en morceaux et dans la limite donnee.
 *
 * Unite PURE (aucune dependance ESP-IDF) : testee sur PC, cf firmware/test/sched. */
#include <stdbool.h>
#include <stddef.h>

#define MQTT_RX_TOPIC_LEN 192   /* plus long topic reassemble (celui du cloud, base comprise) */

typedef struct {
    char *buf;                        /* message en cours de reassemblage (sur le tas), NULL sinon */
    char *topic;                      /* son topic (sur le tas) : rien n'est reserve tant qu'aucun message n'est decoupe */
    int   total, got;                 /* taille annoncee, octets recus */
    bool  skipping;                   /* message trop grand ou sans memoire : ses morceaux sont ignores */
} mqtt_rx_t;

typedef enum {
    MQTT_RX_PASS,   /* message entier en un seul morceau : le traiter tel quel (topic, data d'origine) */
    MQTT_RX_WAIT,   /* morceau garde, le message n'est pas complet */
    MQTT_RX_DONE,   /* message complet : a->topic, a->buf, a->total ; liberer ensuite par mqtt_rx_release */
    MQTT_RX_DROP,   /* morceau ignore (trop grand, sans memoire, morceau orphelin ou incoherent) */
} mqtt_rx_rc_t;

/* Un evenement DATA. offset, total : current_data_offset, total_data_len. max : plus grand message reassemble. */
mqtt_rx_rc_t mqtt_rx_feed(mqtt_rx_t *a, const char *topic, int tlen, const char *data, int dlen,
                          int offset, int total, int max);

/* Libere le message reassemble (apres MQTT_RX_DONE) ou en cours (deconnexion). */
void mqtt_rx_release(mqtt_rx_t *a);
