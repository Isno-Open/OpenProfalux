# Profils, protocoles et types

Ce document décrit comment OpenProfalux sait piloter un appareil : ce qui est du code, ce qui est une donnée, et qui
déclare quoi. Il fixe le modèle de l'issue #134. Un utilisateur doit pouvoir ajouter une marque ou un appareil sans
nouveau firmware, tant que l'encodeur existe.

> **État** : les sections 1 à 8 décrivent le modèle, en place depuis la PR #156. La section 0 garde, pour mémoire,
> ce que faisait le code avant (état `270add2`). La section 9 dit ce qui reste à faire.

## 0. Ce que faisait OpenProfalux avant #134

Ce qui suit décrit l'état `270add2`, d'avant le modèle. Il sert à comprendre les fiches anciennes que la migration
reprend. Résumé de l'inventaire complet, [INVENTORY-270add2.md](INVENTORY-270add2.md), où chaque point renvoie au
`fichier:ligne` du code de `270add2`. Ces renvois valent pour ce commit, pas pour la suite.

### 0.1 Qui lit `profiles.json`

Le firmware embarque `firmware/main/web/profiles.json` et le sert sur `/profiles.json`, mais **ne le lit jamais**.
C'est l'interface qui le lit et recopie ses valeurs dans les requêtes ou dans la fiche de l'appareil. Le C n'en garde
que des miroirs écrits à la main (`dev_type.h`, `cover_attrs.c`), vérifiés par le banc `cover-attrs`.

Le fichier contient `devices_max`, `name_max`, `roles` (centrale, zone), `params` (statut de chaque trait), `types`
(`volet` code 0, `portail` code 1, avec `dpad`, `capture`, `positional`, `travel_s`) et six `profils` aux clés
françaises (`marque`, `mecanisme`, `flow`, `nom`) :

| Profil | Type | Parcours (`flow`) | Bande |
|---|---|---|---|
| CAME | portail | `rejeu` | 433 |
| Profalux, cloner | volet | `learn` | 868 |
| Profalux, Eveno, NeoSol, enrôlement | volet | `enrol-pfx` | 868 |
| Somfy RTS | volet | `create-somfy` | 433 |

Lus nulle part : les `note`, `endpoint` de Somfy (l'adresse est en dur dans l'interface), et pour CAME
`tx.encoder`, `short_us`, `long_us`, `repeats`, `gap_us`. Les notes du fichier sur `rx` et `repeats` disent l'inverse
du code : `rx` part bien au firmware, `repeats` et `gap_us` non.

### 0.2 Par protocole

| | Clone KeeLoq | Enrôlement KeeLoq | Somfy RTS | Rejeu CAME |
|---|---|---|---|---|
| Écran | `CaptureFlow.vue` | `EnrolFlow.vue` | `SomfyFlow.vue` | `CaptureFlow.vue` |
| Réglé par appareil | fréquence, TE, bit de répétition, RMT | idem, et la marque | `frame_bits` (56 ou 80), fréquence | fréquence |
| En dur | 10 trames par appui, codage sur l'air, codes 2, 4, 8 | apprentissage code 5, 9 trames × 5 salves ; 4 modèles et leurs routines R6, R7, R8 dans `pfx_enrol.c` ; les gestes dans `EnrolFlow.vue` | 2 trames, timings, codes des boutons | 8 répétitions, silence 12 000 µs |

Défauts relevés :

- un volet Somfy naît **sans marque, avec la fréquence 0 et `frame_bits` 0** : son écran n'envoie que l'adresse ;
- le rejeu CAME rejoue la première trame capturée pour toute commande qui n'en a pas ;
- l'encodeur CAME (`came_tx.c`) est compilé mais **jamais appelé**.

### 0.3 Le type d'un appareil

Un numéro dans la fiche (0 volet, 1 portail), modifiable seul depuis l'édition, sans lien avec le profil.
L'enrôlement et Somfy ne le transmettent pas : un appareil enrôlé naît toujours volet. Le type ne change que
l'interface et le cloud :

- **Home Assistant** reçoit toujours `device_class: shutter`.
- **L'émission** ne dépend pas du type.
- **Le firmware** décide si un appareil a une position sans regarder son type : un portail étalonné serait publié
  positionnel.

