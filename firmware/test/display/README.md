# Banc de l'écran du mikroBUS

Sur une carte qui a un mikroBUS (la Super), OpenProfalux peut afficher son état sur un écran
**OLED C Click** de MikroElektronika (SSD1351, 96 x 96, SPI). C'est une **option coupée par défaut**
(Système > Carte Click > « OLED C Click (écran) ») : le SSD1351 ne se relit pas en SPI, rien ne dit
qu'il est branché, et sans l'option aucune broche du mikroBUS n'est touchée.

L'écran a trois vues. Le choix entre elles est fait par `display_pick_screen` (`display_view.c`),
éprouvé sur le poste :

| Vue | Quand |
|---|---|
| **Volet** | à chaque ordre de volet, pendant tout le mouvement, puis `DISPLAY_SHUTTER_HOLD_MS` (10 s) |
| **Réseau** | tant que le boîtier n'est pas sur le réseau de la maison, et `DISPLAY_NET_HOLD_MS` (10 s) après un changement de réseau |
| **Radio en direct** | le reste du temps : c'est la vue par défaut |

### Radio en direct

- en haut, `ISNO` et `RADIO LIVE` (nom de la vue, choisi comme la marque : il ne se traduit pas) ;
- une courbe de niveau reçu (RSSI) par radio **déclarée** (`boards/<carte>.json`), de la plus basse
  fréquence à la plus haute : sur la Super, 433 en orange puis 868 en cyan. Elle défile de droite à
  gauche, un échantillon toutes les 500 ms, soit les 48 dernières secondes ;
- en bas, la dernière trame reçue : sa bande, la marque du volet qui porte cette télécommande (sinon
  le protocole reconnu, `KEELOQ`), le bouton (`MONTEE`, `DESCENTE`, `STOP`, sinon son code) et son
  niveau en dBm. Sans trame : `AUCUNE TRAME`. Aucun volet appris n'est nécessaire.

Une radio qui n'écoute pas s'affiche `SANS ECOUTE`, sans courbe : un trou dit la vérité, une courbe
plate ferait croire au silence. **Le niveau vient de l'écoute elle-même** (`cc1101_rx_listen_bits`
relève le RSSI le plus fort de chaque fenêtre, puce en réception, sous le mutex de la radio, et le
publie dans un mot de 32 bits) ; l'écran ne fait que lire ce mot et ne touche jamais la puce. D'où
deux conséquences :

- l'écoute permanente n'est active que si l'option « capture toutes les trames » l'est
  (`shutters_set_log_frames`) : sans elle, les courbes restent `SANS ECOUTE` ;
- elle n'écoute que la radio primaire (la 868 sur la Super). La 433 n'a de niveau que pendant une
  écoute dédiée (apprentissage, capture). L'écran ne fait pas alterner les radios pour se donner une
  courbe : ce serait changer ce que la radio entend.

### Volet

Le nom du volet, la bande de la radio qui vient d'émettre l'ordre, une fenêtre dont les lames suivent
la position (`shutters_motion`, relue tant que la vue est affichée), une flèche pendant le mouvement,
et le pourcentage d'ouverture (`40% OUVERT`, `FERME`). Une centrale ou une zone n'a pas de position :
la fenêtre reste vide et l'ordre s'écrit à la place.

### Réseau

