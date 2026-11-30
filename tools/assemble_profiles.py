#!/usr/bin/env python3
"""Assemble le catalogue que le firmware embarque : le catalogue du projet, plus les profils proposes.

    python3 tools/assemble_profiles.py firmware/main/web/profiles.json profiles build/catalog/profiles.json [boards/<carte>.json]

Le catalogue du projet (firmware/main/web/profiles.json) porte les protocoles, les types et les profils de base. Les
profils proposes par la communaute vivent un par fichier, profiles/<id>.json : une proposition ne touche qu'un fichier
(docs/PROFILES.md, section 8). Chacun est un profil DERIVE, de la meme forme qu'un profil ecrit sur le boitier et
exporte : le generateur de l'interface (ui/scripts/gen-catalog.ts) les controle avec les memes regles, en CI.

La carte peut declarer les siens (champ profiles de boards/<carte>.json, ecrit par le fabricant de la carte) : des
profils derives aussi, controles de la meme facon, et dans la bande de CETTE carte. Ils ne vont que dans le firmware
de cette carte.

Ils sont ajoutes a la suite des profils du projet, une base toujours avant ce qui en derive (le lecteur du firmware
lit dans l'ordre). Appele par CMake a la configuration, comme gen_board.py ; rien d'engendre n'est commis. Un fichier
deja a jour n'est pas reecrit.
"""
import json
import os
import sys


def contributed(directory):
    """Les profils proposes, dans l'ordre de leur nom de fichier. Le nom est l'identifiant du profil."""
    out = []
    if not os.path.isdir(directory):
        return out
    for name in sorted(os.listdir(directory)):
        if not name.endswith(".json"):
            continue
        with open(os.path.join(directory, name), encoding="utf-8") as f:
            profile = json.load(f)
        if not isinstance(profile, dict) or "%s.json" % profile.get("id") != name:
            raise SystemExit("%s : le nom du fichier doit etre l'identifiant du profil (<id>.json)" % name)
        out.append(profile)
    return out


def board_profiles(path):
    """Les profils que la carte declare (champ profiles de boards/<carte>.json), dans leur ordre."""
    if not path:
        return []
    with open(path, encoding="utf-8") as f:
        out = json.load(f).get("profiles", [])
    if not isinstance(out, list) or not all(isinstance(p, dict) and isinstance(p.get("id"), str) for p in out):
        raise SystemExit("%s : profiles doit etre une liste de profils, chacun avec son id" % path)
    return out


def assemble(core, extra):
    """Le catalogue du projet, plus les profils proposes, une base avant ce qui en derive."""
    known = {p["id"] for p in core["profiles"]}
    ordered, pending = [], list(extra)
    while pending:
        ready = [p for p in pending if p.get("inherits") in known]
        if not ready:
            raise SystemExit("profils proposes sans base connue : %s" % ", ".join(p["id"] for p in pending))
        for p in ready:
            if p["id"] in known:
                raise SystemExit("%s : identifiant deja pris" % p["id"])
            known.add(p["id"])
            ordered.append(p)
        pending = [p for p in pending if p not in ready]
    doc = dict(core)
    doc["profiles"] = list(core["profiles"]) + ordered
    return doc


def main(argv):
    if len(argv) not in (4, 5):
        print(__doc__, file=sys.stderr)
        return 2
    core_path, directory, out_path = argv[1:4]
    board = argv[4] if len(argv) == 5 else ""
    with open(core_path, encoding="utf-8") as f:
        core = json.load(f)
    text = json.dumps(assemble(core, contributed(directory) + board_profiles(board)), ensure_ascii=False, indent=1) + "\n"
    os.makedirs(os.path.dirname(out_path) or ".", exist_ok=True)
    if os.path.exists(out_path):
        with open(out_path, encoding="utf-8") as f:
            if f.read() == text:
                return 0
    with open(out_path, "w", encoding="utf-8") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
