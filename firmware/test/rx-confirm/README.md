# Banc de test de la confirmation des trames reçues

Teste `rx_confirm.c`, compilé **tel quel**, sur PC. Une trame reçue n'est
retenue que confirmée par une seconde trame identique de la même rafale :
mêmes 64 premiers bits (code tournant, serial, bouton), bits VLOW et Repeat
ignorés (issue #39). La fenêtre est **adaptative** : confirmation rapide sous
500 ms en réception dense, jusqu'à 4 s en réception faible (le champ `weak` le
signale), au-delà c'est un nouvel appui ; dans tous les cas il faut deux trames
identiques. L'unité est **pure** (aucune dépendance ESP-IDF), donc un simple
`gcc`/`clang` suffit.

Seule exception, la **trame isolée d'une télécommande connue** (issue #195) :
les murales Eveno n'émettent qu'une trame par appui, même bouton tenu. La
tâche d'écoute (`rx_task`, `radio.c`) décide par `rx_accept`. Une trame isolée
complète (66 bits), d'une télécommande enregistrée et non ignorée, avec un seul
bit de bouton, est mise **en attente**. Elle n'est livrée que si elle reste
seule pendant `RXC_LONE_HOLD_US` (300 ms), ou si une autre télécommande parle.
Si la même télécommande reparle, sa répétition confirme par la paire comme
avant, ou la trame en attente, sans doute abîmée, est jetée. Une télécommande
qui répète garde donc la garantie de #39, et la latence ajoutée ne touche que
les murales.

## Lancer

```bash
firmware/test/rx-confirm/run.sh         # banc et câblage
firmware/test/rx-confirm/mutations.sh   # témoins : chaque mutation doit faire échouer run.sh
```

`run.sh` compile `rx_confirm.c` **tel quel** avec `main/test_main.c`, le lance,
puis passe `check_wiring.py`. Il rend 0 si tout passe, 1 sinon.

## Ce qui est vérifié

| Test | Scénario | Attendu |
|---|---|---|
| T0 | Deux trames identiques (Repeat 0 puis 1) | La 1re seule n'est pas retenue, la 2e confirme ; trame de 66 bits disponible |
| T1 | Un bit faux dans le serial | Pas de confirmation, ni du fantôme ni par lui |
| T2 | VLOW et Repeat différents | Confirmée (bits 64 et 65 ignorés) |
| T3 | Fenêtre adaptative : repeat rapide, repeat lent, au-delà du plafond | Rapide = confirmée (`weak` faux) ; lente = confirmée (`weak` vrai) ; au-delà de 4 s = nouvel appui |
| T3bis | Trame isolée puis une trame différente 1 s après | Jamais confirmée : la sécurité #39 tient avec la fenêtre longue |
| T4 | Trames coupées (60, 64 bits) | 60 bits ignorée ; 64 bits confirme, mais pas de trame complète sans 66 bits |
| T5 | 1re trame complète, 2e coupée | La trame complète retenue est la 1re |
| T6 | Autre code tournant | La série repart de zéro |
| T7 | Règle de la trame isolée | Acceptée seulement à 66 bits, télécommande connue, un seul bit de bouton |
| T8a | Murale : une trame, puis rien | En attente, livrée à `RXC_LONE_HOLD_US` avec son RSSI, une seule fois |
| T8b | Télécommande qui répète | La paire confirme ; aucune livraison isolée en plus |
| T8c | 1re trame abîmée, puis les bonnes | L'abîmée n'est jamais livrée ; les bonnes confirment |
| T8d | Télécommande inconnue | Jamais livrée seule (#39 entière) |
| T8e | Une autre télécommande parle | Chacune a son attente : la 1re est livrée à son échéance, pas avant, puis la 2e ; deux attentes échues ensemble partent l'une après l'autre |
| T8f | 64 bits, ou deux bits de bouton | Jamais livrée seule |
| T8g | Écoute en pause plus de 4 s | La trame en attente est oubliée, jamais livrée en retard |
| T8h | Paire confirmée puis 3e copie abîmée, puis un appui après une pause | La copie n'est jamais livrée, l'appui suivant l'est |
| T8i | Deux trames seulement, la 2e abîmée (code tournant) | Aucune des deux n'est livrée (revue Codex de la PR #196) |
| T8j | Échéance passée pendant la fenêtre d'écoute, puis un autre appui de la même murale | Le 1er appui est livré avant le 2e, puis le 2e ; avant l'échéance rien n'est livré ; une répétition identique tardive confirme une seule fois |
| T8k | Réception clairsemée : paire, puis copie abîmée à 625 ms, puis un vrai appui à 1,5 s | La copie (2 bits du code tournant) n'est jamais livrée, l'appui l'est ; 5 bits différents comptent comme un appui |
| T8l | Murale A abîmée, puis B, puis la bonne répétition de A | La copie abîmée de A n'est jamais livrée (revue Codex de la PR #196) |
| T8m | La carte émet (STOP depuis HA) pendant qu'un appui attend | L'appui, plus ancien que l'ordre, est abandonné ; un appui suivant est livré |
| T8n | 1re trame coupée à 64 bits, puis la répétition complète | Abîmée, elle n'est jamais livrée seule ; intacte, elle confirme la paire |
| T8o | A attend pendant que B répète toutes les 125 ms pendant 5 s | A est livrée une fois, en même temps qu'une confirmation de B, et B confirme toujours |

## Câblage

`check_wiring.py` lit `radio.c` et `shutters.c`, commentaires retirés, et exige :

- `rx_task` décide par `rx_accept`, sans appeler `rx_confirm_push` lui-même ;
- `rx_task` livre les deux verdicts : la trame confirmée, et la trame isolée avec son RSSI, et retient pour chacun la radio qui l'a reçue (`s_rx_radio`, pour l'écran) ; venus ensemble, les deux sont livrés, la trame isolée d'abord ;
- `rx_task` demande au rappel `s_known` si la télécommande de la trame est connue, et passe la réponse à `rx_accept` ;
- `radio_set_known_serial` range ce rappel ;
- `shutters_init` l'enregistre avant `radio_start` ;
- `known_remote_serial` exige une télécommande enregistrée et non ignorée ;
- `radio_take` compte chaque prise de la radio, et `rx_task` abandonne alors les trames en attente de toutes ses radios (`rx_lone_drop_held`), avant `rx_accept`.

`mutations.sh` injecte 28 défauts, chacun dans une copie : chaque appel retiré
(`rx_accept`, la livraison isolée, la radio retenue, la question « connue », le
rangement du rappel, son enregistrement, le filtre des télécommandes ignorées),
et des défauts de la décision (plusieurs bits de bouton, télécommande inconnue,
trame abîmée livrée, livraison sans attente, livraison en retard, livraison
double, copie abîmée après une paire, deux trames différentes, appui échu
effacé par le suivant, copie abîmée tardive, seuil de copie, attente libérée par une autre télécommande, attente jamais livrée sans trame, trame en attente gardée après un ordre de la carte, attentes retenues par une paire confirmée, un seul des deux verdicts livré, première trame de 64 bits oubliée).