| Lignes | Contenu |
|---|---|
| 1 | état du Wi-Fi : `Wi-Fi connecte` (vert), `Wi-Fi: recherche`, `Wi-Fi perdu` (secours), `Wi-Fi a regler` (point d'accès de configuration) |
| 2 | l'adresse IP à taper dans le navigateur (celle du point d'accès hors du réseau de la maison), ou `pas d'adresse` |
| 4 et 5 | le nom `.local`, seulement sur le réseau de la maison (mDNS n'est annoncé que là) |
| 7 | `Dernier ordre` |
| 8 et 9 | le volet visé (ou `aucun`) |
| 10 | l'action : `Ouvrir`, `Fermer`, `Stop`, `Ferme a 40%` |
| 11 | l'heure (`a 14:32`), ou l'ancienneté (`il y a 3 min`) tant que l'horloge n'est pas à l'heure |

### Rendu par bandes

Aucune image entière en mémoire (18 Ko pour 96 x 96) : `display_render_band` calcule les pixels d'une
bande de 8 rangées à partir du modèle (texte en cellules, échantillons des courbes, position du
volet), et `display.c` n'envoie que les bandes dont l'empreinte a changé.

L'écran s'atténue après une minute sans activité (ordre de volet, trame reçue, changement de réseau)
et s'éteint après dix, pour que la dalle ne garde pas la trace de l'image. Un ordre ou une trame le
rallume.

### Copie d'écran

`GET /api/display.png` (protégé par le mot de passe de l'interface, comme toute l'API) renvoie ce
que l'écran montre à cet instant : la scène affichée est redessinée par le même code
(`display_render_band`), sous le verrou du rendu, dans un tampon alloué pour la requête et libéré
après (18 Ko pour 96 x 96, aucune copie permanente). Le PNG est agrandi six fois au plus proche
voisin (576 x 576, pixels nets) et encodé en flux par `display_png.c` (deflate « stored », non
compressé : environ 1 Mo), sans jamais tenir l'image agrandie en mémoire. 404 sans écran (option
coupée, carte sans mikroBUS), 503 tant que rien n'est affiché. Une dalle éteinte donne une image
noire.

```bash
curl -s http://<boitier>/api/display.png -o ecran.png
```

## Ce qui se vérifie ici

Trois contrôles, chacun avec ses témoins de mutation dans `.github/workflows/firmware.yml`
(tâche `banc-display`) :

- `main/test_main.c` : la vue (`display_view.c`), pure. Le choix de la vue et ses délais, les
  courbes (ordre des bandes, échantillons, trous, échelle), les pixels des deux vues graphiques
  (courbe, lames, flèche), le texte de la vue réseau, les accents ramenés à l'ASCII, les délais
  d'atténuation et d'extinction ;
- `check_gen.py` : les broches de l'écran viennent de DEUX déclarations, la carte
  (`boards/<carte>.json`, bloc `mikrobus`) et l'écran (`boards/mikrobus/oled-c.json`), croisées par
  `tools/gen_board.py`. Le contrôle relit les deux et vérifie chaque rôle, puis les refus ;
- `check_wiring.py` : le firmware s'en SERT. Un ordre de volet envoyé et une trame reçue sont notés
  pour l'écran, le démarrage lit le réglage, `/api/config` l'enregistre et l'applique, la tâche passe
  par la logique testée, l'écoute relève et publie le niveau, `display.c` ne touche jamais la radio
  et n'écrit aucune broche en dur.

```bash
python3 gen_board_radios.py ../../../boards/isno-super.json board_radios.h   # radios de la Super, depuis sa declaration
cc -std=gnu11 -Wall -Wextra -g -fsanitize=address,undefined -fno-sanitize-recover=all \
   -I ../../main -I . main/test_main.c ../../main/display_view.c ../../main/display_png.c ../../main/font5x7.c -o display_host_test
./display_host_test
python3 check_gen.py
python3 check_wiring.py
```

## Brochage de la Click, et ses sources

| Signal de l'écran | Broche du mikroBUS | GPIO de la Super v1.1 |
|---|---|---|
| CS | CS | 34 |
| D/C | PWM | 38 |
| RST | RST | 40 |
| EN (mise sous tension de la dalle) | INT | 39 |
| R/W (tenu bas en mode série) | AN | 8 |
| SCK, SDI | SCK, MOSI | 36, 35 |

Sources et détails dans `boards/mikrobus/oled-c.json` : le pilote mikroSDK de MikroE
(`OLEDC_MAP_MIKROBUS`), le manifeste Click ID de MikroE, et la fiche du SSD1351.
