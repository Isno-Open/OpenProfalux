#!/usr/bin/env python3
"""Rejoue sur ui/src le deplacement des composants communs vers isno-ui (sous-module ui/shared).

Les composants generiques (ui/src/components/base, SignalBars), la charte (ui/src/styles) et la couche HTTP
(ui/src/api/http.ts) vivent desormais dans isno-ui, consomme en sous-module : l'interface les importe par
les imports #isno-ui (champ imports de ui/package.json). Ce script reecrit les chemins d'import, rien d'autre : il
sert a une branche ouverte avant le deplacement (la PR #156 par exemple), apres sa fusion avec main.

    tools/isno_ui_paths.py            reecrit les fichiers
    tools/isno_ui_paths.py --check    n'ecrit rien, echoue s'il reste un ancien chemin (CI)

Idempotent : un second passage ne change rien.
"""
import pathlib
import re
import sys

UI_SRC = pathlib.Path(__file__).resolve().parent.parent / "ui" / "src"

# Ancien chemin (relatif, depuis n'importe quel fichier de ui/src) -> nouveau chemin par l'alias.
REWRITES = [
    # ../../components/base/OpCard.vue, ./components/base/OpCard.vue, ../base/OpCard.vue
    (re.compile(r"""(['"])(?:\./|(?:\.\./)+)(?:components/)?base/(\w+\.vue)\1"""), r"\1#isno-ui/components/\2\1"),
    # SignalBars a quitte components/domain
    (re.compile(r"""(['"])(?:\./|(?:\.\./)+)(?:components/domain/)?SignalBars\.vue\1"""), r"\1#isno-ui/components/SignalBars.vue\1"),
    # la couche HTTP : ./http depuis api/, ./api/http ou ../api/http ailleurs
    (re.compile(r"""(['"])(?:\./|(?:\.\./)+)(?:api/)?http\1"""), r"\1#isno-ui/lib/http\1"),
]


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
            stale.append(path.relative_to(UI_SRC.parent.parent))
            if not check:
                path.write_text(new, encoding="utf-8")
    verb = "a reecrire" if check else "reecrits"
    for p in stale:
        print(f"{verb} : {p}")
    if check and stale:
        print("isno_ui_paths.py : anciens chemins d'import, lancer tools/isno_ui_paths.py", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
