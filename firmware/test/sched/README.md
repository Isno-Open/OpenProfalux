# Banc de test de la programmation horaire

Teste `sched.c`, compilé **tel quel**, sur PC. Un programme vise un volet, une centrale ou une zone (jamais un portail) à une
heure locale, certains jours. En simulation de présence, son heure est décalée chaque jour d'un écart tiré
au hasard, mais stable pour un jour, un programme et un boîtier donnés (graine secrète propre au boîtier, voir plus
bas). L'unité est **pure** (aucune dépendance ESP-IDF), un simple `gcc`/`clang` suffit.

```bash
cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -g \
   -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all \
   -I main -I ../../main main/test_main.c ../../main/sched.c ../../main/sched_text.c ../../main/json_out.c \
   ../../main/mqtt_rx.c -o sched_host_test
./sched_host_test
```

`float-cast-overflow` n'est pas compris dans `-fsanitize=undefined` avec gcc : c'est lui qui voit un nombre
du JSON converti en entier avant d'être borné (T12).

| Test | Attendu |
|---|---|
| T0 | numéro du jour civil juste (1970, 2026, 29 février, jour du passage à l'heure d'été) |
| T1 | part à l'heure exacte les jours cochés, pas les autres, pas avant |
| T2 | rattrapage de 2 min après l'heure (redémarrage), jamais plus |
| T3 | une seule exécution par jour ; le lendemain, de nouveau |
| T4 | 02:30 vu deux fois au passage à l'heure d'hiver : une seule exécution |
| T5 | un programme inactif ne part jamais |
| T6 | décalage de présence dans [-écart, +écart], stable pour une graine donnée, des deux côtés, différent d'un jour à l'autre |
| T7 | décalé seulement en absence et pour un programme « varier » ; part à l'heure décalée |
| T8 | 00:05 et 23:55 décalés restent dans la journée |
| T9 | prochain déclenchement : plus tard aujourd'hui, demain, après une exécution, changement de semaine, aucun |
| T10 | contrôle des saisies : position refusée vers une centrale, une zone ou une cible introuvable |
| T11 | un portail, ou une centrale qui en contient un, refusé quelle que soit l'action |
| T12 | un nombre du JSON (jours, écart, position) borné avant d'être converti : bornes comprises, hors bornes, NaN, 1e300 et valeurs non entières refusés, sans rien ramener dans les bornes |
| T13 | réenregistrer ne relance pas un programme déjà exécuté : chaque programme identique en tout (heure variable, état et cible compris) reprend le jour de SON ancien, à la même place d'abord, un ancien ne servant qu'une fois (même ordre fixe et variable, programmes intervertis, programme dupliqué, suppression avant lui) ; un programme nouveau ou changé part à son heure |
| T14 | nature d'une cible d'après tout ce que l'ordre atteint : un portail à suiveurs reste un portail, une zone qui fait suivre un portail est refusée, une centrale qui atteint un portail (membre, ou suiveur d'une zone membre) aussi |
| T15 | enregistrement binaire en NVS : 16 programmes aux cibles de 23 caractères en 500 o, relus à l'identique ; format inconnu, taille fausse, valeurs hors bornes ou cible sans zéro final refusés sans rien rendre |
| T19 | nouvel essai d'une publication des horaires perdue : un seul essai à l'échéance, délai qui double jusqu'à `SCHED_RETRY_MAX_MS`, échéance non reculée par un second échec, soldé par une publication complète, horloge qui boucle |
| T20 | graine propre au boîtier : les 64 vecteurs de référence de SipHash-2-4 ; la même graine (une copie) redonne les mêmes décalages, une graine différente d'un seul bit (ou nulle) en donne d'autres ; toutes les valeurs de l'écart sortent ; deux programmes le même jour ont des décalages différents ; l'heure du jour d'un programme « varier » suit la graine |

## Le câblage

Le banc prouve les décisions, pas que le firmware s'en sert. `check_wiring.py` lit le code et vérifie :
- que la tâche décide par `sched_due` et recontrôle la cible (`sched_check` sur `shutters_target_kind`) avant
  d'envoyer l'ordre par `shutters_cmd_synced` ;
- que l'enregistrement et la restauration écrivent en NVS avant d'appliquer, et n'appliquent rien si l'écriture
  échoue ;
- que la sauvegarde exporte les horaires et échoue (au lieu de partir sans eux) quand la mémoire manque pour les
  écrire, et que la restauration les contrôle avant de rien changer, puis remonte un échec d'écriture ;
- que la nature d'une cible vient de la règle testée (`sched_target_kind`), que l'enregistrement garde les
  exécutions du jour par `sched_carry_last`, et que la nouvelle tentative (radio occupée) reconnaît le programme
  en entier (`sched_same_program`) ;
- que les horaires sont écrits en NVS en binaire (`sched_pack`, `nvs_set_blob`, jamais en chaîne) et relus au
  démarrage par `sched_unpack` ;
