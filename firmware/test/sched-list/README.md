# Banc de la liste des horaires (sched/list)

Le portail affiche et modifie les programmes horaires d'après la liste que le boîtier publie, retenue, sur
`sched/list` : le texte de `GET /api/sched`, fabriqué par la même fonction (`sched_status_json`, dans
`sched_task.c`). Il la renvoie modifiée par `sched/set`, le même JSON que `POST /api/sched`.

Ce banc compile `sched_task.c` **tel quel** sur PC, avec la vraie bibliothèque cJSON. Le peu d'ESP-IDF dont il a
besoin (NVS, verrous, journal) est remplacé par `main/stub/idf_stubs.h` : la NVS accepte tout, les verrous ne
bloquent pas, la tâche des horaires ne tourne pas. Seul le texte produit est testé.

```bash
sudo apt-get install -y libcjson-dev
cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -g \
   -fsanitize=address,undefined -fno-sanitize-recover=all \
   -I main/stub -I ../../main -I /usr/include/cjson \
   main/test_main.c ../../main/sched_task.c ../../main/sched.c ../../main/sched_text.c ../../main/mqtt_rx.c \
   -lcjson -o sched_list_host_test
./sched_list_host_test
```

| Test | Attendu |
|---|---|
| T0 | pire cas : 16 programmes actifs tous les jours, chaque champ à sa plus longue écriture, cibles de 23 caractères de contrôle (6 octets chacun une fois échappés) ; le texte les porte tous, avec heure du jour, état et prochain déclenchement |
| T1 | ce pire cas tient sous `SCHED_STATUS_JSON_MAX` (`sched.h`) |
| T2 | la liste publiée, renvoyée telle quelle par `sched/set`, arrive en morceaux de 1 Ko (tampon d'esp-mqtt) : `mqtt_rx` la réassemble entière dans la limite `SCHED_STATUS_JSON_MAX` (celle de `MQTT_RX_MAX`, que `check_wiring.py` vérifie), puis elle est acceptée et ses programmes restent identiques (les champs calculés sont ignorés) |
| T3 | des noms de volets ordinaires donnent un texte plus court que le pire cas |
| T4 | sans programme : liste vide, limites présentes |

## Ce qui garantit l'émission

Mesuré le 2026-12-02 : 4 825 o au pire, 2 985 o avec des noms ordinaires de 23 caractères.

La chaîne d'émission a deux files bornées, et un message qui ne tient pas dans l'une d'elles est perdu à chaque
envoi : la file différée de `shutters.c` (`PUB_DEFER_BUDGET`, 6 Ko) et la file d'envoi de chaque connexion
(`MQTT_OUTBOX_BUDGET`, 6 Ko, `mqtt_bridge.h`). `shutters.c` vérifie à la compilation que `SCHED_STATUS_JSON_MAX`,
plus le topic le plus long (`MQTT_TOPIC_MAX`) et les surcoûts de chaque file, y entre. Ce banc vérifie que le texte
réel ne dépasse pas `SCHED_STATUS_JSON_MAX`. Au-delà des files, esp-mqtt envoie un message plus grand que son tampon
par morceaux (QoS 0, sans copie), et le broker ne limite pas la taille des messages.

## Et au retour

Le portail renvoie la liste par `sched/set`. La réception réassemble un message en morceaux jusqu'à `MQTT_RX_MAX`,
posé à `SCHED_STATUS_JSON_MAX` dans `mqtt_bridge.c` : la plus longue liste publiée peut donc revenir telle quelle.
Avant, 4 Ko : le pire cas (4 825 o) aurait été refusé au retour.

Témoins de mutation en CI : abaisser `SCHED_STATUS_JSON_MAX` sous le pire cas mesuré fait échouer ce banc ;
reposer `MQTT_RX_MAX` à 4 096 fait échouer `check_wiring.py`.
