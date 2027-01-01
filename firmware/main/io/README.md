# Module io-homecontrol (1W)

Couche protocole reprise du projet **rspaargaren/iown-home** (licence **CC0-1.0**, domaine
public) : construction/lecture de trames, crypto AES-128, HMAC, CRC16, constantes. La config
registres CC1101 2-FSK est reprise de **samr037/iohc-flipper** (`radio_cc1101_regs.h`, licence
**MIT**) : ~38 383 bps, deviation ~19 kHz, sync **0x57FD**, canaux 868,25 / 868,95 / 869,85 MHz,
FIFO longueur fixe.

- `iohome_frame.*` : trames (serialize/parse), appelle `crypto` pour HMAC et CRC.
- `iohome_crypto.*` : AES-128, HMAC, CRC16.
- `iohome_constants.h` : definitions communes.
- `io_framer.*` / `io_unframer.*` : encapsulation UART 8N1 des octets io dans la FIFO.
- `io_radio.*` : config CC1101 io, emission/reception par la FIFO. Preambule de reveil de 500 ms
  sur la 1re trame d'une rafale (le recepteur d'un moteur solaire dort), 10 ms ensuite.
- `io_send.*` : un appui bouton 1W (commande 0x00), calque sur une trame captee de la vraie
  telecommande.
- `io_pair.*` : profil d'emission, identite tiree au hasard, transfert de cle 0x30.
- `io_store.*` : cle, profil et compteur roulant par source (NVS, namespace `iohc`).

## Appairer un volet io (`POST /api/io/pair/1w`)

L'ecran « Ajouter un appareil » enchaine trois gestes :

1. **Capter une commande** de la telecommande d'origine (`POST /api/io/sniff`, `kind` = `cmd`) : elle donne la
   destination, le gabarit de la charge utile, le bit basse consommation et la porteuse reelle.
2. **Capter le PROG** (`kind` = `enroll`, `cmd` = la trame du geste 1) : le `0x30` de cette telecommande, ou son
   `0x2e` quand elle n'emet que lui (vu sur des Velux 3ZR B01). Rien n'est emis.
3. **Appairer** : champs `cmd`, `enroll` (ou `moved` si le volet a fait son va-et-vient sans que le PROG soit
   entendu), `overlay` (octets d'action declares par marque dans `profiles.json`) et `freq_khz`.

A chaque appairage, le boitier tire une identite neuve (adresse et cle, alea materiel), la range en NVS, puis emet
la paire `0x30`, ou la suite complete d'une telecommande Somfy (`0x30`, `0x20`, `0x2e`) quand la marque est Somfy
(`man_id` 02). La marque vient du `0x30` capte, sinon du champ `man_id` envoye par le profil. Un appairage qui n'aboutit pas, comme un volet supprime, oublie son identite. Sans place dans la
liste des appareils, l'appairage est refuse avant d'emettre.

La sauvegarde JSON de la configuration n'exporte ni les cles ni les compteurs io : un volet io restaure sur une
memoire effacee refuse d'emettre, et doit etre appaire de nouveau. `/api/io/erase` vide toutes les identites.

## Commandes et position

Une commande = une rafale de 4 trames au meme compteur, reserve en NVS avant l'emission : bit LPM
(0x20) sur la 1re seulement, CRC recalcule pour les suivantes, comme la vraie telecommande. Pas de
nouvel essai automatique (batterie des moteurs solaires). Les volets io passent par la decouverte
HA et le suivi de position par temps de course communs ; une position intermediaire ajoute une
rafale STOP. Leur compteur vit dans `io_store`, hors des topics partages `counter/<serial>` et
`busy/<serial>` ; l'interrupteur « obeir aux ordres MQTT » s'applique. En 1W le moteur ne repond
rien : la position est estimee. Les appuis sur la telecommande d'origine sont suivis si tous les appareils du boitier
sont en io (voir `docs/IO-HOMECONTROL.md`).

## Correction de frequence

Reglage systeme `io_freq_offset_khz` (`/api/config`, onglet Systeme) : entier de -100 a 100,
0 par defaut, NVS `cfg/io_offset`. Corrige le quartz du module sur les seuls canaux io ; la
porteuse OOK n'est pas touchee. Un module M5Stack decale de -58 kHz (868 345 au lieu de 868 403
en Profalux) ne recoit ni n'est recu en io sans `-58`.

Valide sur un volet solaire Velux (telecommande 3UR B01, type 860963) et trois volets filaires (3ZR B01), et sur un moteur
Somfy io (lecanard38, le 2027-01-01). Banc hote :
`make -C firmware/test/io-1w test`. Voir `docs/IO-HOMECONTROL.md` et l'issue #87.
