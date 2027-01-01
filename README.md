<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/images/logo/banniere-sombre.webp">
    <img src="docs/images/logo/banniere-clair.webp" alt="OpenProfalux : firmware ouvert pour piloter volets et portails radio depuis Home Assistant" width="600">
  </picture>
</p>

<p align="center"><b>Français</b> · <a href="README.en.md">English</a></p>

**Piloter ses volets roulants et son portail depuis Home Assistant avec un ESP32 à ~15 €, en local, sans la box du fabricant.**

Firmware ESP32 + CC1101 open-source pour les volets et portails radio : **Profalux 868 MHz**
(moteurs MAI-EMPX / MAI-EMNOE) et les marques du même protocole (Eveno, FranciaFlex), les
**portails CAME** (433,92 MHz), **Somfy RTS** (433,42 MHz) et les volets **Velux io-homecontrol** (868,95 MHz). Tout marche en local : pas de
passerelle propriétaire, aucun fil à tirer, et pour Profalux aucune clé constructeur à connaître.
Le pilotage à distance par le cloud est **en option** et s'ajoute au local sans rien lui retirer
([docs/CLOUD.md](docs/CLOUD.md)).

Le projet est né avec Profalux, et c'est là qu'il est le plus éprouvé. Les **portails CAME** se
pilotent par rejeu. **Somfy RTS** est validé en service chez un utilisateur, sur un brise-soleil
orientable (moteur J4 WT, récepteur Soliris RTS) ; les autres moteurs RTS restent à confirmer.
Les volets **Velux io-homecontrol** se pilotent chez deux utilisateurs, solaire et filaire. En
**Somfy io**, un premier moteur est piloté ; à confirmer sur d'autres : détails plus bas.

📖 **Montage pas à pas, photos et l'histoire complète du reverse** : [www.isno.fr/projets/openprofalux](https://www.isno.fr/projets/openprofalux)

🔌 **Sans rien câbler** : je fais fabriquer une carte qui intègre tout d'origine (ESP32-S3, radios 433 et 868 MHz chacune sur son connecteur SMA, USB-C, protections ESD) et qui tourne avec ce même firmware : [ISNO Super sur isno.fr](https://www.isno.fr/boutique/isno-super).

## Installer sans rien compiler

