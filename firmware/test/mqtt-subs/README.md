# Reconnexion MQTT sans creux de mémoire

Mesuré le 2026-12-03 sur l'ATOM d'Olivier (M5Stack ATOM Lite, ESP32-PICO sans PSRAM), build de diagnostic
(`test/heapdiag/sdkconfig.heaptrace`, `memstage` dans `main/memprobe.c`) : à chaque reconnexion MQTT, le tas libre
tombait de 16 Ko à 2 Ko pendant les seuls abonnements, puis à 16 o pendant les annonces HA des appareils. Les traces
des allocations du creux montrent des trames en vol, pas des copies en file : tampons d'émission Wi-Fi (1 696 o),
chiffrement de chaque trame (1 532 o), pbufs TCP.

Trois corrections, chacune vérifiée ici :

- **Abonnements regroupés** : les 17 sujets d'une connexion partent en deux ou trois paquets SUBSCRIBE au lieu de 17
  (`mqtt_subs.c`, pur). Les sujets se déclarent une fois dans `mqtt_bridge.c` (`SUBS_COMMON`, puis ceux d'une seule
  connexion).
- **Un lot à la fois** : chaque lot de `pub_bulk` (annonces HA des appareils, piles, entités d'appoint, republication
  vers le cloud) attend que le précédent soit parti et accusé sur les deux connexions (`mqtt_wait_drained`, au plus
  `MQTT_DRAIN_WAIT_MS`).
- **Liste des horaires sans copie** : `sched/list` est publiée depuis son texte (`mqtt_pub_retained_direct`), après
  que l'état est parti.

## Le banc (`main/test_main.c`)

| | Ce qui est vérifié |
|---|---|
| T1 | les abonnements réels d'une connexion cloud (préfixe de 28 o) et locale : chaque sujet une fois, dans l'ordre, avec son préfixe, en 2 à 4 paquets |
| T2 | sujets de 1 à 300 o : aucun paquet ne dépasse `MQTT_SUB_PACKET_MAX` ; un sujet qui ne tient pas seul est refusé |
| T3 | tampon plus petit que le paquet : jamais d'écriture au-delà, refus si un sujet n'y tient pas |
| T4 | au plus `MQTT_SUB_BATCH_MAX` sujets par paquet ; liste vide, début hors bornes |

```sh
cc -std=gnu11 -Wall -Wextra -g -fsanitize=address,undefined -I ../../main main/test_main.c ../../main/mqtt_subs.c -o mqtt_subs_host_test
./mqtt_subs_host_test
python3 check_wiring.py
```

## Le câblage (`check_wiring.py`)

Le banc prouve la règle ; le contrôle prouve qu'elle est appelée. Témoins de mutation en CI (`firmware.yml`, job
`banc-mqtt-subs`) : chaque appel retiré fait échouer le contrôle (abonnements locaux, abonnements cloud, envoi
groupé, attente sur les deux connexions, attente de `pub_bulk`, entités d'appoint hors de `pub_bulk`, liste par les
files, liste sans attendre l'état), et la borne du paquet retirée fait échouer le banc.
