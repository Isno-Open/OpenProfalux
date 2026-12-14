#pragma once
#include <stdbool.h>

/* Politique TLS pour mqtts, extraite de mqtt_bridge.c pour etre testable en hote
 * (sans esp-mqtt). Voir firmware/test/mqtt-tls/. */

/* Le seul schema TLS du MQTT local que le firmware utilise. */
#define MQTT_TLS_SCHEME "mqtts://"

/* L'URI du broker local est-elle en TLS ? Sinon ses certificats (CA, client, cle) ne servent a
 * rien, et ils occupent la NVS de 16 Ko : environ 36 entrees pour une seule CA, mesure du
 * 2026-12-01 sur un ATOM passe en mqtt:// qui n'avait plus que 31 entrees libres. */
bool mqtt_uri_is_tls(const char *uri);

/* L'hote de l'URI est-il une IPv4 litterale (ex. mqtts://192.168.1.10:8883) ? */
bool mqtt_host_is_ipv4(const char *uri);

/* Faut-il lever le controle du nom (CN) du certificat du broker ?
 * Oui seulement si le broker est joint par IP ET qu'un CA prive est fourni : l'utilisateur
 * maitrise alors l'emission, le risque se limite a ses propres certificats. Avec le bundle
 * public (has_ca = false) on garde le controle, sinon n'importe quel certificat public
 * usurperait un broker joint par IP. */
bool mqtt_tls_skip_cn(const char *uri, bool has_ca);
