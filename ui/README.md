# Interface web du boîtier (Vue 3)

L'interface que sert le boîtier : rendue dans le navigateur, sur l'API REST de `firmware/main/web_ui.c`.
La construction donne trois fichiers aux noms fixes, `index.html`, `app.js` et `style.css`, dans `ui/dist` :
`firmware/main/CMakeLists.txt` les compresse et les embarque, `web_ui.c` les sert sous ces mêmes noms.

## Construire

Depuis la racine du dépôt :

```bash
git submodule update --init ui/shared   # une fois : les composants communs (isno-ui)
tools/build_ui.sh
```

`npm` s'il est installé (Node 22.12 ou plus récent), sinon Docker (`node:22.23.3-alpine`). Les versions des
paquets sont figées par `package-lock.json` (`npm ci`). Rien de construit n'est commis. À refaire après chaque
modification de `ui/` ou de `firmware/main/web/` (`profiles.json`, `pyramid-detect.js`), avant `idf.py`.

`npm run build` vérifie d'abord les types (`npm run typecheck`, soit `vue-tsc --noEmit`) : une erreur de type
fait échouer la construction, en local comme en CI.

## Travailler sur l'interface

```bash
cd ui && npm ci

# contre un vrai boîtier : l'API est relayée vers lui, le code se recharge à chaque enregistrement
BOX=192.168.1.50 npm run dev

# sans carte, sur de fausses données (les mêmes champs JSON que le firmware)
npm run dev:mock

# les types seuls, sans construire
npm run typecheck
```

