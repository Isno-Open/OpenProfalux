# Banc de test de la programmation horaire

Teste `sched.c`, compilé **tel quel**, sur PC. Un programme vise un volet, une centrale ou une zone (jamais un portail) à une
heure locale, certains jours. En simulation de présence, son heure est décalée chaque jour d'un écart tiré
au hasard, mais stable pour un jour et un programme donnés. L'unité est **pure** (aucune dépendance
ESP-IDF), un simple `gcc`/`clang` suffit.

```bash
cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -g \
   -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all \
   -I main -I ../../main main/test_main.c ../../main/sched.c -o sched_host_test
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
| T6 | décalage de présence dans [-écart, +écart], stable, des deux côtés, différent d'un jour à l'autre |
| T7 | décalé seulement en absence et pour un programme « varier » ; part à l'heure décalée |
| T8 | 00:05 et 23:55 décalés restent dans la journée |
| T9 | prochain déclenchement : plus tard aujourd'hui, demain, après une exécution, changement de semaine, aucun |
| T10 | contrôle des saisies : position refusée vers une centrale, une zone ou une cible introuvable |
| T11 | un portail, ou une centrale qui en contient un, refusé quelle que soit l'action |
| T12 | un nombre du JSON (jours, écart, position) borné avant d'être converti : bornes comprises, hors bornes, NaN, 1e300 et valeurs non entières refusés, sans rien ramener dans les bornes |
| T13 | réenregistrer ne relance pas un programme déjà exécuté : chaque programme identique en tout (heure variable, état et cible compris) reprend le jour de SON ancien, à la même place d'abord, un ancien ne servant qu'une fois (même ordre fixe et variable, programmes intervertis, programme dupliqué, suppression avant lui) ; un programme nouveau ou changé part à son heure |
| T14 | nature d'une cible d'après tout ce que l'ordre atteint : un portail à suiveurs reste un portail, une zone qui fait suivre un portail est refusée, une centrale qui atteint un portail (membre, ou suiveur d'une zone membre) aussi |
| T15 | enregistrement binaire en NVS : 16 programmes aux cibles de 23 caractères en 500 o, relus à l'identique ; format inconnu, taille fausse, valeurs hors bornes ou cible sans zéro final refusés sans rien rendre |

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
  l'appel `publish_sched_list(cloud_only)`. Le relais vers le cloud est vérifié dans `firmware/test/cloud-topic` (T2i).