### 0.4 Centrale et zone

Les règles diffèrent entre le firmware et l'interface. Pour la zone, l'interface n'accepte que les types positionnels,
et cette règle y est écrite en dur ; le firmware ne regarde pas le type.

### 0.5 Bande et puissance

La fréquence globale d'une radio est contrôlée contre `bands_allowed_khz`. La **fréquence par appareil ne l'est
pas** : ni à l'écriture, ni à l'émission. Si aucune radio ne couvre la fréquence, la radio active est recalée au lieu
de refuser. `max_dbm` n'est lu par aucun code.

## 1. Cinq niveaux

| Niveau | Nature | Ce qu'il porte | Exemples |
|---|---|---|---|
| **encodeur** | du code | ce qui se calcule : cryptographie, clés, fabrication des trames | `keeloq`, `somfy-rts`, `io-homecontrol`, `fixed-code`, `raw-replay` |
| **protocole** | une donnée, sur un encodeur | la structure de la trame, les commandes, la trame d'apprentissage, la procédure d'ajout, ce qu'il calcule lui-même | `profalux`, `rts`, `io`, `came` |
| **type** | une donnée | une famille d'appareils : son entité Home Assistant et les commandes qu'elle exige | `volet`, `portail` |
| **profil** | une donnée, sur un protocole et un ou plusieurs types | une marque, la radio, les boutons et ce que chacun émet, le statut de test | Profalux, Franciaflex, Somfy, Velux, Portail CAME |
| **appareil** | la fiche sur le boîtier | son profil, son identité, son compteur, ce qui a été mesuré chez lui | « Volet chambre » |

Seuls les **encodeurs** demandent du firmware. Tout le reste se déclare.

Le mot « moteur » est réservé au moteur de l'appareil (celui du volet ou du portail, qui apprend une télécommande).

## 2. L'encodeur

L'encodeur est le savoir-faire écrit en C : coder des bits en durées OOK, chiffrer KeeLoq, obscurcir une trame RTS,
chiffrer io, rejouer une capture. Un encodeur sert à plusieurs protocoles : `fixed-code` sert CAME, et servira Nice FLO,
EV1527 et d'autres, avec des durées et des nombres de bits différents.

### 2.1 Le code fixe

Une télécommande à code fixe envoie la même trame à chaque appui. L'encodeur `fixed-code` (`fixed_code.c`) ne connaît
aucune marque : c'est le **protocole** qui déclare la forme de la trame (`frame`) :

| Champ | Sens | CAME TOP-432 |
|---|---|---|
| `te_us` | durée de base | 320 |
| `bits` | bits du code | 12 |
| `start` | cellule de départ, facultative | `[1, 1]` |
| `zero`, `one` | un bit : [impulsion haute, creux], en multiples de TE ; les deux impulsions hautes diffèrent, le décodage lit leur largeur | `[2, 1]`, `[1, 2]` |
| `order` | poids fort (`msb`) ou faible (`lsb`) d'abord | `msb` |

La copie garde la **capture brute**, comme le rejeu (`raw-replay`). À l'émission, l'encodeur la **décode** et réémet
une trame propre, construite par cette forme : sans les défauts de la démodulation. À la capture, le boîtier vérifie
qu'elle se décode, sinon il ne la garde pas et l'écran demande de rappuyer. Comme les deux encodeurs lisent la même
capture, un appareil copié passe de l'un à l'autre en changeant de profil.

Le décodage lit les **largeurs d'impulsion**, comme le décodeur `OOK_PWM` de rtl_433 : la démodulation retarde le front
montant (sur les captures CAME de Pascal, impulsions raccourcies et creux allongés d'environ 120 µs), ce qui déplace la
frontière entre une impulsion et son creux mais garde l'écart entre une courte et une longue. Ses trois captures
propres donnent toutes le code `0x926` ; la trame que construit l'encodeur est, pour les 4096 codes, celle de
l'ancien `came_tx.c`, que rtl_433 avait relue (banc `firmware/test/catalog`).

Codage PWM seulement pour l'instant ; le PPM (EV1527 « Steffen ») viendra avec son premier profil.

**Aucune clé ni aucune identité ne sort d'un encodeur.** Les profils et les protocoles sont publics (`/profiles.json`
est servi par le boîtier, et le dépôt est ouvert).

