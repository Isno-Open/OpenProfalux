# Banc de la liste des horaires (sched/list)

Le portail affiche et modifie les programmes horaires d'après la liste que le boîtier publie, retenue, sur
`sched/list` : le texte de `GET /api/sched`, fabriqué par la même fonction (`sched_status_json`, dans
`sched_task.c`). Il la renvoie modifiée par `sched/set`, le même JSON que `POST /api/sched`.

Ce banc compile `sched_task.c` **tel quel** sur PC, avec la vraie bibliothèque cJSON. Le peu d'ESP-IDF dont il a
besoin (NVS, verrous, journal) est remplacé par `main/stub/idf_stubs.h` : la NVS accepte tout, les verrous ne
bloquent pas, la tâche des horaires ne tourne pas. Seul le texte produit est testé.

Les textes des horaires (la liste, l'état `sched/state`, les annonces HA des interrupteurs) ne passent plus par un
arbre cJSON : ils s'écrivent au fil de l'eau (`json_out.c`), en deux passes, la longueur puis le texte dans un
tampon à sa juste taille. Mesuré le 2026-12-03 sur l'ATOM (ESP32 sans PSRAM, 30 Ko libres) : l'arbre de la liste de
16 programmes coûtait environ 14 Ko d'un coup, le tas tombait à 16 o et la liste n'était plus publiée. Le texte, lui,
ne doit pas changer d'un octet : `main/reference.c` garde, figée, l'ancienne fabrication par cJSON, et le banc compare
les deux sur des listes tirées au hasard.

```bash
sudo apt-get install -y libcjson-dev
cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -g \
   -fsanitize=address,undefined -fno-sanitize-recover=all \
   -I main/stub -I ../../main -I /usr/include/cjson \
   main/test_main.c main/reference.c ../../main/sched_task.c ../../main/sched.c ../../main/sched_text.c \
   ../../main/json_out.c ../../main/mqtt_rx.c \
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
| T9 | la génération : la même dans la liste et l'état ; une liste sans elle, périmée, ou hors des entiers de 32 bits est refusée sans rien changer ; une liste à jour est acceptée et la fait avancer d'un pas (renvoyée une seconde fois, elle est périmée) ; une commande ciblée aussi ; elle part du tirage du démarrage (`esp_random`, bouchon tout près de 2^32) et passe de 2^32 - 1 à 0 |
| T5 | `sched_status_write` écrit le même texte que l'arbre cJSON d'avant (`reference.c`), plus la génération en dernier champ (le seul changement voulu), à l'octet : liste vide, pire cas, et 5 000 listes tirées au hasard (0 à 16 programmes, cibles de tout octet non nul, contrôles, guillemets, UTF-8 et octets invalides, heure synchronisée ou non, toutes les natures de cible, jours déjà faits) |
| T6 | `sched_state_write` (état `sched/state`, lu par HA), de même (plus la génération), sur 5 000 listes |
| T7 | `sched_ha_switch_write` (annonce HA d'un interrupteur), de même, noms de tout octet |
| T8 | un tampon trop court ne déborde pas : longueur entière rendue, début du texte, zéro final ; un niveau laissé ouvert, fermé de trop ou trop profond rend `JSON_OUT_BAD` |

## Ce qui garantit l'émission

Mesuré le 2026-12-02 : 4 825 o au pire, 2 985 o avec des noms ordinaires de 23 caractères.

La liste ne passe plus par les files d'émission (bornées à 6 Ko chacune) : `publish_sched_list` la publie
directement depuis son texte, connexion par connexion (`mqtt_pub_retained_direct`, `mqtt_bridge.c`), en QoS 0
retenu, et esp-mqtt l'envoie par morceaux de son tampon, sans copie. Mesuré le 2026-12-03 sur l'ATOM : par les
files, elle était copiée trois fois (file différée, puis une copie par connexion), et juste après une reconnexion
la copie ne trouvait plus de bloc libre de 2,8 Ko (« message perdu (openprofalux/sched/list) »). Le broker ne
limite pas la taille des messages. Ce banc vérifie que le texte réel ne dépasse pas `SCHED_STATUS_JSON_MAX`, la
limite de réception ci-dessous.

## Et au retour

Le portail renvoie la liste par `sched/set`. La réception réassemble un message en morceaux jusqu'à `MQTT_RX_MAX`,
posé à `SCHED_STATUS_JSON_MAX` dans `mqtt_bridge.c` : la plus longue liste publiée peut donc revenir telle quelle.
Avant, 4 Ko : le pire cas (4 825 o) aurait été refusé au retour.

Témoins de mutation en CI : abaisser `SCHED_STATUS_JSON_MAX` sous le pire cas mesuré fait échouer ce banc ;
reposer `MQTT_RX_MAX` à 4 096 fait échouer `check_wiring.py`. Retirer l'appel de la seconde passe de
`sched_status_json`, ou l'échappement d'une chaîne dans `json_out.c`, fait échouer ce banc (T0 à T7). Retirer
l'appel qui compare la génération reçue, celui qui la fait avancer, ou son écriture dans la liste, aussi (T9).
