#!/usr/bin/env python3
"""Refuse qu'une copie de declaration de carte diverge de sa source de verite.

Regle du projet : une configuration n'existe qu'a un seul endroit. La declaration de la Super
appartient a isno-launcher (boards/isno-super.json), qui est PRIVE : un depot public ne peut pas
la lire a la construction, la copie est donc inevitable. Elle se verifie alors, elle ne se
maintient pas a la main.

tools/board_copies.json fige, pour chaque copie, la reference : depot, chemin, commit, sha256 du
fichier, et l'empreinte de CHAQUE cle de premier niveau. Ce controle refuse, sans acces au
launcher (donc en CI publique) :
  - une cle de la copie dont la valeur differe de la reference (la cle est nommee) ;
  - une cle en plus ou en moins ;
seule exception, les cles declarees locales (`local_keys`), en pratique le `_comment` de tete qui
dit que le fichier est une copie. Les commentaires `_ui`, `_spare`... sont compares comme le
reste : ce qui se copie se verifie, exemples et explications compris.

Avec acces au launcher (gh authentifie) :
  --online   relit la reference au commit fige, verifie son sha256 et les empreintes du
             manifeste (un manifeste modifie a la main pour couvrir une divergence est vu), et
             signale si le launcher a change depuis.
  --update [REF]  relit la reference a REF (defaut : la branche principale), reecrit la copie
             (sa cle locale gardee) et le manifeste. A faire quand le launcher change.

  python3 tools/check_board_copy.py [--root DIR] [--online | --update [REF]]
"""
import argparse, base64, hashlib, json, pathlib, subprocess, sys

MANIFEST = "tools/board_copies.json"


def canonical(value) -> bytes:
    """La forme comparee : l'ordre des cles et la mise en page ne comptent pas, le contenu oui."""
    return json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def key_digests(doc: dict, local_keys) -> dict:
    return {k: hashlib.sha256(canonical(v)).hexdigest() for k, v in doc.items() if k not in local_keys}


def gh_file(repo: str, path: str, ref: str):
    """(octets du fichier, commit complet que designe `ref`) dans `repo`, par gh."""
    raw = subprocess.run(["gh", "api", f"repos/{repo}/contents/{path}?ref={ref}", "--jq", ".content"],
                         check=True, capture_output=True, text=True).stdout
    sha = subprocess.run(["gh", "api", f"repos/{repo}/commits/{ref}", "--jq", ".sha"],
                         check=True, capture_output=True, text=True).stdout.strip()
    return base64.b64decode(raw), sha


def check(root: pathlib.Path, entry: dict) -> list:
    errors = []
    copy_path = root / entry["copy"]
    doc = json.loads(copy_path.read_text(encoding="utf-8"))
    local = set(entry.get("local_keys", []))
    have = key_digests(doc, local)
    want = entry["keys"]
    src = entry["source"]
    where = f"{src['repo']}/{src['path']} au commit {src['commit'][:10]}"
    for k in sorted(set(want) - set(have)):
        errors.append(f"{entry['copy']} : cle « {k} » absente, presente dans {where}")
    for k in sorted(set(have) - set(want)):
        errors.append(f"{entry['copy']} : cle « {k} » en plus, absente de {where}")
    for k in sorted(set(want) & set(have)):
        if want[k] != have[k]:
            errors.append(f"{entry['copy']} : « {k} » diverge de {where}")
    for k in local:
        if k not in doc:
            errors.append(f"{entry['copy']} : cle locale « {k} » absente (elle dit que le fichier est une copie)")
    return errors


def online(entry: dict) -> list:
    src = entry["source"]
    data, _ = gh_file(src["repo"], src["path"], src["commit"])
    errors = []
    if hashlib.sha256(data).hexdigest() != src["sha256"]:
        errors.append(f"{src['repo']}/{src['path']}@{src['commit'][:10]} : sha256 different du manifeste")
    ref = json.loads(data)
    if key_digests(ref, set(entry.get("local_keys", []))) != entry["keys"]:
        errors.append(f"{MANIFEST} : empreintes differentes de la reference au commit fige (manifeste retouche ?)")
    latest, _ = gh_file(src["repo"], src["path"], "HEAD")
    if latest != data:
        print(f"NOTE la reference a change dans {src['repo']} depuis {src['commit'][:10]} : --update pour suivre")
    return errors


def update(root: pathlib.Path, entry: dict, ref: str) -> None:
    src = entry["source"]
    data, sha = gh_file(src["repo"], src["path"], ref)
    reference = json.loads(data)
    local = set(entry.get("local_keys", []))
    copy_path = root / entry["copy"]
    old = json.loads(copy_path.read_text(encoding="utf-8"))
    new = {k: old[k] for k in old if k in local}
    new.update({k: v for k, v in reference.items() if k not in local})
    copy_path.write_text(json.dumps(new, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    src["commit"] = sha
    src["sha256"] = hashlib.sha256(data).hexdigest()
    entry["keys"] = key_digests(reference, local)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=pathlib.Path(__file__).resolve().parents[1], type=pathlib.Path)
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--online", action="store_true")
    g.add_argument("--update", nargs="?", const="HEAD", metavar="REF")
    a = ap.parse_args()
    manifest_path = a.root / MANIFEST
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    entries = manifest["copies"]
    if not entries:
        print(f"FAIL {MANIFEST} ne declare aucune copie : le controle ne prouverait rien")
        return 1
    if a.update:
        for e in entries:
            update(a.root, e, a.update)
        manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print("copies et manifeste mis a jour : relire le diff, puis python3 tools/check_board_copy.py")
        return 0
    errors = []
    for e in entries:
        errors += check(a.root, e)
        if a.online:
            errors += online(e)
    for err in errors:
        print("FAIL", err)
    print(f"copies de cartes ({len(entries)}) :", "divergentes" if errors else "conformes a leur reference")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