1. Ouvrir **[www.isno.fr/installer](https://www.isno.fr/installer)** avec Chrome ou Edge, sur un
   ordinateur, et y choisir sa carte.
2. Brancher la carte en USB et cliquer sur « Installer » : la page écrit la dernière version
   publiée. Rien à télécharger ni à installer sur l'ordinateur.
3. Le boîtier ouvre un Wi-Fi `OpenProfalux_XXXX` : s'y connecter et lui donner le Wi-Fi de la
   maison. La page affiche alors l'adresse où le retrouver, du type
   `http://openprofalux-xxxx.local` : la noter, c'est elle qui sert ensuite.
4. À cette adresse, onglet **Appareils** pour ajouter un volet. Si le module radio est mal câblé,
   un bandeau rouge le signale en haut de chaque page.

Le détail de chaque étape : [premier démarrage](firmware/README.md#premier-démarrage).

## Le principe : cloner une télécommande, pas casser la crypto

Les télécommandes Profalux sont en KeeLoq (rolling code), donc une trame est a priori
impossible à rejouer. J'ai passé des jours à chasser la clé constructeur... avant de tester la
chose la plus bête, celle que j'aurais dû essayer en premier :

> **Le moteur accepte une trame rejouée.** Le compteur anti-rejeu n'est **pas** vérifié par le
> récepteur : une trame capturée puis réémise fait bouger le volet, même après avoir utilisé la
> vraie télécommande entre-temps. Donc **aucune clé n'est nécessaire** pour piloter par rejeu.

OpenProfalux **clone** donc une télécommande, sans crypto : on capture les trames ▲ / ■ / ▼
d'une vraie télécommande, on les nomme, et on les rejoue à la demande depuis Home Assistant.
C'est tout. La clé constructeur, explorée longuement (cf. `firmware-capture-test/` et `docs/`),
s'est révélée inutile pour piloter par rejeu.

## Deux méthodes de pilotage

- **Rejeu** : capturer une commande de la vraie télécommande, puis la réémettre. Aucune clé, et
  ça fonctionne dès qu'une télécommande d'origine est à portée du boîtier.
- **Enrôlement** : après avoir capté une fois la télécommande d'origine du volet, le boîtier crée
  sa propre identité que le moteur apprend, puis génère lui-même ses trames à code tournant. Il n'a
  plus besoin de rejouer les trames captées, et selon la génération du moteur c'est la méthode la
  plus fiable.

Le choix dépend du moteur : voir la compatibilité ci-dessous.

## Compatibilité

Matériel confirmé par des retours d'utilisateurs (conditions et détails dans
[docs/COMPATIBILITE.md](docs/COMPATIBILITE.md)) :

| Marque | Modèles | Méthode confirmée |
|---|---|---|
| Profalux | gamme PFX, NeoSol S300, moteur solaire MOT-PX3R10 | rejeu et/ou enrôlement selon la génération |
| Eveno | Zuni-R | rejeu ou enrôlement (868,33 MHz, à caler si besoin) |
| FranciaFlex | M4G | enrôlement (le moteur limite le nombre de télécommandes) |
| Velux (io) | télécommandes 3UR B01 et 3ZR B01 | enrôlement (868,95 MHz, dès la 0.2.24) |
| CAME (portails) | récepteur AF43S + télécommande TOP-432 | rejeu (code fixe OOK, 433,92 MHz) |

La porteuse Profalux varie selon la génération (**868,350 à 868,425 MHz**). Pour un volet
ancien ou une autre marque, un profil radio ou une fréquence personnalisée se règle dans l'UI
(symptômes et marche à suivre dans [docs/COMPATIBILITE.md](docs/COMPATIBILITE.md)).

### Velux io-homecontrol, Somfy RTS et Somfy io

Le même boîtier sait émettre d'autres protocoles, à côté du cœur Profalux :

- **Somfy RTS** (433,42 MHz, [#73](https://github.com/Isno-Open/OpenProfalux/issues/73)) : on crée
  un volet virtuel (adresse 24 bits + code tournant), on l'appaire au moteur par son bouton PROG,
  puis on le pilote. L'émission reproduit l'appui bref de la télécommande d'origine (rafale courte) :
  c'est ça qui déclenche la course complète, y compris sur les récepteurs à lames orientables (BSO),
  où un appui long oriente les lames au lieu de faire la course. Validé sur un récepteur Soliris
  Mod/Var ; reste à confirmer sur d'autres.
- **io-homecontrol** ([#87](https://github.com/Isno-Open/OpenProfalux/issues/87)), à partir de la version **0.2.24** :
  - **Velux** : confirmé chez deux utilisateurs, vodhash sur un volet solaire (télécommande 3UR B01,
    [#118](https://github.com/Isno-Open/OpenProfalux/pull/118)) et joe288 sur trois volets filaires
    (télécommande 3ZR B01). On appaire le boîtier avec la télécommande d'origine, qui continue de marcher.
    Le volet ne renvoie rien : sa position est estimée. Le boîtier écoute soit l'io, soit Profalux et Somfy RTS,
    jamais les deux : à partir de la 0.2.25, il suit la télécommande d'origine seulement s'il n'a que des volets
    io. Avec un volet Profalux en plus, les ordres marchent, mais cette télécommande n'est pas suivie ;
  - **Somfy io**, à partir de la version **0.2.25** : **un premier moteur piloté**, chez lecanard38. Un seul
    retour pour l'instant, à confirmer sur d'autres moteurs. Si le volet fait un va-et-vient à l'appairage
    mais n'obéit pas, son moteur est peut-être plein : voir
    [docs/COMPATIBILITE.md](docs/COMPATIBILITE.md#moteur-somfy-io-plein).

## Ce que fait le firmware (`firmware/`)

- **Home Assistant** (MQTT discovery) : un *cover* par volet (ouvrir / fermer / stop / position), plus une entité **mise à jour firmware**, un interrupteur **écoute RF**, un capteur **dernière trame** et le **niveau de pile** par télécommande. MQTT en clair ou TLS.
- **Jeedom** ([docs/jeedom](docs/jeedom/README.md)) : trois templates jMQTT (volet, volet sans position, portail). **Domoticz** ([docs/domoticz](docs/domoticz/README.md)) : découverte automatique, sans réglage.
- **UI web embarquée** : pilotage, apprentissage, calibration, moniteur RF, config.
- **Apprentissage** : capture ▲/▼/■ d'une vraie télécommande, ou enrôlement d'un volet.
- **Position** estimée par le temps (calibration montée/descente, recalage aux butées).
- **Suivi de la vraie télécommande** : ▲/▼ lance le moteur, ■ fige (modèle appui + stop).
- **Multi-télécommandes** par volet.
- **Sauvegarde / restauration** de la config (noms, trames de référence, calibration, clés io, adresse MQTT). Ni le mot de passe MQTT, ni la correction de fréquence, propre à chaque module radio.
- **Plusieurs boîtiers** sur les mêmes volets, pour la portée : compteur roulant partagé et verrou d'émission par MQTT ([docs/PLUSIEURS-BOITIERS.md](docs/PLUSIEURS-BOITIERS.md)).
- **OTA** : upload web, pull MQTT, **vérification de la dernière version sur GitHub**, et **retour automatique** si une image ne démarre pas (2 partitions).
- **Capture de trames** optionnelle vers MQTT (dédup par serial).
- **Volets et portails** : le type se règle par appareil (un volet monte/descend, un portail ouvre/ferme).
- **Rejeu brut** (OOK) pour les codes fixes : portails **CAME**, télécommandes 433 simples, sans décoder le protocole.
- **Profils radio par appareil** : fréquence, répétition et préréglage de marque réglés volet par volet (plusieurs marques sur une même radio sans se gêner), avec « Caler sur ma télécommande » (balayage RSSI).
- **Centrale** : commander un groupe de volets ensemble.

> **Portée pendant l'apprentissage.** La capture d'une télécommande et l'enrôlement d'un
> volet passent par la radio : garde la télécommande d'origine (et le volet) à portée du
> boîtier pendant ces étapes. Une fois le volet mémorisé, le pilotage se fait à distance.

→ Détails, build et flash : **[`firmware/README.md`](firmware/README.md)**.

Sur Mac, une procédure testée installe ESP-IDF v6.1 en natif (pas de Docker USB capricieux) :
**[`docs/FLASH-MACOS.md`](docs/FLASH-MACOS.md)**.

## L'interface web

Servie par l'ESP32, sans aucune application : pilotage des volets, ajout des appareils,
calibration, moniteur RF et réglages réseau (Wi-Fi, MQTT, Cloud).
Elle existe en français et en anglais : elle suit la langue du navigateur, et se change dans **Système > Appareil > Affichage**
([docs/TRADUCTION.md](docs/TRADUCTION.md)). Au même endroit, le curseur des volets est horizontal (par défaut) ou
vertical, un volet dessiné dont le tablier descend ; ces deux choix sont gardés dans le navigateur.

<table>
  <tr>
    <td width="50%"><img src="images/ui/pc/volets.webp" alt="Onglet Volets"><br><sub><b>Volets</b> : une carte par volet, position estimée.</sub></td>
    <td width="50%"><img src="images/ui/pc/appareils-ajouter.webp" alt="Ajouter un appareil"><br><sub><b>Ajouter un appareil</b> : type, marque, puis méthode.</sub></td>
  </tr>
  <tr>
    <td><img src="images/ui/pc/appareils-capturer.webp" alt="Cloner une télécommande"><br><sub><b>Rejeu</b> : capture ▲/■/▼ d'une vraie télécommande.</sub></td>
    <td><img src="images/ui/pc/appareils-virtuelle.webp" alt="Créer une télécommande virtuelle"><br><sub><b>Enrôlement</b> : identité virtuelle apprise au moteur.</sub></td>
  </tr>
  <tr>
    <td><img src="images/ui/pc/reseau-wifi.webp" alt="Réseau, section Wi-Fi"><br><sub><b>Wi-Fi</b> : connexion du boîtier au réseau.</sub></td>
    <td><img src="images/ui/pc/reseau-mqtt.webp" alt="Réseau, section MQTT"><br><sub><b>MQTT</b> : broker et discovery vers Home Assistant.</sub></td>
  </tr>
  <tr>
    <td><img src="images/ui/pc/reseau-cloud.webp" alt="Réseau, section Cloud"><br><sub><b>Cloud</b> : pilotage à distance par le cloud ISNO.</sub></td>
    <td><img src="images/ui/pc/systeme-rf.webp" alt="Moniteur RF"><br><sub><b>Moniteur RF</b> : chaque trame reçue (bits, RSSI, KeeLoq).</sub></td>
  </tr>
</table>

> Les captures des sept onglets, en versions PC et mobile, sont dans [`images/ui/`](images/ui/).

## Matériel

| Composant | Réf | Coût |
|-----------|-----|------|
| ESP32 (M5Stack ATOM Lite ou DevKit) | ESP32-WROOM / PICO | ~5 à 12 € |
| Module CC1101 868 MHz | petit module vert 868 (pastilles au pas de 2 mm, pas le 2,54) | ~3 € |
| Antenne 868 MHz | fil 8,6 cm quart d'onde, ou hélicoïdale SMA | ~2 € |

**CC1101 = 3,3 V max, jamais 5 V.** Fréquence selon la génération du volet (voir Compatibilité).

### Capteur sur le mikroBUS (Super)

Une carte Click de MikroElektronika branchée sur le mikroBUS se reconnaît toute seule : le boîtier télécharge son pilote, vérifie sa signature, et ses mesures arrivent dans Home Assistant, dans un appareil à part rattaché au boîtier. L'état et le choix de la carte sont dans **Système > Carte Click**. Première Click prise en charge : l'Ambient 6 (luminosité, MIKROE-3444), **pas encore essayée sur une vraie carte**. Une Click s'ajoute sans changer ce firmware, par un seul fichier dans [OpenIsnoClick](https://github.com/Isno-Open/OpenIsnoClick).

### Écran sur le mikroBUS (Super)

![L'écran OLED C Click sur la Super : la radio en direct, puis le volet qui bouge](https://www.isno.fr/projets/images/super-oled-volet.gif)

Sur la [carte Super](https://www.isno.fr/projets/isno-super), un écran **OLED C Click** de MikroElektronika (MIKROE-1585, [dans la boutique](https://www.isno.fr/boutique/carte-click-oled-c-ecran-couleur-9696)) se branche sur le port mikroBUS, par le [riser](https://www.isno.fr/boutique/riser-mikrobus) ou le corner. Il montre la radio en direct (une courbe par bande et la dernière trame reçue), puis le volet qui bouge, qu'il soit commandé par le boîtier ou par sa télécommande ; une flèche indique d'où vient l'ordre.

Il se choisit dans **Système > Carte Click** (un écran ne se reconnaît pas tout seul). Son pilote n'est pas dans ce firmware : il se télécharge depuis [OpenIsnoClick](https://github.com/Isno-Open/OpenIsnoClick), il faut donc Internet la première fois, puis il reste en mémoire. D'autres cartes Click sont présentées sur [la page de la Super](https://www.isno.fr/projets/isno-super#les-cartes-click-par-le-riser-ou-le-corner).

## Cartes et construction

Le brochage ne vit pas dans le code : chaque carte est déclarée dans
`boards/<carte>.json`, et `tools/gen_board.py` en engendre `board_pins.h` à la
configuration CMake (rien d'engendré n'est commis). Le firmware **lit** ces
broches, il n'en connaît aucune. Ajouter une carte, c'est ajouter un
`boards/<nom>.json`.

| `-DBOARD=` | Carte | Cible IDF |
|---|---|---|
| `isno-super` | ISNO Super (ESP32-S3-MINI-1-N8, CC1101 868 intégré) | `esp32s3` |
| `external` | ESP32-WROOM DevKit + CC1101 externe | `esp32` |
| `d1-mini` | D1 mini ESP32 + CC1101 externe (GDO0 sur IO26, SPI 1 MHz) | `esp32` |
| `m5-atom-lite` | M5Stack ATOM Lite + CC1101 en Dupont | `esp32` |
| `esp32-poe` | Olimex ESP32-POE + CC1101 externe (Ethernet LAN8720 en plus du Wi-Fi) | `esp32` |
| `arduino-nano-esp32` | Arduino Nano ESP32 + CC1101 externe (SPI sur D10-D13, GDO0 sur D2) | `esp32s3` |
| `xiao-esp32c3` | Seeed XIAO ESP32C3 + CC1101 868 externe (module M115 soudé) | `esp32c3` |
| `lilygo-t-embed-cc1101` | LILYGO T-Embed (CC1101 868 intégré, écran TFT + SD sur le même bus SPI, [#112](https://github.com/Isno-Open/OpenProfalux/issues/112)) | `esp32s3` |
| `xiao-esp32s3` | Seeed XIAO ESP32S3 ou DevKit ESP32-S3-WROOM-1 + CC1101 868 externe ([câblage](docs/WIRING.md), [#1](https://github.com/Isno-Open/OpenProfalux/issues/1)) | `esp32s3` |

```bash
tools/build_ui.sh   # l'interface web (ui/, Vue) : npm s'il est installé, sinon Docker
cd firmware
idf.py -B build -DSDKCONFIG=build/sdkconfig -DIDF_TARGET=esp32s3 -DBOARD=isno-super build
```

`isno-super.json` est une **copie** de la source de vérité
`isno-launcher/boards/isno-super.json` : une copie inévitable se vérifie, elle
ne se tient pas à la main.

## Structure du dépôt

| Dossier | Rôle |
|---------|------|
| `firmware/` | **Firmware produit** : cover HA, UI, clone/replay, enrôlement, OTA, sauvegarde |
| `firmware/test/` | Bancs de test hôte (PC) : KeeLoq, confirmation RX, Somfy, persistance, OTA |
| `firmware-capture-test/` | Firmware de **banc / reverse** : capture RF, tests KeeLoq, mesures |
| `boards/` | Déclaration des cartes (`<carte>.json`), lue par le firmware |
| `docs/` | Architecture, mesures RF, compatibilité, synthèses de la recherche |
| `research/` | Notes et données brutes de la recherche |
| `sim/` | Harness de vérification KeeLoq (cipher + codec) côté PC |
| `tools/` | Scripts (génération des broches, vérifications CI) |

## Statut

- ✅ Firmware produit **compile** (ESP-IDF v6.1, 1,14 Mo pour `isno-super`, 24 % libres au 2026-10-18, partitions OTA).
- ✅ **Rejeu validé au banc** (le moteur suit une trame rejouée, y compris après la vraie télécommande).
- ✅ **Enrôlement confirmé par des utilisateurs** (NeoSol S300, moteur solaire MOT-PX3R10, FranciaFlex M4G).
- ✅ **Portails CAME (433 MHz)** par rejeu : validé sur un portail réel (retour Pascal/lecanard38, [#102](https://github.com/Isno-Open/OpenProfalux/issues/102)).
- ✅ **Somfy RTS (433 MHz)** : appairage PROG, pilotage, rafale courte (course complète). Validé en service chez un utilisateur, sur un brise-soleil orientable (moteur J4 WT, récepteur Soliris RTS) ; les autres moteurs RTS restent à confirmer ([#73](https://github.com/Isno-Open/OpenProfalux/issues/73)).
- ✅ **io-homecontrol Velux** : appairage et pilotage confirmés par deux utilisateurs, volets solaire et filaires ([#118](https://github.com/Isno-Open/OpenProfalux/pull/118), [#87](https://github.com/Isno-Open/OpenProfalux/issues/87)). Dès la version 0.2.24.
- 🔬 **io-homecontrol Somfy** : un premier moteur piloté chez un utilisateur, à confirmer sur d'autres. Dès la version 0.2.25 ([#87](https://github.com/Isno-Open/OpenProfalux/issues/87)).
- 🔬 **Bubendorff (868,95 MHz)** : enrôlement et pilotage écrits, **jamais essayés sur un volet**. Testeurs bienvenus : voir [docs/BUBENDORFF.md](docs/BUBENDORFF.md).
- ⏳ À valider sur l'installation : calibration des temps de course, portée antenne, multi-volets.

## Extensions possibles

Même approche (capture + rejeu) potentiellement applicable à d'autres volets 868 MHz à
rolling code non contraint (Delta Dore X2D, France Fermetures LIBRIO…), non vérifié.

## Remerciements

Merci à [@Akkeoss](https://github.com/Akkeoss), à qui l'interface web et les programmations doivent beaucoup, et à toutes les
personnes qui proposent du code, essaient sur leurs volets et partagent leurs retours.

## Vous utilisez OpenProfalux ?

Un lien vers <https://github.com/Isno-Open/OpenProfalux> dans votre projet, votre article ou votre tutoriel fait plaisir, et
aide d'autres personnes à le trouver. Si vous reprenez du code, la [licence MIT](LICENSE) demande de garder la mention de
copyright.
