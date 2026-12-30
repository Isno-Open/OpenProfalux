# Plusieurs boîtiers sur les mêmes volets

Un seul boîtier ne couvre pas toujours toute la maison : murs épais, étages, volets aux deux
bouts. On peut alors poser plusieurs boîtiers OpenProfalux, chacun près d'un groupe de volets,
et les faire travailler ensemble sur les mêmes appareils.

## Ce qui n'a rien à synchroniser : le rejeu

Un volet piloté par **rejeu** (trames captées d'une vraie télécommande Profalux) n'a pas de
compteur à tenir : le moteur Profalux n'applique pas l'anti-rejeu. Chaque boîtier qui a capté
les trames peut les réémettre.

## Ce qui se synchronise : les volets virtuels

Un volet **enrôlé** (Profalux par enrôlement, Somfy RTS) porte une télécommande virtuelle :
une adresse et un **compteur roulant** qui avance à chaque commande. Le moteur refuse un
compteur déjà passé. Deux boîtiers qui portent la même télécommande virtuelle doivent donc
avancer le même compteur, et ne jamais émettre en même temps.

C'est ce que fait le firmware, par le broker MQTT :

| Topic | Contenu | Rôle |
|---|---|---|
| `openprofalux/counter/<serial>` | le compteur, message conservé (*retained*) | après chaque émission, le boîtier publie son compteur ; à la réception, chacun garde **le plus grand**. Un boîtier qui redémarre reprend le niveau. Cinq secondes après chaque connexion, il republie les compteurs que le broker n'a pas, ou qu'il a en retard, jusqu'à ce que le broker les lui rende à jour. |
| `openprofalux/busy/<serial>` | `1` puis `0` | verrou posé **avant** d'émettre et levé après. Un boîtier qui le reçoit refuse d'émettre ce volet pendant ce temps. Le verrou expire seul au bout de 3 s si le boîtier émetteur plante : rien ne reste bloqué. |
| `openprofalux/motion/<volet>` | `{"from":"A1B2C3","dir":0,"closed":532}` : le boîtier (fin de son adresse MAC), le sens (`-1` descend, `0` arrêté, `1` monte) et la fermeture en pour mille | **position partagée** : le boîtier qui lance un volet, l'arrête ou entend sa télécommande l'annonce ; les autres reprennent sa position. Seul l'arrêt est conservé par le broker : un boîtier qui redémarre reprend la dernière position connue. |

Un boîtier qui suit ainsi un volet n'émet rien vers le moteur, et ne publie plus sa propre position sur le broker local
tant qu'il ne l'a pas lui-même commandé : Home Assistant ne voit qu'une valeur.

Ça vaut quelle que soit l'origine de l'ordre : Home Assistant, Domoticz, Jeedom, ou la page web
d'un des boîtiers.

## Mise en place

1. Configurer les volets sur **un** boîtier (enrôlement, calibration), et vérifier qu'ils
   répondent.
2. **Système > Sauvegarde** : télécharger le fichier de sauvegarde. Il contient les volets avec
   leur télécommande virtuelle (adresse et compteur) et la table d'enrôlement.
3. Sur chaque autre boîtier : **Système > Sauvegarde**, restaurer ce fichier.
   ⚠️ La restauration **remplace** la configuration du boîtier : à faire sur un boîtier neuf.
4. Régler **le même broker MQTT** sur tous les boîtiers. C'est la seule condition de la
   synchronisation.

Les boîtiers annoncent alors les mêmes volets, sous les mêmes identifiants : Home Assistant ou
Domoticz n'en voient qu'un exemplaire.

## Limites

- La position partagée demande la même version sur tous les boîtiers : un boîtier plus ancien ne l'annonce pas et
  publie toujours la sienne. Les volets se reconnaissent à leur **nom**, qui doit donc être le même partout.
- Un volet bougé pendant qu'un boîtier est coupé du broker, puis redémarré avant d'y revenir, garde la position du
  broker.

- **Le broker doit de préférence conserver ses messages retenus** quand il redémarre (`persistence true` dans
  Mosquitto). S'il les perd, rien ne repart de zéro : chaque boîtier garde son compteur en mémoire, enregistré avant
  chaque émission, et le republie à la connexion. Mais un boîtier absent à ce moment-là, et en retard, ne se remet à
  niveau qu'une fois connecté avec un autre. Un ordre donné depuis un boîtier coupé du broker n'est connu des autres
  qu'à son retour.
- Sans broker commun, il n'y a pas de synchronisation : deux boîtiers qui portent la même
  télécommande virtuelle finiraient avec des compteurs décalés, et le moteur ignorerait celui qui
  est en retard.
- **Volets io-homecontrol (Velux) : pas de partage.** Leur compteur n'est pas encore synchronisé entre boîtiers,
  même avec un broker commun (il l'est pour les volets virtuels Profalux et Somfy RTS). La
  sauvegarde sert à **remplacer** un boîtier. Pour en utiliser deux, appairer le volet sur chacun : chaque boîtier a
  alors sa propre identité. Restaurer un fichier **récent** : le compteur repart 64 ordres après celui du fichier. Si
  l'ancien boîtier a émis davantage depuis, le volet peut ignorer le nouveau.
- Un volet ajouté **après** la restauration n'existe que sur le boîtier où il a été créé.
  Pour l'avoir partout, refaire la sauvegarde et la restauration.
