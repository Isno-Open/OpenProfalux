# Banc de l'écoute continue

Sur la Super (ESP32-S3), l'écoute permanente travaillait par fenêtres de 250 ms (`radio.c`). Chaque
fenêtre réglait la puce, réarmait le RMT, vidait la file, et finissait sur un SIDLE. Une rafale de
télécommande à cheval sur deux fenêtres était jetée, et une fenêtre ne rendait qu'une trame au plus.
Or la confirmation (`rx_confirm`, #39) demande deux trames identiques : sur un appui court, la seconde
manquait souvent. Constaté le 2026-12-21 sur une Super v1.1 : « ça capte mais pas tout le temps ».

`firmware/main/rx_stream.c` rend l'écoute **continue**. Le DMA de réception est un anneau, et la puce
reste en RX d'une fenêtre à l'autre. À chaque événement, la partie non consommée de l'anneau est
recopiée à plat et décodée. Une trame rendue consomme ses répétitions complètes et **garde** la
répétition encore en cours de réception (`keeloq_decode_tail`). La règle #39 est intacte : deux
trames confirmées viennent toujours de deux émissions distinctes. Toute autre opération sur la puce
arrête d'abord l'écoute : `radio_take` dans `radio.c`, `cc1101_rx_listen_stop` en tête des fonctions
de `cc1101.c` qui pilotent la puce.

## Lancer

    firmware/test/rx-stream/run.sh          # simulateur et câblage (un compilateur C suffit)
    firmware/test/rx-stream/mutations.sh    # témoins : chaque mutation doit faire échouer run.sh

`main/test_main.c` compile `rx_stream.c`, `keeloq_decode.c` et `rx_confirm.c` **tels quels**. Il
simule des appuis : N trames KeeLoq de 66 bits, Te 400 µs, 18 ms de garde, et du bruit de
démodulation à 0, 300 et 1500 impulsions par seconde. Il simule aussi le RMT (fin de réception après
32 ms de silence) et l'anneau DMA (1024 symboles, un événement par descripteur de 64 symboles). Deux
écoutes sont rejouées sur les mêmes signaux, la continue et celle par fenêtres de la 0.2.22 corrigée
(descripteurs de 128).

| Appui de | continue | par fenêtres (bruit 0 / 300 / 1500) |
|---|---:|---:|
| 1 trame | 0 % | 0 % |
| 2 trames | 100 % | 0 / 0 / 19 % |
| 3 trames | 100 % | 35 / 27 / 54 % |
| 4 trames | 100 % | 66 / 50 / 50 % |
| 6 trames | 100 % | 87 / 91 / 75 % |

Le banc exige que l'écoute continue capte tout appui de 2 trames ou plus, et qu'aucun appui d'une
trame ne soit jamais confirmé (#39), pour les deux écoutes. Le témoin intégré exige que l'écoute par
fenêtres perde des appuis. Bouton tenu 30 trames (l'anneau reboucle) : au moins 28 trames rendues. Si
la file déborde au rebouclage, au moins 24.

`check_wiring.py` contrôle trois points :

- l'écoute ne s'arme que si elle ne tourne pas déjà, passe chaque événement à `rx_stream_event`, et
  ne fait ni SIDLE ni `rmt_disable` une fois armée ; seule une perte d'événements (file pleine, peut-être
  la fin de réception, après laquelle le RMT est arrêté) le réarme, et elle se teste à chaque tour ;
- dans `radio.c`, toute prise du mutex hors `rx_task` passe par `radio_take`, qui arrête l'écoute ;
- dans `cc1101.c`, chaque fonction qui pilote la puce commence par `cc1101_rx_listen_stop`.

`mutations.sh` injecte : une trame rendue sans consommer ses symboles, une répétition complète gardée,
la répétition entamée consommée, le rebouclage de l'anneau ignoré, un réarmement à chaque fenêtre, un
SIDLE en fin de fenêtre, une perte d'événements sans réarmement du RMT, `radio_take` sans arrêt, une émission qui prend le mutex directement, une
émission KeeLoq sans arrêt.
