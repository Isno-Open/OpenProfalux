# Matériel compatible

Liste du matériel testé avec OpenProfalux, tenue à partir des retours (forum, issues).
Une ligne = un retour vérifié. Chaque ligne porte la photo de la télécommande quand un
testeur l'a fournie.

- **rejeu** : capturer une commande de la télécommande d'origine puis la réémettre.
- **enrôlement** : créer une identité que le moteur apprend, après avoir capté une fois sa télécommande d'origine.

Tableau bilingue : une cellule qui diffère entre les langues s'écrit « français // anglais ».
Sur isno.fr, chaque article n'affiche que sa langue ; ici sur GitHub, les deux sont visibles.

| Marque // Brand | Modèle // Model | Télécommande // Remote | Fréquence // Frequency | Rejeu // Replay | Enrôlement // Enrollment | Retour // Report |
|---|---|---|---|---|---|---|
| Profalux | gamme PFX (référence du projet) // PFX range (project reference) | ![Profalux MAI-EMPXMUR, photo @valentinni192](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/mai-empxmur.webp) | 868,350 à 868,425 MHz selon la génération // 868.350 to 868.425 MHz depending on generation | oui | oui | #34 |
| Profalux | NeoSol S300 Stella AT | ![Profalux NeoSol MAI-SOLTS, photo @eleroy](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/neosol-mai-solts.webp) | ~868,383 MHz (personnalisée, à confirmer) ; bit de répétition // ~868.383 MHz (custom, to confirm); repeat bit | NA | oui | #1 |
| Profalux | MOT-PX3R10 (moteur solaire) // MOT-PX3R10 (solar motor) |  | 868 MHz, bit de répétition // 868 MHz, repeat bit | NA | oui | #59 |
| Profalux | JX02XE 10R-56 (Stella NeoSol, solaire) // JX02XE 10R-56 (Stella NeoSol, solar) |  | 868 MHz, bit de répétition // 868 MHz, repeat bit | NA | oui | #59 |
| Profalux | NeoSol, télécommande murale NeoSol One (3 volets) // NeoSol, NeoSol One wall remote (3 shutters) |  | 868 MHz (profil NeoSol R8), bit de répétition // 868 MHz (NeoSol R8 profile), repeat bit | non | oui | XIAO ESP32C3 + CC1101 M115 |
| Profalux | VISIO Monobloc (MAI-EMPX-B1) | ![Profalux MAI-EMPX-B1, photo @MaxFrakass](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/mai-empx-b1.webp) | 868,350 MHz, profil R6 // 868.350 MHz, R6 profile | non | oui | #35 |
| Profalux | Monobloc E4 (vers 2010) : moteur filaire Somfy LT et platine radio séparée LF10-20 7175020 // E4 monobloc (around 2010): wired Somfy LT motor and separate LF10-20 7175020 radio board | ![Platine radio Profalux LF10-20 7175020, photo @X1334200](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/profalux-platine-lf10-20.webp) | 868,357 MHz, profil R7 (MAI-RDPX / RDTELPX), télécommande MAI-EMPX // 868.357 MHz, R7 profile (MAI-RDPX / RDTELPX), MAI-EMPX remote | non | oui | #137 |
| Eveno | Zuni-R (OPY Zuni R) | ![Eveno Zuni-R, photo @azriek](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/eveno-zuni-r.webp) | 868,33 MHz (profil Eveno), à trouver au calage // 868.33 MHz (Eveno profile), found by auto-tuning | oui | oui | #3, #100 |
| Eveno | interrupteur mural sans fil à trois boutons (modèle non indiqué), volets Profalux // three-button wireless wall switch (no model number), Profalux shutters | ![Interrupteur mural Eveno, photo @vincentleray](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/eveno-murale.webp) | 868,33 MHz // 868.33 MHz | oui | NA | #195 |
| FranciaFlex | M4G | ![FranciaFlex M4g, photo @lecanard38](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/m4g.webp) | 868 MHz | NA | oui | forum HACF // HACF forum |
| Somfy | récepteur Soliris RTS + moteur J4 WT (appairage PROG) // Soliris RTS receiver + J4 WT motor (PROG pairing) | ![Somfy Situo RTS, photo @Machin77](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/somfy-situo-rts.webp) | 433,42 MHz (Somfy RTS) // 433.42 MHz (Somfy RTS) | NA | oui | #73 |
| Velux | volets roulants io-homecontrol, solaire et filaires (dès la version 0.2.24) // io-homecontrol roller shutters, solar and wired (from version 0.2.24) | 3UR B01, 3ZR B01 ![Velux 3ZR B01, photo @joe288](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/velux-3zr-b01.webp) | 868,95 MHz (io-homecontrol) // 868.95 MHz (io-homecontrol) | NA | oui | #87, #118 |
| Somfy | volet roulant io-homecontrol, modèle du moteur à préciser (dès la version 0.2.25, un seul retour) // io-homecontrol roller shutter, motor model to be specified (from version 0.2.25, a single report) |  | 868,95 MHz (io-homecontrol) // 868.95 MHz (io-homecontrol) | NA | oui | #87 |
| CAME | portail, récepteur AF43S // gate, AF43S receiver | TOP-432 (EV/EE/NA) | 433,92 MHz (code fixe OOK) // 433.92 MHz (fixed OOK code) | oui | NA | #102 |

