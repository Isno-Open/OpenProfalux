#!/usr/bin/env python3
"""Rejoue sur ui/src le deplacement des composants communs vers isno-ui (sous-module ui/shared), et refuse les copies.

Les composants generiques (ui/src/components/base, SignalBars), la charte (ui/src/styles) et la couche HTTP
(ui/src/api/http.ts) vivent desormais dans isno-ui, consomme en sous-module : l'interface les importe par
les imports #isno-ui (champ imports de ui/package.json). Ce script reecrit les chemins d'import, et signale
toute copie restee dans ui/src : il sert a une branche ouverte avant le deplacement (la PR #156 par exemple),
apres sa fusion avec main, ou un conflit resolu en gardant le fichier ramene une copie que rien n'importe.

    tools/isno_ui_paths.py            reecrit les fichiers, liste les copies a supprimer
    tools/isno_ui_paths.py --check    n'ecrit rien, echoue s'il reste un ancien chemin ou une copie (CI)

Idempotent : un second passage ne change rien.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
UI_SRC = ROOT / "ui" / "src"
SHARED_SRC = ROOT / "ui" / "shared" / "src"

# Ancien chemin (relatif, depuis n'importe quel fichier de ui/src) -> nouveau chemin par l'alias.
REWRITES = [
    # ../../components/base/OpCard.vue, ./components/base/OpCard.vue, ../base/OpCard.vue
    (re.compile(r"""(['"])(?:\./|(?:\.\./)+)(?:components/)?base/(\w+\.vue)\1"""), r"\1#isno-ui/components/\2\1"),
    # SignalBars a quitte components/domain
    (re.compile(r"""(['"])(?:\./|(?:\.\./)+)(?:components/domain/)?SignalBars\.vue\1"""), r"\1#isno-ui/components/SignalBars.vue\1"),
    # la couche HTTP : ./http depuis api/, ./api/http ou ../api/http ailleurs
    (re.compile(r"""(['"])(?:\./|(?:\.\./)+)(?:api/)?http\1"""), r"\1#isno-ui/lib/http\1"),
]

# Les emplacements quittes lors du deplacement, relatifs a ui/src : leur simple existence est une copie.
RETIRED = ["components/base", "api/http.ts"]

# Les dossiers d'isno-ui dont chaque fichier est la seule definition : un fichier de ui/src qui porte le meme nom
# (domain/SignalBars.vue, styles/tokens.css, un OpButton.vue n'importe ou) en est une copie. La liste n'est pas
# recopiee ici, elle se lit dans le sous-module : un composant ajoute a isno-ui est couvert sans rien changer.
SHARED_DIRS = ["components", "styles"]


def shared_names() -> set[str]:
    names = set()
    for d in SHARED_DIRS:
        folder = SHARED_SRC / d
        if not folder.is_dir():
            # Sans le sous-module, la liste serait vide et le controle passerait sans rien regarder.
            raise SystemExit(f"isno_ui_paths.py : {folder.relative_to(ROOT)} absent. "
                             "Recuperer le sous-module : git submodule update --init ui/shared")
        names.update(p.name for p in folder.iterdir() if p.is_file())
    return names


def copies() -> list[pathlib.Path]:
    found = [UI_SRC / r for r in RETIRED if (UI_SRC / r).exists()]
    names = shared_names()
    found += [p for p in UI_SRC.rglob("*") if p.is_file() and p.name in names]
    return sorted(set(found))


def main() -> int:
    check = "--check" in sys.argv[1:]
    stale = []
    for path in sorted(UI_SRC.rglob("*")):
        if path.suffix not in (".ts", ".vue") or not path.is_file():
            continue
        text = path.read_text(encoding="utf-8")
        new = text
        for pattern, replacement in REWRITES:
            new = pattern.sub(replacement, new)
        if new != text:
            stale.append(path.relative_to(ROOT))
            if not check:
                path.write_text(new, encoding="utf-8")
    verb = "a reecrire" if check else "reecrits"
    for p in stale:
        print(f"{verb} : {p}")
    dup = copies()
    for p in dup:
        print(f"copie d'isno-ui a supprimer : {p.relative_to(ROOT)}")
    if dup:
        print("isno_ui_paths.py : ces fichiers existent dans isno-ui (ui/shared), la copie de ui/src est a supprimer",
              file=sys.stderr)
    if check and stale:
        print("isno_ui_paths.py : anciens chemins d'import, lancer tools/isno_ui_paths.py", file=sys.stderr)
    return 1 if dup or (check and stale) else 0


if __name__ == "__main__":
    sys.exit(main())