Puis ouvrir l'adresse que donne Vite (http://localhost:5173). Avec les fausses données, `?connexion` dans
l'adresse montre l'écran de connexion (n'importe quel mot de passe sauf « faux »), et `?radio-absente` le
bandeau d'une radio qui ne répond pas. `npm run build:mock`
construit cette version dans `ui/dist-mock`, servable par n'importe quel serveur statique. Le choix entre
fausses données et vraies routes est fixé à la construction (`__MOCK_DATA__`, voir `vite.config.ts`) : les
fausses données ne sont jamais dans la vraie interface.

## Organisation

- `shared/` : [isno-ui](https://github.com/Isno-Open/isno-ui), sous-module git, propriétaire des composants
  communs à toutes les interfaces ISNO : la charte (`shared/src/styles/tokens.css`, couleurs, rayons et
  espacements, en sombre et en clair ; les composants ne lisent que ces variables), le cadre (`OpHeader`,
  `OpPill`, `OpTabs`, `OpSubtabs`, `OpNotice`, `OpToast`, `OpLogin`), les génériques (`OpButton`, `OpCard`,
  `OpField`, `OpSelect`, `OpSwitch`, `OpSteps`, `OpDetails`, `OpChip`, `OpTagBox`, `OpTable`, `OpFileInput`,
  `OpBadge`, `OpStatline`, `OpProgress`, `OpIcon`, `SignalBars`), la couche HTTP (`shared/src/lib/http.ts`) et
  les icônes communes. Importés par `#isno-ui/...` (champ `imports` de `package.json`) : on ne les recopie
  pas ici, une correction se fait dans isno-ui puis le pointeur du sous-module avance (`git -C ui/shared pull`,
  puis commit).
- `src/styles/bands.css` : ce qui s'ajoute à la charte commune pour OpenProfalux (couleur de chaque bande radio).
- `src/components/domain/` : les composants d'OpenProfalux, bâtis avec les génériques. Volets : `ShutterTile`,
  `ShutterControl`, `GateControl`, `PositionBar`. Appareils : `AddDevice`, `DetectProposal`, `ProfileChoice`,
  `CaptureSlots`, `TxParamsPanel`, `ChipPicker`, `DeviceRow`, `DeviceEdit`. Système : `RadioList`, `RadioCard`,
  `FreqProfile`, `SweepControl`, `RxGain`, `HealthPanel`, `LiveFramesTable`, `LogView`, `CapturePanel`. Communs :
  `AppHeader` (le cadre `OpHeader` avec le logo et les indicateurs du boîtier), `AppLogo`, `BatteryBadge`.
- `src/views/` : les écrans, qui assemblent ces composants (`devices/`, `network/`, `system/` pour les sections).
- `src/store.ts` : la session, le statut (relu toutes les 3 s), la radio occupée, les messages.
- `src/api/` : la seule porte vers le boîtier. `real.ts` et `real-system.ts` appellent les routes de `web_ui.c`,
  avec les mêmes corps que l'interface d'avant ; `mock.ts` et `mock-system.ts` répondent avec de fausses données
  (développement sans carte). `types.ts` décrit chaque réponse du firmware, avec ses noms de champs JSON : les
  deux couches s'y tiennent, et une fausse donnée qui s'en écarte fait échouer la vérification des types.
- `src/domain.ts` : les valeurs du domaine (commandes, types d'appareil, mécanismes, bandes, états OTA, onglets et
  sections...), déclarées une fois en `as const`. Le code les nomme, il ne compare pas de texte à la main.
- `src/profiles.ts` : tout ce qui se lit dans `firmware/main/web/profiles.json` (types, marques, méthodes, champs
  d'émission, rôles, bornes). Aucun écran ne code en dur un type ou une marque. La table est lue au boîtier après
  la connexion (route protégée) ; les fausses données l'importent depuis le même fichier.
- `src/lib/detection.ts` : la détection de profil, `firmware/main/web/pyramid-detect.js`, qui reste en JavaScript
  à côté de son banc node ; `src/lib/pyramid-detect.d.ts` en déclare les types.
- `src/router.ts` : les adresses d'avant restent valides (`#control`, `#remotes/add`, `#sys/log`...). Wi-Fi, MQTT
  et Cloud sont les sections de Réseau ; `#wifi`, `#mqtt` et `#cloud` y mènent (portail captif : `/#wifi`).
- `src/assets/` et `src/icons.ts` : les icônes propres au projet (volet, télécommande, centrale...), dessinées
  pour lui, et leurs noms, ajoutés au registre d'isno-ui : un nom d'icône dessiné nulle part ne compile pas.

## Règles

- TypeScript en mode `strict` (`tsconfig.json`, avec `noUncheckedIndexedAccess`) : `lang="ts"` dans chaque
  composant, `satisfies` plutôt que `as`.
- Gabarits vérifiés aussi (`vueCompilerOptions.strictTemplates`) : une prop inconnue sur un composant, `href` sur
  `OpCard` par exemple, est une erreur. `fallthroughAttributes` l'accompagne : les attributs transmis à l'élément
  racine du composant (`title`, `aria-label`, `@click` sur `OpButton`) sont typés d'après cet élément, et restent
  permis. Sans lui, `strictTemplates` refusait 120 de ces usages légitimes, et `checkUnknownProps` seul 16.
- Identifiants, fichiers et classes CSS en anglais ; textes affichés écrits en français par `t()`, qui les
  traduit ([docs/TRADUCTION.md](../docs/TRADUCTION.md)) ; commentaires en français. Les champs JSON
  du firmware (`volets`, `marque`...) et les ancres d'adresse (`#reseau/wifi`) restent tels quels : ce sont des
  données.
- Aucune boîte du navigateur (`alert`, `confirm`, `prompt`) : on confirme dans la page. `tools/check_web_dialogs.py`
  le vérifie en CI.
- Le statut est relu toutes les 3 s : un champ de formulaire copie sa valeur une fois, il ne se lie pas au statut
  (sinon la saisie en cours est écrasée).
- Aucune police téléchargée : le boîtier peut être hors ligne.
- Composants tiers embarqués : Vue et qrcode-generator, sous licence MIT (voir `NOTICE.md`), rappelés en tête de
  `app.js`.
