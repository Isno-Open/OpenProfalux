#!/usr/bin/env bash
# Temoins de mutation de la traduction (src/i18n/i18n.test.ts) : chaque defaut est injecte dans une COPIE de l'interface
# et des sources du firmware qu'elle lit, et l'essai VISE doit echouer dessus, pas un autre. Rend 1 si une mutation
# passe inapercue, ou si un motif n'est plus trouve.
#
#   ui/test/i18n/mutations.sh       (apres npm ci dans ui/)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
ui="$(cd "$here/../.." && pwd)"
fail=0

# La copie garde les places relatives : ui/src et firmware/main cote a cote, node_modules et ui/shared en liens.
copy="$(mktemp -d "$ui/.mutation-i18n.XXXX")"
trap 'rm -rf "$copy"' EXIT
fresh() {
  rm -rf "$copy/ui" "$copy/firmware"
  mkdir -p "$copy/ui" "$copy/firmware/main/web"
  cp -r "$ui/src" "$copy/ui/src"
  cp "$ui/package.json" "$ui/tsconfig.json" "$copy/ui/"
  ln -s "$ui/node_modules" "$copy/ui/node_modules"
  ln -s "$ui/shared" "$copy/ui/shared"
  cp "$ui"/../firmware/main/*.c "$copy/firmware/main/"
  cp "$ui/../firmware/main/web/profiles.json" "$copy/firmware/main/web/"
}
mutate() {
  python3 - "$copy/$1" "$2" "$3" <<'PY'
import sys
p, old, new = sys.argv[1:4]
s = open(p, encoding="utf-8").read()
if s.count(old) != 1:
    sys.exit(f"motif trouve {s.count(old)} fois dans {p} : temoin a mettre a jour\n  {old}")
open(p, "w", encoding="utf-8").write(s.replace(old, new))
PY
}
# Les essais en echec, par leur nom.
failures() {
  rm -f "$copy/report.json"
  (cd "$copy/ui" && npx vitest run --root . --dir src/i18n --reporter=json --outputFile="$copy/report.json" >/dev/null 2>&1) || true
  python3 - "$copy/report.json" <<'PY'
import json, sys
for f in json.load(open(sys.argv[1], encoding="utf-8"))["testResults"]:
    if f["status"] != "passed" and not f["assertionResults"]: print("le fichier d'essai ne se charge pas")
    for a in f["assertionResults"]:
        if a["status"] != "passed": print(a["fullName"])
PY
}
expect_fail() {   # expect_fail <defaut> <nom de l'essai qui doit le voir>
  local seen; seen="$(failures)"
  if grep -qF -- "$2" <<<"$seen"; then echo "ok   temoin : $1, vu"; else echo "FAIL temoin : $1, passe inapercu (echecs : ${seen:-aucun})"; fail=1; fi
}

fresh
clean="$(failures)"
if [ -n "$clean" ]; then echo "FAIL : les essais echouent deja sur la copie non mutee : $clean"; exit 1; fi

visible="ne portent aucun texte visible"
about=ui/src/views/AboutView.vue
fresh; mutate $about "{{ t('Pilotage local des volets Profalux (868 MHz), des portails CAME et des moteurs Somfy RTS (433 MHz), sans clé constructeur.') }}" "Pilotage local des volets."
expect_fail "texte ecrit en dur dans un gabarit" "$visible"
fresh; mutate ui/src/views/network/WifiSection.vue ":label=\"t('Mot de passe')\"" "label=\"Mot de passe\""
expect_fail "attribut ecrit en dur" "$visible"
fresh; mutate ui/src/components/domain/DeviceRow.vue "open ? t('Fermer') : t('Modifier')" "open ? 'Fermer' : t('Modifier')"
expect_fail "texte ecrit en dur dans un ternaire de gabarit" "$visible"
fresh; mutate ui/src/views/system/ClickSection.vue "toast(t('Ordre refusé'))" "toast('Ordre refusé')"
expect_fail "message ecrit en dur dans un script" "$visible"
fresh; mutate ui/src/components/domain/ShutterTile.vue "members.split(',').join(', ') : t('aucun')" "members.split(',').join(', ') : 'aucun'"
expect_fail "mot seul, sans accent ni majuscule, ecrit en dur dans un script" "$visible"
fresh; mutate ui/src/components/domain/LiveFramesTable.vue "t('reçue par la radio {0} MHz', band)" "\`reçue par la radio \${band} MHz\`"
expect_fail "gabarit de chaine ecrit en dur" "$visible"

fresh; mutate ui/src/views/system/ClickSection.vue "{{ t('{0} : {1} {2}', labelOf(v), v.value, unitOf(v)) }}" "{{ labelOf(v) }} : {{ v.value }} %"
expect_fail "ponctuation francaise ecrite en dur entre deux valeurs" "$visible"

fresh; mutate ui/src/nav.ts "export const allTabs = (): Tab[] => [" "const FIXED: Tab[] = ["
mutate ui/src/nav.ts "icon: ICON.info },
];" "icon: ICON.info },
];
export const allTabs = (): Tab[] => FIXED;"
expect_fail "libelles des onglets figes au chargement" "n'evaluent jamais t() une fois pour toutes"

fresh; mutate ui/src/i18n/dict.ts "export const DICT = {" "export const DICT = {
  'Texte que plus personne ne montre': ['Text nobody shows any more'],"
expect_fail "entree du dictionnaire qui ne sert plus" "emploient chaque entree du dictionnaire"
fresh; mutate ui/src/i18n/dict.ts "['Install {0}']" "['Install']"
expect_fail "traduction qui perd un {0}" "avec les memes valeurs et les memes balises"
fresh; mutate ui/src/i18n/dict.ts "Go to <link>Add a device</link>" "Go to Add a device"
expect_fail "traduction qui perd un lien" "avec les memes valeurs et les memes balises"
fresh; mutate ui/src/i18n/dict.ts "['program {0}: invalid days']" "['program: invalid days']"
expect_fail "texte du firmware qui perd un {0}" "avec les memes valeurs et les memes balises"
fresh; mutate ui/src/i18n/i18n.test.ts "const EXCEPTIONS = new Set([" "const EXCEPTIONS = new Set(['Jamais vu',"
expect_fail "exception qui ne sert plus" "n'ont pas d'exception declaree"

fresh; mutate firmware/main/web/profiles.json "\"nom\": \"New Eveno remote\"," ""
expect_fail "nom de profil sans anglais" "a un anglais pour chaque texte affiche"
fresh; mutate firmware/main/web/profiles.json ", \"en\": { \"label\": \"Gate button\" }" ""
expect_fail "commande a capturer sans anglais" "a un anglais pour chaque texte affiche"
fresh; mutate firmware/main/sched.c "\"aucune cible\"" "\"cible oubliee\""
expect_fail "nouveau refus du firmware sans anglais" "ont tous leur anglais"
fresh; mutate firmware/main/sched.c "\"aucune cible\"" "\"cible\""
expect_fail "traduction d'un refus que le firmware n'ecrit plus" "existent encore dans ses sources"

exit $fail
