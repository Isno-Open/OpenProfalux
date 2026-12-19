# Banc de la LED d'état et du retour au launcher par appui long

Teste `status_led.c` et `button_hold.c`, compilés **tels quels** sur le PC, avec le `board_pins.h` que
`tools/gen_board.py` engendre depuis `boards/isno-super.json`. Aucun matériel requis.

## Le code couleur

Le même que le launcher ISNO, pour que la carte parle la même langue avant et après le
lancement d'OpenProfalux :

| Lien réseau | LED |
|---|---|
| aucun réseau configuré | magenta fixe |
| point d'accès de configuration levé (`OpenProfalux_XXXX`) | magenta clignotant |
| connexion en cours, lien perdu qui se retente, mode secours | bleu clignotant |
| connecté | bleu fixe |
| appui long en cours sur le bouton (prioritaire) | magenta très rapide (100 ms) |
| retour accepté, relâcher le bouton (prioritaire) | magenta fixe |

Le rouge est celui du matériel (R92 sur la Super) quand la carte n'a aucun logiciel. Le
firmware ne le montre jamais : il prend les broches à la première ligne de `app_main` et
éteint la LED. Une carte sans `ui.led_rgb` (ATOM Lite, cartes de développement) ne pilote
aucune LED d'état, comme avant.

## Le retour au launcher par appui long

Sur une carte qui déclare un bouton (`ui.button`, GPIO0 sur la Super), tenir le bouton
**3 secondes** pendant qu'OpenProfalux tourne ramène au launcher ISNO. Pendant l'appui, la LED
clignote en magenta très rapide ; relâcher avant annule. À 3 s, le firmware trouve la partition
`lchr_boot` du launcher par son sous-type (`0x42`) et efface son secteur (une note illisible vaut
`NONE` pour le chargeur, qui démarre alors le launcher). La LED passe en magenta fixe : « relâche ».
Le firmware **attend que le bouton remonte** (3 lectures hautes de suite, puis 100 ms), et
seulement alors redémarre. Sans `lchr_boot` (carte flashée par USB, sans launcher), le bouton
n'est même pas écouté.

Pourquoi attendre : GPIO0 est la broche d'amorçage de l'ESP32-S3. Mesuré le 2026-12-19 sur la
carte 2 : redémarrer doigt posé sort en `rst:0x15` (USB_UART_CHIP_RESET), la ROM relit GPIO0 bas,
et la carte part en mode téléchargement (LED rouge, « waiting for download »). Un bouton encore
tenu 30 s après l'effacement est journalisé une fois ; on ne redémarre toujours pas, on attend le
relâchement suivant.

Mêmes règles d'appui que le chargeur du launcher : une lecture toutes les 10 ms, un appui compte
après 3 lectures basses de suite, et un bouton déjà bas au premier regard (bloqué) est ignoré.

## Lancer

Depuis la racine du dépôt :

```bash
cd firmware/test/status-led
python3 ../../../tools/gen_board.py ../../../boards/isno-super.json board_pins.h
cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
   -I ../../main -I . main/test_main.c ../../main/status_led.c ../../main/button_hold.c \
   -o status_led_host_test
./status_led_host_test
python3 check_board_header.py
python3 check_wiring.py
./mutations.sh
```

## Ce qui est vérifié

| Contrôle | Ce qu'il refuse |
|---|---|
| `main/test_main.c` (T0 à T7) | un lien montré avec la mauvaise couleur ou le mauvais rythme, deux liens qui se ressemblent, une polarité inversée, une luminosité qui n'est pas celle du canal |
| `main/test_main.c` (T14 à T18) | un redémarrage doigt posé, avant les 100 ms qui suivent le relâchement, sur un rebond, ou deux fois ; un bouton bloqué non signalé, ou signalé plus d'une fois ; un redémarrage après un effacement raté |
| `main/test_main.c` (T8 à T13) | un appui long invisible ou confondu avec un état du Wi-Fi, un retour avant ou bien après 3 s, un retour demandé deux fois, un relâchement qui n'annule pas, un bouton bloqué ou un rebond pris pour un appui, un compteur qui déborde |
| `check_board_header.py` | une broche, une luminosité ou une polarité engendrée qui n'est pas celle déclarée, une LED donnée à une carte qui n'en déclare pas, une déclaration incomplète acceptée |
| `check_wiring.py` | un Wi-Fi qui ne dit pas à la LED chacun de ses changements, une LED prise tard au démarrage, un pilote sans ses trois canaux, une broche de la LED touchée hors du pilote ; un bouton jamais écouté ou écouté sans launcher, une note cherchée autrement que par son sous-type, un redémarrage sans effacement, un appui non montré sur la LED, un redémarrage ailleurs que dans la branche « relâché » |
| `mutations.sh` | vingt-neuf défauts injectés dans une copie du code ; chacun doit faire échouer le contrôle qui le garde |

Ce que le banc ne prouve pas : la couleur réellement vue sur la carte, ni le retour effectif
au launcher. Les deux se vérifient sur une Super v1.1.