## 3. Le protocole

Le protocole est la recette d'une famille de télécommandes, posée sur un encodeur.

| Il déclare | Exemple pour `profalux` |
|---|---|
| son encodeur | `keeloq` |
| sa modulation, s'il est natif (voir 3.4) | `OOK` |
| la structure de la trame | préambule, en-tête, codage des bits |
| ses commandes et leur code | monter 2, stop 4, descendre 8, apprentissage 5 |
| s'il impose ses boutons (`buttons`, voir 3.1) | `fixed` |
| la trame d'apprentissage (`enrol`) | code 5, 9 trames par rafale, 5 rafales, compteur de départ 3 |
| la procédure d'ajout (`procedure`, voir 3.2) | identifier, émettre, gestes de validation, confirmer, tester |
| ce qu'il calcule lui-même | l'identité neuve ; pour io, la destination |

### 3.1 Boutons imposés ou libres

Deux sortes de protocoles, et c'est le protocole qui le dit :

- **`"buttons": "fixed"`** (`profalux`, `rts`, `io`) : le récepteur ne comprend que les commandes du protocole. Le
  protocole déclare donc ses boutons. Un profil ne peut que **choisir et présenter** : lesquels montrer, avec quel
  libellé, à quelle place. Il ne peut pas en inventer.
- **`"buttons": "free"`** (`came`, `came-top432`, et tout ce qui passe par `raw-replay` ou `fixed-code`) : les boutons sont ceux de la
  télécommande d'origine. C'est le **profil** qui les déclare, et chacun se remplit par une capture (ou par un code
  décodé pour `fixed-code`).

### 3.2 La procédure d'ajout

La procédure est le déroulé montré à l'utilisateur pour ajouter un appareil. C'est une liste d'**étapes**. Le genre
d'une étape est du code (l'écran d'ajout sait le dérouler) ; son texte et son enchaînement sont des données.

| Étape | Ce qu'elle fait |
|---|---|
| `identify` | capte la télécommande d'origine : le protocole reconnaît le modèle et choisit l'identité |
| `instruction` | montre un texte (un geste à faire) et attend « c'est fait » |
| `capture` | capte un bouton de la télécommande d'origine (méthode copie) |
| `emit-enrol` | émet la trame d'apprentissage ; `"retry": false` interdit de la réémettre (batterie des moteurs solaires) |
| `confirm` | demande si le moteur a répondu (un va-et-vient) |
| `test` | fait essayer les boutons |

Quand les gestes dépendent du modèle de télécommande, ce n'est pas la procédure qui varie : chaque famille de
gestes est un **profil** distinct, qui déclare les modèles qu'il reconnaît (`models`) et ses textes
(`instructions`). L'étape `identify` reconnaît le modèle et choisit le profil. Les anciennes variantes R6, R7 et R8
du firmware sont devenues les profils `profalux-enrol` et `profalux-rdpx-enrol`.