Colonnes Rejeu et Enrôlement : « oui » = confirmé par un retour, « non » = testé sans succès,
NA = non renseigné (non testé).
Replay and Enrollment columns: yes = confirmed by a report, no = tested without success,
NA = not reported (not tested).

Un retour à ajouter ? Ouvrez une issue avec la marque, le modèle, l'année d'installation,
la fréquence, le profil radio choisi, la carte et le module utilisés, et ce qui a fonctionné
(rejeu, enrôlement, ou les deux).

## Particularités connues

**Enrôlement, les deux signes à connaître (aller-retour et délai).** À la fin de
l'apprentissage, deux choses trompent souvent :

- **l'aller-retour de confirmation est facultatif.** Certains moteurs font un petit
  aller-retour pour signaler « c'est appris », d'autres ne bougent pas du tout. Les deux
  cas sont normaux : l'absence d'aller-retour ne veut pas dire que l'enrôlement a échoué.
- **il faut attendre une dizaine de secondes avant de tester une commande.** Le moteur ne
  répond pas immédiatement ; tester tout de suite donne l'impression d'un échec alors que
  l'enrôlement a réussi. C'est le piège le plus fréquent.

Retours concordants : lecanard38 sur FranciaFlex M4G (« si on teste sans attendre, ça ne
marche pas », et pas d'aller-retour sur ce moteur), eleroy sur NeoSol S300 (issue #1) et
joha38 sur moteur solaire (issue #59). Le délai est encore plus marqué sur les moteurs
solaires, qui n'écoutent la radio que par intermittence pour économiser leur batterie.

**NeoSol et moteurs solaires, bit de répétition** : sur NeoSol S300 et sur les moteurs
solaires Profalux, l'enrôlement et le pilotage sont plus fiables avec le **bit de répétition** (« émettre
comme la télécommande ») activé. Ce réglage n'est plus global (issue #111) : il se règle par
appareil, dans le panneau avancé de l'assistant d'ajout (déjà sur ON avec le profil NeoSol), ou
dans Appareils → Mes appareils → Modifier. Retours concordants : eleroy sur NeoSol 300 (issue #1), joha38 sur MOT-PX3R10
solaire de 2020 (issue #59, confirmé sur deux modules radio) et, chez le même testeur, sur
un moteur solaire récent **JX02XE 10R-56 (Stella NeoSol) de 2026**. La même méthode, preset
NeoSol et bit de répétition, pilote les quatre volets, anciens et récents mélangés.

⚠️ À confirmer, fréquence du NeoSol S300 Stella : un second retour sur ce moteur n'a réussi
l'enrôlement qu'en **forçant une fréquence personnalisée autour de 868,383 MHz** (profil
NeoSol R8), le défaut Profalux (868,425) ne captant pas sa télécommande. Le bouton **« Caler
sur ma télécommande »** donne la valeur exacte à viser. Valeur à confirmer sur d'autres
exemplaires.

**FranciaFlex M4G** : le moteur n'accepte qu'un **nombre limité de télécommandes**. Une
fois ce nombre atteint, l'enrôlement d'un nouvel émetteur échoue sans message, et il faut
réinitialiser le moteur pour repartir.

Un signe utile pour s'en assurer : la télécommande d'origine d'un volet saturé continue
d'**apparaître dans le journal radio** du boîtier, sous le nom qu'on lui avait donné. La
réception fonctionne donc, c'est bien le moteur qui refuse. Si l'enrôlement échoue alors
que les trames arrivent, chercher du côté du moteur et non du boîtier.

Même moteur, deux points où la procédure d'enrôlement diffère de celle décrite au départ :
le volet doit être **descendu de quelques lames** et non en butée haute, et le moteur ne
fait **pas d'aller-retour de confirmation** à la fin.

**Profalux radio 868, position de départ (profil R6)** : la notice Profalux NB021 (étape 5, ajouter un
2ème émetteur) demande de placer le volet **à 5 cm sous la butée haute** avant de commencer, puis, dans
la minute et avec la télécommande d'origine : montée (arrêt seul), descente 3 s, stop, montée (arrêt
seul). Relevé sur une MAI-EMPX-B1 dont le rejeu est refusé (868,334 MHz, TE 468 µs) : essai commencé
volet déjà en haut, sans la première montée au journal radio, échec ; même réglage, départ 5 cm plus
bas et tous les gestes reçus, réussite avec le mouvement de confirmation.

**Eveno Zuni-R** : les télécommandes émettent à **868,33 MHz**, environ 100 kHz sous
Profalux (868,425 MHz), au bord de la bande passante de réception. Avec le profil Profalux,
elles ne sont pas captées, même collées à l'antenne. Choisir le profil radio **Eveno** dans
Système > Appareil (ou `"radio_profile":"eveno"` dans `POST /api/config`). Pour une autre
marque, le profil **personnalisé** prend une fréquence en kHz, dans la plage autorisée de la
carte.

Les deux méthodes sont confirmées sur Eveno. azriek pilote ses volets par **rejeu**, et a aussi
**enrôlé** une télécommande virtuelle avec le profil Profalux (issue #3). Chez mahikan54, le rejeu
ne fait pas bouger le volet, mais l'enrôlement réussit après un calage à **868,43 MHz** (issue
#100). Si le rejeu reste sans effet, passer donc à l'enrôlement. vincentleray pilote cinq volets par
rejeu, chaque interrupteur mural étant cloné sur un LILYGO T-Embed CC1101 (issue #195). Jusqu'à la
version 0.2.23, pour cloner une télécommande Eveno, choisir **Profalux** puis **Cloner** ; ensuite, la
marque **Eveno** le propose directement.

**Interrupteurs muraux Eveno, suivi de position** : ils n'émettent qu'**une seule trame** par
appui, même bouton tenu. Jusqu'à la version 0.2.23, le boîtier les apprend mais ne suit pas leurs
appuis. La version suivante les suit, une fois l'interrupteur enregistré (issue #195, relevé et
corrigé par vincentleray, PR #196).

**Profalux, fréquence selon la génération** : la porteuse Profalux n'est pas unique, elle a
baissé au fil des générations. Récente ≈ **868,425 MHz** (profil `profalux` par défaut), vers
2011-2012 ≈ **868,400 MHz**, plus anciennes ≈ **868,350 MHz**. Symptôme typique : le boîtier
capte quelque chose (RSSI fort, log « entête HCS OK mais N bits »), mais aucune trame
complète, et seules les télécommandes récentes s'apprennent. Dans ce cas, choisir
**Fréquence personnalisée** dans Système > Appareil et essayer **868350** puis **868400**, en
relançant l'apprentissage à chaque valeur, télécommande près de l'antenne. Une fois
l'identité captée, le pilotage fonctionne même revenu sur le profil Profalux. (issue #34 :
valentinni192 capté à 868,400 ; marcusboludo, 9 anciens volets, à 868,350.) Autre retour,
issue #59 : joha38, deux volets dont la télécommande MAI-EMPX-B1 n'était pas détectée au
défaut ; le calage automatique a trouvé **868,320 MHz**, l'enrôlement a réussi à cette
valeur, puis les quatre volets ont continué de répondre une fois revenu sur le profil
Profalux. Le calage de fréquence (Système > Appareil) est donc le bon réflexe quand une
télécommande ne se capte pas au défaut.

**Volet à moteur filaire et platine radio séparée (issue #137).** Sur certains volets
Profalux des années 2010, le moteur n'a pas de radio : c'est un moteur filaire Somfy LT, avec
sa manœuvre de secours (boutons blanc et jaune sur la tête), et la radio est une platine
Profalux à part dans le caisson. Chez X1334200 (monobloc E4, platine LF10-20 7175020), le
rejeu ne fait rien, mais l'**enrôlement** réussit à **868,357 MHz** avec le profil R7
(MAI-RDPX / RDTELPX), sur un ESP32-C3 SuperMini et un CC1101. Deux réflexes : caler d'abord
la réception du boîtier sur la fréquence de la télécommande (Système > Appareil), et si un
ordre ne passe pas toujours, activer le bit de répétition sur l'appareil.
Les gestes, d'après la notice Profalux NB014 (4.2) et l'essai de X1334200 : volet à mi-hauteur au départ, puis, dans la
minute et avec la télécommande d'origine, montée et stop, descente et stop, montée et stop. Inutile d'aller en butée.

![Étiquette du volet monobloc E4, photo @X1334200](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/profalux-e4-etiquette-volet.webp)

![Tête du moteur Somfy LT avec sa manœuvre de secours, photo @X1334200](https://raw.githubusercontent.com/Isno-Open/OpenProfalux/main/docs/images/remotes/somfy-lt-manoeuvre-secours.webp)

**Velux io-homecontrol** : dans **Ajouter un appareil**, choisir **Velux**, puis suivre les trois étapes
avec la télécommande d'origine. Le bouton **RESET** se tient environ 10 secondes, jusqu'au va-et-vient du
volet. Certaines télécommandes n'envoient alors que la trame de fin : le boîtier l'accepte. La télécommande
d'origine continue de marcher. Le volet ne renvoie rien : sa position est estimée par le temps de course,
et le boîtier ne suit pas les appuis faits sur la télécommande d'origine. Confirmé par vodhash (solaire, 3UR
B01) et joe288 (trois volets filaires, 3ZR B01).

<a id="moteur-somfy-io-plein"></a>
**Somfy io, moteur plein** : le volet fait son va-et-vient à l'appairage, mais n'obéit ensuite à aucun ordre du
boîtier. Penser d'abord à un moteur plein : Somfy annonce [9 télécommandes au
maximum](https://forum.somfy.fr/questions/625320) sur l'Oximo io, et 10 sur une autre fiche. Chaque appairage peut
prendre une place, même si le volet n'obéit pas : ne pas les multiplier. Réinitialiser le moteur en suivant sa notice,
réenregistrer sa télécommande d'origine, puis appairer le boîtier **une seule fois**. Chez lecanard38, le même
appairage, avec la même version, a échoué avant la réinitialisation et réussi après.

*English: if the shutter moves briefly during pairing but then ignores the box, its motor is probably full (Somfy gives
a maximum of 9 or 10 remotes). Do not pair again and again. Reset the motor by following its manual, register the
original remote again, then pair the box only once.*

## À compléter

- Modèles **Profalux** précis validés par le mainteneur, à détailler.
