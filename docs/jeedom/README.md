# OpenProfalux dans Jeedom (jMQTT)

OpenProfalux publie tout en MQTT : Jeedom le pilote avec le plugin gratuit **jMQTT**, sans rien changer au boîtier.
Essayé le 15/12/2026 avec Jeedom 4.6.2, jMQTT 26.1.2 et un boîtier réel.

![Volets et portail OpenProfalux dans le tableau de bord Jeedom](../images/jeedom-openprofalux-dashboard.png)

## Les trois templates

| Template | Pour | Commandes |
|---|---|---|
| `OpenProfalux_Volet.json` | volet étalonné, écoute radio permanente activée | Etat, Position (valeur), Monter, Arret, Descendre, Position (curseur) |
| `OpenProfalux_Volet_sans_position.json` | centrale, zone, volet non étalonné | Etat, Ouvert, Monter, Arret, Descendre |
| `OpenProfalux_Portail.json` | portail, porte de garage | Etat, Ouvert, Ouvrir, Arret, Fermer |

Les types génériques sont posés (`FLAP_*`, `BARRIER_STATE`, `GB_OPEN`, `GB_CLOSE`) : l'application mobile et les
assistants vocaux branchés sur Jeedom reconnaissent volets et portail. Ils sont proposés à jMQTT
([PR #349](https://github.com/BadWolf42/jMQTT/pull/349)) ; en attendant, les importer depuis ce dossier
(jMQTT, Templates, Importer).

## Créer un équipement

1. Dans jMQTT, un broker pointant sur le même serveur MQTT que le boîtier.
2. Ajouter un équipement, choisir le template.
3. Topic de base : `openprofalux/cover/<nom>`, le nom tel qu'affiché sur la page du boîtier, espaces remplacés par `_`
   (« Salle a manger » donne `openprofalux/cover/Salle_a_manger`).

![Ajout d'un équipement avec le template OpenProfalux (Volet)](../images/jeedom-openprofalux-ajout.png)

![Commandes créées par le template](../images/jeedom-openprofalux-commandes.png)

## Ce que le boîtier publie et reçoit

| Topic | Sens | Valeurs |
|---|---|---|
| `openprofalux/cover/<nom>/state` | publié | `open`, `closed`, `opening`, `closing`, `stopped` |
| `openprofalux/cover/<nom>/position` | publié | 0 (fermé) à 100 (ouvert), volets positionnels seulement |
| `openprofalux/cover/<nom>/set` | reçu | `OPEN`, `STOP`, `CLOSE` |
| `openprofalux/cover/<nom>/set_position` | reçu | 0 à 100 |
