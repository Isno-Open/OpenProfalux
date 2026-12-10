# Banc de test du protocole Improv série

Teste `improv_codec.c`, compilé **tel quel**, sur PC. C'est le protocole que parle l'outil
de la page d'installation (ESP Web Tools) pour donner le Wi-Fi à la carte par son câble USB.

```bash
cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
   -I main -I ../../main main/test_main.c ../../main/improv_codec.c -o improv_host_test
./improv_host_test
```

Les paquets « du client » sont fabriqués comme `@improv-wifi/serial-sdk` 3.0.0 les fabrique,
et les nôtres sont relus comme il les relit : c'est ce client que la page embarque.

| Test | Attendu |
|---|---|
| T1 | la demande d'état, octet pour octet celle de la spécification |
| T2 | le Wi-Fi de l'exemple de la spécification, lu exactement |
| T3 | réseau ouvert ; 32 et 64 caractères passent entiers ; 33 et 65 sont refusés |
| T4 | formes fausses : longueur qui déborde, octets en trop, zéro caché dans une chaîne |
| T5 | le journal et le bruit autour d'un paquet ne le cachent pas |
| T6 | somme fausse, version inconnue, longueur incohérente : signalés, pas exécutés, et le parseur se remet |
| T7 | une commande inconnue est transmise à l'appelant, qui la refuse |
| T8 | nos paquets sont reconnus par le client, même collés à une ligne de journal |
| T9 | les quatre chaînes des informations de l'appareil, dans l'ordre du protocole |
| T10 | liste vide, adresse rendue, liste trop longue refusée plutôt que tronquée |

## Ce que le banc ne couvre pas

Le branchement dans le firmware (`improv_serial.c`) : lecture du port série, balayage des
réseaux, rangement du Wi-Fi, redémarrage, réponse au démarrage suivant. Il s'essaie sur une
carte, avec la page d'installation.

## Liaisons servies

| Carte | Liaison | État |
|---|---|---|
| à convertisseur USB-série (ESP32 classique : ATOM Lite, D1 mini, DevKit, ESP32-POE) | UART0 | servie |
| USB de la puce (ESP32-S3, ESP32-C3 sans convertisseur : Super, XIAO, Nano ESP32, T-Embed) | USB Serial/JTAG | à faire : la console y écrit sans pilote, la lecture demande d'en poser un et n'a été essayée sur aucune carte |
