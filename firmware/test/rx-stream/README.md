# Banc de l'écoute continue

Sur la Super (ESP32-S3), l'écoute permanente travaillait par fenêtres de 250 ms (`radio.c`). Chaque
fenêtre réglait la puce, réarmait le RMT, vidait la file, et finissait sur un SIDLE. Une rafale de
télécommande à cheval sur deux fenêtres était jetée, et une fenêtre ne rendait qu'une trame au plus.
Or la confirmation (`rx_confirm`, #39) demande deux trames identiques : sur un appui court, la seconde
manquait souvent. Constaté le 2026-12-21 sur une Super v1.1 : « ça capte mais pas tout le temps ».

`firmware/main/rx_stream.c` rend l'écoute **continue**. Le DMA de réception est un anneau, et la puce
reste en RX d'une fenêtre à l'autre. À chaque événement, la partie non consommée **et sûre** de l'anneau
est recopiée à plat et décodée. Elle est sûre parce que le DMA a pu prendre jusqu'à
`RX_EVENT_QUEUE_DEPTH + 1` descripteurs d'avance sur le dernier événement traité : ces descripteurs ont
déjà écrasé les plus vieux symboles de l'anneau. Une seule constante règle à la fois la file et cette
zone.

Une répétition qui s'arrête faute de données est **en cours** (`keeloq_decode_tail`). Elle ne compte
pas dans la trame rendue et elle est gardée pour le décodage suivant, sauf en fin de réception. Une
répétition n'est donc complète à 64 ou 65 bits que si un silence la suit, et une trame coupée au bord
d'un descripteur garde ses 66 bits.

La règle #39 tient : une trame rendue consomme ses répétitions complètes, donc deux trames confirmées
viennent toujours de deux émissions distinctes. Toute autre opération sur la puce arrête d'abord
l'écoute : `radio_take` dans `radio.c`, et `cc1101_rx_listen_stop` en tête des fonctions de `cc1101.c`
qui la pilotent.

## Lancer

Dans l'image `espressif/idf:v6.1`, car le banc compile `rx_dma.h` avec la constante DMA de l'IDF :

    firmware/test/rx-stream/run.sh          # simulateur et câblage
    firmware/test/rx-stream/mutations.sh    # témoins : chaque mutation doit faire échouer run.sh

`main/test_main.c` compile `rx_stream.c`, `keeloq_decode.c` et `rx_confirm.c` **tels quels**, avec le
découpage compilé (`rx_dma.h`, `rx_frames.h` engendré depuis `profiles.json`) et la forme de trame que
`run.sh` lit dans `hardware_config.h` (préambule, en-tête) et `rx_confirm.h` (bits). Il simule des
appuis (Te 400 µs, 18 ms de garde) avec du bruit de démodulation à 0, 300 et 1500 impulsions par
seconde. Il simule aussi le RMT (fin de réception après 32 ms de silence) et l'anneau DMA. Deux écoutes
sont rejouées sur les mêmes signaux, la continue et celle par fenêtres de la 0.2.22 corrigée.

| Appui de | continue | par fenêtres (bruit 0 / 300 / 1500) |
|---|---:|---:|
| 1 trame | 0 % | 0 / 0 / 0 % |
| 2 trames | 100 % | 0 / 0 / 13 % |
| 3 trames | 100 % | 35 / 37 / 54 % |
| 4 trames | 100 % | 67 / 45 / 43 % |
| 6 trames | 100 % | 86 / 88 / 77 % |

Le banc exige :

- l'écoute continue capte tout appui de 2 trames ou plus ;
- aucun appui d'une trame n'est jamais confirmé (#39), pour les deux écoutes ;
- toute trame rendue a ses 66 bits ;
- le témoin intégré : l'écoute par fenêtres perd des appuis.

Il rejoue aussi le consommateur en retard de 0 à 8 événements (la profondeur de la file) : un appui
d'une trame n'est jamais confirmé ni rendu deux fois. Bouton tenu 30 trames (l'anneau reboucle) : 30
sur 30. Avec la file qui déborde au rebouclage, alignée sur la carte (la perte réarme le RMT et
l'anneau repart de zéro) : au moins 24 trames sur 30, pire cas mesuré 24. Avec une perte non signalée :
au moins 24 sur 30, et jamais de confirmation d'un appui d'une trame.

`check_wiring.py` contrôle quatre points :

- l'écoute ne s'arme qu'une fois, passe chaque événement à `rx_stream_event`, et ne fait ni SIDLE ni
  `rmt_disable` hors de la récupération des pertes, testée à chaque tour ; l'armement arrête d'abord
  l'écoute et ne met GDO0 en entrée qu'après sa dernière écriture de registre ;
- dans `radio.c`, toute prise du mutex hors `rx_task` passe par `radio_take` ;
- la file et chaque `rx_stream_reset` utilisent `RX_EVENT_QUEUE_DEPTH` ;
- règle inverse sur toutes les fonctions publiques de `cc1101.h` : celle dont le corps touche la puce
  commence par `cc1101_rx_listen_stop`. Sont exemptées deux lectures d'état (`cc1101_read_reg`,
  `cc1101_get_rssi`) et le cycle de vie de l'écoute (`cc1101_init`, `cc1101_rx_listen_bits`,
  `cc1101_rx_listen_stop`).

`mutations.sh` injecte 16 défauts, chacun dans une copie : une trame rendue sans consommer ses
symboles ; une répétition en cours comptée ; une répétition coupée au bord tenue pour complète ; une
zone sûre qui ignore la file ; une file créée plus profonde ; un armement sans la profondeur ; la
répétition entamée consommée ; un événement non contigu décodé avec ce qui précède ; un réarmement à
chaque fenêtre ; un SIDLE en fin de fenêtre ; une perte sans réarmement ; `radio_take` sans arrêt ;
une émission qui prend le mutex directement ; une émission KeeLoq sans arrêt ; une écriture de
registre sans arrêt ; un armement qui met GDO0 en entrée avant ses écritures.
