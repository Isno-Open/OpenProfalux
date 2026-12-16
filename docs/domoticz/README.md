# OpenProfalux dans Domoticz

OpenProfalux annonce ses appareils au format « MQTT Discovery » de Home Assistant, que Domoticz lit nativement :
**aucun réglage côté boîtier, aucun modèle à importer.** Essayé le 15/12/2026 avec Domoticz 2026.4 (stable).

![Volets, portail et réglages OpenProfalux dans Domoticz](../images/domoticz-openprofalux-switches.png)

## Mise en place

Dans Domoticz, Setup, Hardware, ajouter un matériel de type **MQTT Auto Discovery Client Gateway with LAN interface** :

- adresse et port du serveur MQTT sur lequel publie le boîtier ;
- identifiant et mot de passe MQTT s'il en demande un ;
- **Auto Discovery Prefix** : `homeassistant` (la valeur par défaut).

![Le matériel MQTT Auto Discovery dans Domoticz](../images/domoticz-openprofalux-materiel.png)

Les appareils apparaissent seuls dans Switches :

| Appareil OpenProfalux | Dans Domoticz |
|---|---|
| volet étalonné (écoute radio permanente) | Blinds % + Stop : Ouvrir, Stop, Fermer, curseur, position suivie |
| portail, centrale, zone, volet sans position | Blinds + Stop : Ouvrir, Stop, Fermer |
| écoute radio permanente, simulation de présence, programmes | interrupteurs On/Off |
| dernière trame radio | texte |
| pile des télécommandes | créés mais non utilisés (Devices, à activer si besoin) |

## Limite connue (côté Domoticz)

Domoticz 2026.4 ne lit, pour un store, que des positions **numériques**. L'état d'un appareil **sans position**
(portail, centrale, zone) est publié en texte (`open`, `closed`, `opening`, `closing`, `stopped`) : Domoticz l'ignore et
affiche le dernier ordre donné depuis Domoticz. Un mouvement lancé par la télécommande n'y apparaît donc pas. Les volets
étalonnés, eux, suivent leur position en direct.

## Ce qui part sur MQTT

Pour un volet à position, Domoticz envoie Ouvrir et Fermer sous la forme `set_position` 100 et 0 (et non `OPEN` et
`CLOSE`) ; Stop part en `STOP` sur `set`. Le boîtier comprend les deux formes. Les topics sont décrits dans
[docs/jeedom](../jeedom/README.md#ce-que-le-boîtier-publie-et-reçoit).