- que `sched_start()` vient après tout ce dont un ordre a besoin (fuseau horaire, volets, identité des volets
  enrôlés, TE et options d'émission, radios secondaires) et avant le serveur web, et que les routes `/api/sched` existent, la lecture répondant une
  erreur (pas `{}`) faute de mémoire.

```bash
python3 check_wiring.py            # rend 1 au premier défaut
```

La CI le relance sur une copie où le recontrôle de la cible est retiré : il doit alors échouer.

## Horaires vers Home Assistant et le portail

- `sched_text.c` (T16, T17) : le libellé lisible d'un programme (« lun.-ven. 07:30 ouvrir Chambre Parents ») et la
  lecture des commandes ciblées (`ON` / `OFF`, numéro de programme dans `sched/program/<n>/set`).
- `mqtt_rx.c` (T18) : le réassemblage d'un message MQTT livré en morceaux par esp-mqtt (tampon de 1 Ko), sans quoi
  `sched/set`, environ 2 Ko pour 16 programmes, arrivait coupé.
- `check_wiring.py` refuse aussi : un changement qui n'est pas écrit en NVS, puis appliqué, puis annoncé (`commit`) ;
  une commande MQTT qui contourne `sched_task` ou les règles testées ; un programme disparu qui garde son
  interrupteur HA ; une connexion (locale ou cloud) qui ne republie pas les horaires ; un abonnement ou un
  réassemblage manquant. Témoin de mutation en CI : retirer `sched_set_change_cb(on_sched_change)`.
- La liste complète pour le portail (`sched/list`, retenue) : le JSON de `GET /api/sched`, fabriqué par la même
  fonction (`sched_status_json`), publié par `publish_sched_list` à chaque publication de l'état, donc au
  démarrage, à chaque changement (API, `sched/set`, interrupteurs) et à chaque connexion locale ou cloud.
  `check_wiring.py` refuse une publication de l'état sans la liste, une liste fabriquée ailleurs que par
  `sched_status_json`, ou qui ne part pas vers le seul cloud à sa reconnexion. Témoin de mutation en CI : retirer
  l'appel `publish_sched_list(cloud_only)` de `publish_sched`. Le relais vers le cloud est vérifié dans `firmware/test/cloud-topic` (T2i).
- Une publication des horaires perdue (`sched_text.c`, T19) : faute de mémoire ou de place dans une file, l'état,
  la liste ou une annonce HA ne partait pas, et rien ne la retentait. Mesuré le 2026-12-03 sur l'ATOM : 16
  programmes chargés, `sched/list` manquée, le broker gardait une liste de 0 programme, que le portail aurait
  renvoyée en entier. `publish_sched` arme alors un nouvel essai de tout (5 s, puis le délai double jusqu'à 60 s),
  que la boucle des volets (`tick_task`) consulte à chaque tour ; une publication complète réussie le solde. Une
  connexion absente n'est pas une perte : elle republie tout à son retour. `check_wiring.py` refuse un échec qui
  n'arme pas l'essai, une boucle qui ne le consulte pas, une échéance qui ne redemande pas la publication, et des
  textes des horaires refaits par un arbre cJSON. Témoins de mutation en CI : retirer l'appel `sched_retry_poll()`
  de `tick_task`, l'appel `sched_publish_failed()` de `publish_sched`, puis l'appel au rédacteur de l'état.
- Les annonces HA des horaires partent une à une (`mqtt_local_wait_drained`) : chacune attend que la précédente ait
  quitté la file d'envoi locale et que le broker ait accusé ses QoS 1, au plus `SCHED_DRAIN_WAIT_MS`. Mesuré le
  2026-12-03 sur l'ATOM : lancées d'un coup, les 17 annonces s'empilaient dans la file d'envoi et dans celle
  d'esp-mqtt, et l'état et la liste publiés à la reconnexion ne trouvaient plus de mémoire. `check_wiring.py`
  refuse une boucle d'annonces sans cette attente ; témoin de mutation en CI : retirer l'appel dans la boucle.

## La graine de la simulation de présence (#176)

- `sched_offset` hache le jour et le numéro du programme par SipHash-2-4, sous une clé de 128 bits propre au
  boîtier (`sched_seed_t`). Sans elle, l'heure d'un jour ne se calcule pas, même en connaissant le firmware et
  l'heure réglée, et voir l'heure d'un jour (page du boîtier, portail) n'apprend rien sur celle des suivants. Avec
  une graine de 32 bits, quelques jours d'heures relevées depuis la rue suffiraient à la retrouver par force brute.
- T20 vérifie le hachage sur les 64 vecteurs de référence, engendrés par OpenSSL (une mise en œuvre indépendante) :
  `openssl mac -macopt hexkey:000102030405060708090a0b0c0d0e0f -macopt size:8 SIPHASH`, sur les messages 00 01 ...
- `load_seed` (`sched_task.c`) la relit en NVS (`cfg/sched_seed`) ou, absente ou illisible, en tire une neuve,
  jamais nulle. Les horaires démarrent avant le Wi-Fi, quand le générateur matériel n'est que pseudo-aléatoire : la
  source d'entropie du démarrage (`bootloader_random_enable`) est allumée le temps du tirage, puis coupée. La graine
  ne sort jamais du boîtier : ni API, ni MQTT, ni sauvegarde, ni journal.
- `check_wiring.py` refuse une graine pas chargée avant la tâche, tirée hors de la source d'entropie, oubliée par un
  calcul de l'heure du jour (tâche, enregistrement, liste), lue ou écrite hors de `load_seed`, écrite dans un texte
  ou un journal, ou lue dans un autre fichier, et un `sched_start()` après `wifi_bridge_init()`. Témoins de mutation
  en CI : la graine retirée du hachage (banc `sched`), la tâche sans la graine, la liste qui ne la reçoit pas, le
  tirage hors de la source d'entropie (`check_wiring.py`), et l'heure du jour écrite sans la graine (banc
  `sched-list`).
