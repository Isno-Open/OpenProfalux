#ifndef MQTT_SUBS_H
#define MQTT_SUBS_H
/* Abonnements regroupes en quelques paquets SUBSCRIBE (unite pure, testee sur PC : firmware/test/mqtt-subs).
 *
 * Pourquoi : un abonnement par paquet, c'etait 17 trames Wi-Fi d'affilee a chaque connexion, chacune avec son
 * tampon d'emission (1 696 o) et son chiffrement (1 532 o), plus les retenus que le broker renvoie aussitot. Mesure
 * du 2026-12-03 sur l'ATOM (build de diagnostic, memstage) : le tas libre tombait de 16 a 2 Ko pendant les seuls
 * abonnements d'une reconnexion. Regroupes, ils tiennent en deux ou trois paquets.
 *
 * Un paquet porte, pour chaque sujet, sa longueur (2 o), le sujet et sa QoS (1 o) : au plus MQTT_SUB_PACKET_MAX
 * octets de sujets, sous le tampon d'esp-mqtt (1 024 o par defaut), et assez petit pour la pile des taches
 * esp-mqtt, ou il est compose. */
#include <stddef.h>

#define MQTT_SUB_PACKET_MAX 384   /* octets de sujets par paquet SUBSCRIBE (longueur, sujet, QoS) */
#define MQTT_SUB_BATCH_MAX   16   /* sujets par paquet au plus */
#define MQTT_SUB_WIRE(len)   ((len) + 3)   /* un sujet dans le paquet : 2 o de longueur, le sujet, 1 o de QoS */

/* Compose le paquet qui commence au sujet `from` : chaque sujet = prefix + suffix[i], ecrit dans buf (cap octets,
 * zero final compris), out[k] pointe dessus. Prend autant de sujets qu'en tiennent MQTT_SUB_PACKET_MAX octets et
 * out_max places, toujours au moins un. Rend l'indice du premier sujet du paquet suivant (count = fini), *packed le
 * nombre de sujets du paquet ; -1 si un sujet ne tient pas seul (buf trop petit ou paquet depasse). */
int mqtt_sub_pack(const char *prefix, const char *const *suffix, int count, int from,
                  char *buf, size_t cap, const char **out, int out_max, int *packed);
#endif