| Protocole | Procédure |
|---|---|
| `profalux` | `identify` → `emit-enrol` → `instruction` (gestes du profil reconnu) → `confirm` → `test` |
| `rts` | `instruction` (appui long sur PROG de la télécommande d'origine) → `emit-enrol` → `confirm` → `test` |
| `io` | `instruction` (appui long sur RESET de la télécommande d'origine) → `emit-enrol` (une seule fois) → `confirm` → `test` |
| `came` | `capture` de chaque bouton → `test` |

Un seul écran d'ajout déroule toutes les procédures, y compris celles qu'un utilisateur déclare.

### 3.3 Copie ou enrôlement

La **méthode** (`add`) dit comment l'appareil est ajouté :

- **copie** (`copy`) : le boîtier reprend l'identité d'une télécommande existante (clone KeeLoq, ou capture d'un code
  fixe) ;
- **enrôlement** (`enrol`) : le boîtier crée une identité neuve que le moteur apprend, par la trame d'apprentissage.

Un même encodeur peut servir les deux : `profalux` existe en copie et en enrôlement.

### 3.4 La modulation

Deux cas, et c'est encore le protocole qui décide :

- **protocole natif** (son encodeur est dans le firmware : `profalux`, `rts`) : il **impose** sa modulation, déclarée
  par `modulation`. C'est celle que son encodeur émet ; un profil ne la porte pas, et ne peut pas la changer.
- **protocole de copie** (encodeur `raw-replay`, comme `came`) : il n'en déclare pas, c'est le **profil** qui la choisit
  (`radio.modulation`), avec sa déviation en FSK (`radio.deviation_khz`). La capture se fait dans cette modulation, qui
  est rangée avec elle, et le rejeu réémet dans celle de la capture.

Une copie sait capter et rejouer ce que la puce démodule en sortie brute : `OOK`, `2-FSK` et `GFSK`
(`firmware/main/modulation.h`, leur seule définition, que le schéma et l'interface reprennent et que le générateur
confronte). Le 4-FSK et le MSK ne passent qu'en mode paquet : ils relèveront d'un encodeur natif. Une capture d'avant
cette règle, sans modulation rangée, est en OOK.

## 4. Le type

Le type est une famille d'appareils, partagée par tous les profils de cette famille. Il ne connaît aucune trame.

| Il déclare | Exemple pour `volet` | Exemple pour `portail` | Exemple pour `telecommande` |
|---|---|---|---|
| l'entité Home Assistant | `cover`, classe `shutter` | `cover`, classe `gate` | `button`, sans classe |
| s'il a une position | oui | non | non |
| la durée de course possible | 1 à 180 s | 1 à 180 s | aucune |
| les commandes exigées | ouvrir, arrêter, fermer | ouvrir, arrêter, fermer | aucune |
| des boutons par défaut | ▲ ■ ▼ | un bouton pas à pas | aucun : chaque profil déclare les siens |

Un type `cover` exige toujours ouvrir, arrêter et fermer : Home Assistant les envoie. Un type de la famille `button`
n'a que des boutons d'appui (`pulse`) : chacun devient une entité `button`, sans état.

Les familles d'entités (`cover` positionnel, `cover` sans position, `button`, `switch`, `light`) sont du code : le
firmware sait les annoncer à Home Assistant. Un type nouveau d'une famille existante (porte de garage, prise) se
déclare sans firmware.

Le projet déclare des types ; un utilisateur pourra en ajouter. Un type se désigne par sa **clé** (`volet`,
`portail`), jamais par un numéro.

## 5. Le profil

Le profil est ce que l'utilisateur crée et partage. Il déclare :

- son **protocole** et sa **méthode** ;
- le ou les **types** qu'il gère ;
- une **marque**, facultative (sans marque, c'est un profil générique, par exemple « volet à code fixe ») ;
- la **radio** : bande, fréquence, réglage de réception, et, pour une copie seulement, la modulation et sa déviation (voir 3.4) ;
- l'**émission** : répétitions, intervalle ;
- ses **boutons** : libellé, place, commande et comportement, et ce que chacun émet ;
- son **statut de test** ;
- éventuellement sa **base** (`inherits`) : il ne contient alors que ce qu'il remplace.

Un profil qui déclare des boutons **remplace** ceux de son type, en entier ; un profil dérivé qui n'en dit rien prend
ceux de sa base, puis ceux de son type. Le pavé d'un appareil est donc celui de son profil, sinon celui de son type
(`cfg_device_pad` du firmware, `typeView` de l'interface). Une fiche dont le type a été corrigé et ne correspond plus
à son profil reprend le pavé de son type.

### 5.1 Un bouton

| Champ | Sens | Exemple |
|---|---|---|
| `id` | identifiant stable : l'interface, Home Assistant et le cloud le désignent par lui. C'est aussi la clé de sa trame dans la capture d'un appareil copié. Minuscules, 15 caractères au plus, ni `f`, ni `m`, ni `dv` (les clés du document de capture) | `main`, `lumiere` |
| `command` | ce qu'il fait : une commande (`up`, `stop`, `down`, `prog`), un pas à pas (`step`), ou un appui (`pulse`) | `step` |
| `label`, `position` | ce que voit l'utilisateur ; un bouton `pulse` a toujours un libellé, qui nomme son entité Home Assistant | « Portail », ligne 0 colonne 0 |
| `capture` | dans le pavé d'un **type** seulement : la clé sous laquelle sa trame se range, si ce n'est pas son `id`. Garde les captures d'avant (le bouton du portail range la sienne sous `up`) | `up` |
| `cycle`, `press_gap_ms` | pour un bouton pas à pas : ce que fait chaque appui, et le délai entre deux appuis enchaînés | `["up", "stop", "down", "stop"]`, 3000 |

Ce que le bouton émet dépend de l'encodeur du protocole : un protocole à codes (`keeloq`, `somfy-rts`) émet le code de
sa commande, et n'a donc ni pas à pas ni appui ; un protocole de capture (`raw-replay`, `fixed-code`) rejoue la trame
captée pour ce bouton, et n'a pas de `prog`.

Un pavé a 12 boutons au plus (`CATALOG_BUTTONS_MAX`), aux identifiants uniques, et au plus un bouton par commande.

Dans l'éditeur de profil, **tout profil** a sa section « Boutons », et la grille du pavé EST l'éditeur : chaque
bouton occupe sa case, comme sur la tuile. « Modifier les boutons » copie ceux qu'il hérite ; un « + » dans une case
vide y pose un bouton ; un bouton se déplace en le glissant sur une autre case (les deux échangent si elle est prise),
ou au clavier, flèches, une fois choisi. Le bouton choisi s'édite sous la grille : son nom, et ce qu'il fait. Ce
qu'il peut faire suit le protocole : un protocole à codes n'offre que ses commandes ; un protocole de capture offre
aussi le pas à pas (avec le cycle et le délai du premier pas à pas que le catalogue déclare) et l'appui. Une commande
déjà portée par un autre bouton est grisée. L'éditeur dit, au-dessus de la grille, s'il manque une commande que le
type exige ; le boîtier refait ces contrôles de toute façon.

Côté Home Assistant, un bouton `pulse` s'annonce sur `homeassistant/button/openprofalux_<appareil>_<id>/config` ; un
appui arrive sur `openprofalux/cover/<appareil>/pulse`, avec l'`id` du bouton pour contenu. L'interface envoie le même
appui par `/api/shutter` (`cmd` `pulse`, `button` l'`id`).

### 5.2 Exemples

```
type « volet » : cover positionnel, exige ouvrir / arrêter / fermer, boutons par défaut ▲ ■ ▼
protocole « profalux » (encodeur keeloq, boutons imposés) : monter 2, stop 4, descendre 8, apprentissage 5, procédure
profil « Nouvelle télécommande Franciaflex » : hérite de « Nouvelle télécommande Profalux », marque Franciaflex,
    fréquence 868,425
profil « Portail CAME » : type portail, protocole came (boutons libres), marque CAME,
    bouton « Portail » : capture, pas à pas, cycle ouvre / stop / ferme / stop
profil « Télécommande jardin » : hérite de « Télécommande à boutons (433 MHz) », type telecommande,
    dix boutons pulse : « Lumière salon », « Sonnette », « Portillon »... chacun capturé à l'ajout
appareil « Volet chambre » : profil, identité, compteur
```

## 6. L'appareil

L'appareil **suit son profil**. Sa fiche ne garde que :

- l'identifiant de son **profil** ;
- son **identité** : numéro de série, adresse, compteur (privés, jamais dans un profil) ;
- les **trames capturées** chez lui (méthode copie) ;
- **ce qui a été mesuré chez lui** : fréquence calée, temps de course, position, cycle pas à pas en cours.

Son type et ses boutons se lisent dans son profil. Modifier un profil change tous les appareils qui l'utilisent.

## 7. Les contrôles

Faits par le générateur (`ui/scripts/gen-catalog.ts`, contre `firmware/main/web/profiles.schema.json`) pour le
catalogue du projet, à chaque construction de l'interface et dans la CI. Le boîtier relit le même catalogue au
démarrage (`catalog.c`) et refuse ce qu'il ne sait pas faire :

- l'encodeur du protocole existe dans ce firmware ;
- chaque commande exigée par le type est portée par un bouton du pavé (celui du profil, sinon celui du type) ;
- chaque bouton émet une commande que le protocole connaît, ou une capture ;
- un bouton `pulse` a un libellé ; la famille `button` n'a que des boutons `pulse` ;
- deux boutons ne rangent pas leur trame sous la même clé, et aucun ne prend une clé réservée ;
- un protocole à boutons imposés : le profil ne déclare que des boutons du protocole ;
- un bouton pas à pas a un cycle et un délai entre appuis, et ses actions sont connues ;
- la fréquence est dans les bandes que la carte autorise (`bands_allowed_khz`). Une carte DIY (région `chip`) autorise ce que sa puce sait émettre (`boards/chips/cc1101.json`) : OpenProfalux ne règle pas ce que la loi de chaque pays permet. Une carte qui a une conformité à tenir, comme la Super, déclare sa propre plage, jamais au-delà de la puce ;
- une base (`inherits`) existe, sans boucle, et ne change ni l'encodeur ni la bande.

Le générateur relit aussi `firmware/main/catalog.h` : les familles et les classes d'entités Home Assistant que le
firmware sait annoncer doivent être celles du schéma, et le catalogue doit tenir dans les plafonds du firmware
(profils, types, modèles, longueur des noms, cycle pas à pas, codes, trames et écarts de chaque protocole). Une divergence fait échouer la construction.

Au pilotage, une commande qu'aucun bouton de l'appareil ne porte est **refusée**, jamais acquittée sans émission.

La bande se contrôle à trois endroits, et le dernier ne se contourne pas :

- à l'enregistrement d'un réglage et au lancement d'une capture d'enrôlement : une fréquence qu'aucune radio de la
  carte ne couvre est refusée, et l'écran le dit ;
- au démarrage et à la restauration d'une sauvegarde : une fiche qui porte déjà une fréquence hors bande la **garde**
  (rien n'est changé en silence), le journal le dit et l'interface affiche l'appareil « Hors bande » ;
- à l'émission (`cc1101.c`, juste avant chaque passage en émission) : une porteuse hors de la bande de la radio
  active n'est jamais émise, d'où qu'elle vienne.

## 8. Créer un profil

Sur le boîtier, **Appareils › Profils** crée un profil dérivé d'un profil existant : il change le nom, la marque, le
type, la porteuse, la modulation d'une copie (section 3.4), les réglages d'émission, les textes de la procédure et le
statut de test. Le protocole, la méthode, la bande et la modulation d'un protocole natif ne se changent pas, et un profil ne porte jamais d'identité d'appareil. Ce profil reste sur le boîtier ; il
se copie en JSON et s'importe sur un autre.

Pour qu'un profil arrive chez tout le monde, le plus simple est le bouton **« Ajouter à OpenProfalux »** de l'éditeur :
il montre le fichier tel qu'il partira, puis ouvre sur GitHub, depuis le compte de l'utilisateur, la proposition (PR)
qui ajoute `profiles/<id>.json`. Aucun serveur du projet n'intervient. Les profils proposés vivent un par fichier dans
`profiles/` : une proposition ne touche qu'un fichier. La CI les contrôle avec les règles d'un profil dérivé, et
`tools/assemble_profiles.py` les ajoute au catalogue embarqué à la construction du firmware.

Un profil qui change davantage (un protocole, un type, un modèle reconnu) entre dans le catalogue du projet,
`firmware/main/web/profiles.json`, par une issue ou une PR :

1. Choisir le type. Un type nouveau d'une famille que le firmware sait annoncer (`cover`, avec ou sans position) se
   déclare aussi : sa classe Home Assistant, ses commandes, ses boutons.
2. Choisir le protocole : un existant (`profalux`, `rts`, `came`), ou un nouveau sur un encodeur existant.
3. Choisir la méthode : copie de la télécommande d'origine, ou enrôlement d'une identité neuve.
4. Déclarer la radio (bande, fréquence, réglage de réception si besoin) et, pour un protocole à boutons libres, les
   boutons.
5. Hériter d'un profil proche (`inherits`) plutôt que de tout recopier : le profil ne garde que ce qu'il change.
6. Marquer le profil « non testé » tant que personne ne l'a essayé sur un vrai appareil.

Le modèle d'issue « Proposer un profil » demande exactement ces informations. Les captures radio qui les justifient
passent par le modèle « Capture radio ».

## 9. Où en est le code

| Point du modèle | Aujourd'hui |
|---|---|
| encodeurs | `keeloq`, `somfy-rts`, `raw-replay`, `fixed-code` (CAME TOP-432, à essayer sur un vrai portail) ; `io-homecontrol` en cours (#87) |
| protocoles | déclarés dans `profiles.json` (`profalux`, `rts`, `came`, `came-top432`) : codes des commandes, trames par appui, trame d'apprentissage, procédures. Le firmware les lit (`catalog.c`) |
| boutons | déclarés par le **type** (pavé par défaut) et, s'il le veut, par le **profil**, qui les remplace (section 5.1) ; le protocole dit s'il les impose (`fixed`) ou non (`free`). Le type `telecommande` n'en a pas : ses profils de base (`remote-copy-433`, `remote-copy-868`) déclarent quatre boutons, qu'un profil dérivé nomme et complète dans l'éditeur |
| types par profil | une liste (`types`) dans le schéma, mais un seul type par profil : la fiche n'en retient qu'un, et le générateur comme le boîtier refusent davantage |
| type de l'appareil | le type du catalogue (`volet`, `portail`), attribué par le profil choisi à l'ajout ; Home Assistant reçoit la famille et la classe du type. Dans la fiche, un type qui a un numéro (mode legacy) l'écrit en **nombre** sous `type` (un portail toujours, `1`) : les versions publiées ne lisent que lui, et une clé en texte y faisait d'un portail un volet après un retour OTA. Un type sans numéro écrit sa clé sous `type_key`. Banc `cfg_store`, T0q |
| procédures d'ajout | déclarées par protocole et par méthode, avec les textes du profil (`before`, `gestures`). Un seul écran les déroule (`AddFlow.vue`, adresse `#remotes/ajout/<profil>`) : il lit les étapes, et chaque méthode n'apporte que ce qui parle à son API (identifier, capturer, émettre, piloter, enregistrer). Retirer une étape du catalogue la retire de l'écran |
| pavé de commande | celui du profil de l'appareil, sinon celui de son type (`DevicePad.vue`), trois boutons par rangée : ▲ ■ ▼ d'un volet, le bouton unique du portail, les boutons nommés d'une télécommande ; le même dans l'onglet Volets et à l'étape « tester » |
| héritage | `inherits`, résolu par le générateur et par le boîtier, sans boucle |
| schéma | `profiles.schema.json` ; le générateur engendre les types TypeScript et refuse un catalogue que le firmware ne saurait pas lire |
| fiches d'avant #134 | migrées au démarrage : le numéro de type (mode legacy) devient sa clé, et chaque fiche reçoit son profil |
| commande sans bouton | refusée, jamais acquittée sans émission |
| portail pas à pas | cycle déclaré par le type, suivi par le boîtier, plusieurs appuis espacés pour atteindre l'état demandé |
| bande par appareil | contrôlée à l'enregistrement, à la capture et à l'émission (section 7) |
| puissance | `max_dbm` est déclaré par chaque carte mais lu par aucun code |
| profil écrit par l'utilisateur | enregistré sur le boîtier (Appareils › Profils) : il dérive d'un profil existant et ne garde que ce qu'il change. Le lecteur du catalogue le contrôle champ par champ (`catalog_load_user`), le boîtier contrôle la bande de sa carte et refuse de supprimer un profil utilisé. Fichier `profiles-user.json` du SPIFFS (survit à la mise à jour), compris dans la sauvegarde. Éditeur en champs ou en JSON, import et copie du JSON. « Ajouter à OpenProfalux » ouvre sur GitHub la proposition qui crée `profiles/<id>.json` |
| profils proposés | un fichier par profil dans `profiles/` (même forme qu'un profil du boîtier), assemblés au catalogue embarqué par `tools/assemble_profiles.py` ; le générateur les contrôle en CI avec les règles d'un profil dérivé, lues dans `catalog.h` |
