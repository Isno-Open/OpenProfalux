# Banc des décodeurs de l'écoute

`firmware/main/rx_decoders.c` lit, au niveau des symboles RMT, les protocoles de l'écoute permanente :
KeeLoq (868, `keeloq_decode.c`), Somfy RTS et CAME TOP-432 (433). Chacun est écrit en miroir de
l'encodeur du dépôt, avec les constantes de son moteur (`somfy_rts.h`, `came_tx.h`). Le catalogue
(`profiles.json`, `rx.decoder`) dit quel décodeur écoute sur quelle bande.

    firmware/test/rx-decoders/run.sh          # un compilateur C suffit
    firmware/test/rx-decoders/mutations.sh    # témoins : chaque mutation doit faire échouer run.sh

Le banc fait l'aller-retour avec les **vrais** encodeurs : `somfy_rts_pack` et `somfy_rts_tx_pulses`
pour Somfy, `came_tx_build_frame` (sorti dans `came_frame.c` pour se compiler sur PC) pour CAME. Leurs
impulsions deviennent des symboles RMT, avec une dérive de 0 à 12 % et des parasites de démodulation.
Il exige :

- chaque trame redonnée à l'identique : 400 sur 400 pour Somfy, 400 sur 400 pour CAME ;
- une rafale redonnée trame par trame, jamais deux fois la même émission (Somfy 4 sur 4, CAME 7 sur
  8 : la première trame d'une rafale CAME n'a pas de silence avant elle) ;
- une trame coupée par la fin des données gardée pour la suite, et rien rendu ;
- une somme de contrôle Somfy fausse refusée. Elle est faussée sur la trame logique : un bit retourné
  sur le fil passe souvent la somme, car le désobscurcissement le reporte sur deux octets au même rang
  de quartet. C'est le protocole, et la double confirmation (#39) couvre ce cas ;
- aucune confusion : Somfy, CAME et KeeLoq (868) ne se lisent que par leur décodeur ;
- les champs du journal (adresse, commande, code tournant ; code fixe CAME sans code tournant).

`mutations.sh` injecte 6 défauts : somme non vérifiée, tolérance trop étroite, bas d'une cellule CAME
non vérifié, ancre CAME consommée, trame Somfy en cours non gardée, trame CAME en cours non gardée.
Il n'y a pas de témoin pour la vérification Manchester ni pour l'ancre CAME sur un silence : ce sont
des défenses redondantes, qu'aucun signal du banc ne sépare.
