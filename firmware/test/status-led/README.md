# Banc de la LED d'état

Teste `status_led.c`, compilé **tels quels** sur le PC, avec le `board_pins.h` que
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

Le rouge est celui du matériel (R92 sur la Super) quand la carte n'a aucun logiciel. Le
firmware ne le montre jamais : il prend les broches à la première ligne de `app_main` et
éteint la LED. Une carte sans `ui.led_rgb` (ATOM Lite, cartes de développement) ne pilote
aucune LED d'état, comme avant.

## L'éclat de réception

En bleu fixe (connecté), chaque **nouvel appui** capté et confirmé par la radio (la trame qui
arrive à `shutters_on_rx`, pas l'énergie RSSI) fait un bref **creux** : la LED s'éteint
`STATUS_LED_RX_DIP_MS` (60 ms) puis revient au bleu fixe. On vérifie ainsi la réception sans
écran.

- Un creux, pas une couleur : le magenta et le rouge ont déjà un sens, et une couleur de plus
  serait un état de plus à apprendre.
- Un creux, pas un clignotement : le bleu clignotant (500 ms, 500 ms) dit « connexion en
  cours » dans le launcher. Le creux dure au plus le quart de sa phase éteinte, et il ne
  revient qu'avec une trame, au plus une fois par fenêtre de garde `STATUS_LED_RX_GUARD_MS`
  (1,5 s). Une rafale ne fait donc pas de guirlande, et la LED reste allumée presque tout le
  temps. Des assertions à la compilation tiennent ces rapports si les constantes changent.
- Seulement en bleu fixe : une trame captée en magenta ou en bleu clignotant est oubliée, et ne
  fait pas de creux plus tard.

La tache radio ne touche pas la LED : `status_led_rx_flash()` pose un drapeau atomique, et la
tache de la LED, seule propriétaire des broches, le consomme. Sur une carte sans LED RGB, la
fonction ne fait rien.

## Pas de retour au launcher dans ce firmware

Le retour au launcher ISNO se fait dans le chargeur du launcher (3 appuis sur SW1), pas dans
OpenProfalux. SW2 ne peut pas servir : sur la Super, C12 (4,7 µF entre BOOT et EN) remet la puce
à zéro en mode téléchargement dès qu'on appuie dessus, et aucun logiciel ne peut lire cet appui.
SW2 reste le téléchargement natif.

## Lancer

Depuis la racine du dépôt :

```bash
cd firmware/test/status-led
python3 ../../../tools/gen_board.py ../../../boards/isno-super.json board_pins.h ../../../boards/mikrobus/oled-c.json
cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
   -I ../../main -I . main/test_main.c ../../main/status_led.c \
   -o status_led_host_test
./status_led_host_test
python3 check_board_header.py
python3 check_wiring.py
./mutations.sh
```

## Ce qui est vérifié

| Contrôle | Ce qu'il refuse |
|---|---|
| `main/test_main.c` (T0 à T8) | un lien montré avec la mauvaise couleur ou le mauvais rythme, deux liens qui se ressemblent, une polarité inversée, une luminosité qui n'est pas celle du canal, un éclat de réception hors bleu fixe, sans fenêtre de garde, qui ne rend pas le bleu fixe ou qui ne survit pas au débordement de l'horloge |
| `check_board_header.py` | une broche, une luminosité ou une polarité engendrée qui n'est pas celle déclarée, une LED donnée à une carte qui n'en déclare pas, une déclaration incomplète acceptée |
| `check_wiring.py` | un Wi-Fi qui ne dit pas à la LED chacun de ses changements, une LED prise tard au démarrage, un pilote sans ses trois canaux, une broche de la LED touchée hors du pilote, un éclat qui n'est pas demandé par `shutters_on_rx` à chaque nouvel appui, demandé d'ailleurs, ou jamais consommé par la tache de la LED |
| `mutations.sh` | vingt-trois défauts injectés dans une copie du code ; chacun doit faire échouer le contrôle qui le garde |

Ce que le banc ne prouve pas : la couleur réellement vue sur la carte. Elle se vérifie sur une
Super v1.1.
