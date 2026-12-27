# Traduire l'interface web

L'interface du boîtier est écrite en français. La langue se choisit dans
**Système › Appareil › Affichage** (Français, English) ; le choix est gardé dans le
navigateur (localStorage), rien n'est écrit dans le boîtier. Au premier
chargement, un navigateur en français a l'interface en français, tous les
autres l'ont en anglais.

## Les fichiers

| Fichier | Rôle |
|---|---|
| `ui/src/i18n/dict.ts` | Le dictionnaire : `'texte français': ['english']`. Il porte aussi `FIRMWARE_TEXTS` (les refus que le firmware écrit lui-même) et `UI_TEXTS` (les textes des composants d'isno-ui). |
| `firmware/main/web/profiles.json` | Les noms des types, rôles et profils : chaque entrée redit ses textes en anglais dans son bloc `en`, lu aussi par le plugin cloud. |
| `ui/src/i18n/index.ts` | `t()`, `firmwareText()`, `locale()`, le choix de la langue pour OpenProfalux. |
| `ui/src/i18n/core.ts` | Le noyau, sans rien de propre à OpenProfalux : il pourra monter dans isno-ui. |
| `ui/src/components/RichText.vue` | Une phrase traduite avec du gras ou un lien au milieu. |

## Ajouter ou modifier un texte

1. L'écrire en français dans le composant, par `t()` :

   ```vue
   <OpButton @click="scan">{{ t('Vérifier la dernière version') }}</OpButton>
   ```

2. Ajouter sa ligne dans `DICT` :

   ```ts
   'Vérifier la dernière version': ['Check the latest version'],
   ```

Une clé absente du dictionnaire est une erreur de compilation.

### Règles

- **Valeurs insérées, `{0}`, `{1}`.** `t('Installer {0}', version)` ; la
  traduction les reprend, dans l'ordre qu'elle veut. Pas de morceaux de phrase
  collés (`trame${n > 1 ? 's' : ''}`) : une phrase entière par cas.
- **Balisage au milieu d'une phrase.** La phrase reste une seule clé :

  ```vue
  <RichText :text="t('Active-la dans <link>Système › Appareil</link>.')">
    <template #link="{ text }"><button @click="open">{{ text }}</button></template>
  </RichText>
  ```

  `<b>` et `<code>` n'ont pas besoin de fente. Les valeurs se passent dans
  `:args`, pas à `t()` : elles ne peuvent alors pas ajouter de balise.
- **Toujours dans une fonction ou un `computed`.** Un `t()` évalué au
  chargement d'un module garderait la langue du premier instant.
- **Dates et nombres** : `toLocaleString(locale(), …)` et `decimal('868.425')`.
- **Textes du firmware.** Affichés par `firmwareText()` ; un texte inconnu est
  rendu tel quel. Aucune valeur du fil ne change.
- **Vocabulaire** : volet = shutter, portail = gate, télécommande = remote,
  boîtier = box, carte = board, appairer = pair, enrôler = enroll, course =
  travel, trame = frame, porteuse = carrier, centrale = central. PROG, OTA,
  MQTT, les marques et les modèles ne se traduisent pas.

Restent en français : le journal du firmware, les noms donnés par
l'utilisateur, et les noms des entités Home Assistant.

## Ajouter une langue

1. `ui/src/domain.ts` : son code dans `LANG`, sa locale dans `LOCALE`.
2. `ui/src/i18n/dict.ts` : une colonne de plus dans `Translation`, puis
   `UI_TEXTS`. Le compilateur désigne chaque ligne incomplète.
3. `ui/src/i18n/index.ts` : sa place dans `columns`.
4. `profiles.json` et `ui/src/i18n/profiles.ts` : ses textes, comme `en`.
5. `ui/src/views/system/DeviceSection.vue` : son nom dans `LANG_NAME`.

## Vérifier

```bash
cd ui && npm run typecheck && npm test
ui/test/i18n/mutations.sh      # depuis la racine : chaque contrôle sait échouer
```

`ui/src/i18n/i18n.test.ts`, lancé par la CI, échoue si un texte visible est
écrit hors de `t()`, si un `t()` est figé, si une entrée du dictionnaire ne
sert plus, si une traduction perd une valeur ou une balise, ou si un texte de
`profiles.json` ou un refus du firmware n'a pas d'anglais. Un mot identique
dans les deux langues se déclare dans `TECHNICAL`, une valeur qui n'est pas un
texte dans `EXCEPTIONS`.
