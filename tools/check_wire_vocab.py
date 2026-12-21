#!/usr/bin/env python3
"""Le vocabulaire du fil entre le firmware (C) et l'interface (TypeScript) ne vit pas dans un seul fichier :
aucun des deux langages ne lit l'autre. Chaque cote le declare une fois, et ce controle refuse la divergence :
  - la decision d'enregistrement d'un volet enrole : ER_FOLLOW_NAME_* (firmware/main/enrol_remote.h) contre
    FOLLOW (ui/src/domain.ts) ;
  - les commandes du pave : PFX_MOVES (firmware/main/pfx_buttons.c) contre COMMAND.up/stop/down
    (ui/src/domain.ts) ;
  - les boutons Profalux des fausses donnees : PFX_BUTTON (ui/src/api/mock.ts) contre PFX_BTN_*
    (firmware/main/pfx_buttons.h).

    python3 tools/check_wire_vocab.py [--root <racine du depot>]
"""
import pathlib, re, sys

root = pathlib.Path(sys.argv[2] if len(sys.argv) > 2 and sys.argv[1] == "--root" else pathlib.Path(__file__).parent / "..")
read = lambda rel: (root / rel).read_text(encoding="utf-8")


def ts_object(src: str, name: str) -> dict:
    """Les paires cle: 'valeur' (ou nombre) de `export const NAME = { ... }` ou `const NAME = { ... }`."""
    m = re.search(r"const %s = \{([^}]*)\}" % name, src)
    if not m:
        sys.exit(f"{name} introuvable")
    return {k: v.strip("'") for k, v in re.findall(r"(\w+):\s*('[^']*'|\d+)", m.group(1))}


errors = []
header, domain = read("firmware/main/enrol_remote.h"), read("ui/src/domain.ts")
firmware_follow = {k.lower(): v for k, v in re.findall(r'#define ER_FOLLOW_NAME_(\w+)\s+"([^"]*)"', header)}
if not firmware_follow:
    errors.append("ER_FOLLOW_NAME_* introuvables dans enrol_remote.h")
if firmware_follow != ts_object(domain, "FOLLOW"):
    errors.append(f"decision d'enregistrement : firmware {firmware_follow}, interface {ts_object(domain, 'FOLLOW')}")

buttons_c, buttons_h = read("firmware/main/pfx_buttons.c"), read("firmware/main/pfx_buttons.h")
btn = {k.lower(): int(v, 16) for k, v in re.findall(r"#define PFX_BTN_(\w+)\s+(0x[0-9A-Fa-f]+)", buttons_h)}
moves = {a: btn.get(b.lower()) for a, b in re.findall(r'\{\s*"(\w+)",\s*PFX_BTN_(\w+)\s*\}', buttons_c)}
command = ts_object(domain, "COMMAND")
ui_moves = {command.get(k) for k in ("up", "stop", "down")}
if set(moves) != ui_moves:
    errors.append(f"commandes du pave : firmware {sorted(moves)}, interface {sorted(v for v in ui_moves if v)}")
mock = {k: int(v) for k, v in ts_object(read("ui/src/api/mock.ts"), "PFX_BUTTON").items()}
if mock != btn:
    errors.append(f"boutons Profalux : firmware {btn}, fausses donnees {mock}")

for e in errors:
    print("ECHEC :", e)
print("vocabulaire du fil : ok" if not errors else f"{len(errors)} erreur(s)")
sys.exit(1 if errors else 0)
