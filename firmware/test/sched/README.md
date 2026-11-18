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

## Le câblage

Le banc prouve les décisions, pas que le firmware s'en sert. `check_wiring.py` lit le code et vérifie :
- que la tâche décide par `sched_due` et recontrôle la cible (`sched_check` sur `shutters_target_kind`) avant
  d'envoyer l'ordre par `shutters_cmd_synced` ;
- que l'enregistrement et la restauration écrivent en NVS avant d'appliquer, et n'appliquent rien si l'écriture
  échoue ;
- que la sauvegarde exporte les horaires, et que la restauration les contrôle avant de rien changer, puis remonte
  un échec d'écriture ;
- que `sched_start()` suit `shutters_init()`, et que les routes `/api/sched` existent, la lecture répondant une
  erreur (pas `{}`) faute de mémoire.

```bash
python3 check_wiring.py            # rend 1 au premier défaut
```

La CI le relance sur une copie où le recontrôle de la cible est retiré : il doit alors échouer.
