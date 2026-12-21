#!/usr/bin/env python3
"""Controle du generateur tools/gen_rx_frames.py et de la declaration des trames dans profiles.json.

    python3 check_gen.py [racine du depot]   (defaut : le depot de ce fichier)

1. Le generateur prend le MINIMUM des trames declarees, et refuse un catalogue sans declaration ou
   une valeur qui n'est pas un entier > 0 (catalogues d'essai ecrits ici).
2. Il accepte le vrai catalogue.
3. La declaration se verifie contre l'encodeur : chaque profil KeeLoq (celui qui regle tx.te_us,
   voir le _contract de profiles.json) declare rx.frame_symbols, et sa valeur est celle de la trame
   que le firmware emet et decode : preambule (PROFALUX_PREAMBLE_ELEMENTS alternances, hardware_config.h)
   et entete en symboles RMT, puis RXC_FULL_BITS bits (rx_confirm.h), un symbole par bit. Un nouveau
   profil KeeLoq qui oublie la declaration, ou une valeur recopiee fausse, est refuse.
Rend 1 au premier ecart.
"""
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "../../.."))
GEN = os.path.join(ROOT, "tools/gen_rx_frames.py")
MAIN = os.path.join(ROOT, "firmware/main")
fails = 0


def check(ok, name):
    global fails
    print(("  ok   " if ok else "  FAIL ") + name)
    if not ok:
        fails += 1


spec = importlib.util.spec_from_file_location("gen_rx_frames", GEN)
gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gen)
KEY = gen.FRAME_SYMBOLS_KEY


def catalog(*frames):
    return {"profils": [{"nom": f"p{i}", "rx": ({KEY: f} if f is not None else {})} for i, f in enumerate(frames)]}


def refused(cat):
    try:
        gen.shortest_frame(cat)
    except ValueError:
        return True
    return False


print("Controle de gen_rx_frames.py et des trames declarees")
check(gen.shortest_frame(catalog(78, 40, None))[0] == 40, "G1 le minimum des trames declarees (78, 40) : 40")
check(refused(catalog(None, None)), "G2 aucune trame declaree : refuse")
check(refused(catalog(78, 0)), "G3 trame de 0 symbole : refusee")
check(refused(catalog(78, True)), "G4 booleen : refuse")
check(refused(catalog(78, "78")), "G5 texte : refuse")

with tempfile.TemporaryDirectory() as d:
    out = os.path.join(d, "rx_frames.h")
    r = subprocess.run([sys.executable, GEN, os.path.join(MAIN, "web/profiles.json"), os.path.join(ROOT, "boards/isno-super.json"), out], capture_output=True, text=True)
    check(r.returncode == 0 and "#define RX_FRAME_SYMBOLS_MIN" in open(out).read(), "G6 le vrai catalogue est accepte")


# Nom du decodeur KeeLoq au catalogue : sa seule definition est dans rx_decoders.h (RX_DEC_NAME_KEELOQ).
_m = re.search(r'#define\s+RX_DEC_NAME_KEELOQ\s+"([^"]+)"', open(os.path.join(MAIN, "rx_decoders.h"), encoding="utf-8").read())
if not _m:
    sys.exit("RX_DEC_NAME_KEELOQ introuvable dans rx_decoders.h : controle a mettre a jour")
KEELOQ = _m.group(1)

# Plan de l'ecoute : chaque decodeur sur la radio de sa bande, reglage qui couvre la bande.
real = json.load(open(os.path.join(MAIN, "web/profiles.json"), encoding="utf-8"))
super_board = json.load(open(os.path.join(ROOT, "boards/isno-super.json"), encoding="utf-8"))
bands = [r["band"] for r in super_board["radios"]]
decls, defaults, _ = gen.listen_plan(real, super_board)
by_name = {pr.get("nom"): pr for pr in real["profils"]}
check(all(bands[d[0]] == by_name[d[6]]["band"] for d in decls) and len(decls) == sum(
      1 for pr in real["profils"] if (pr.get("rx") or {}).get(gen.DECODER_KEY) and pr.get("band") in bands),
      "G7 Super : chaque profil recu ecoute sur la radio de sa bande")
check(all(d[3] == (by_name[d[6]].get("rx") or {}).get("bandwidth_khz", 0) and d[4] == (by_name[d[6]].get("rx") or {}).get("datarate_baud", 0)
          and d[5] == ((by_name[d[6]].get("rx") or {}).get(gen.AGC_HYST_KEY) is True) for d in decls),
      "G8 chaque profil recu porte SON reglage de demodulation (bande, debit, hysteresis)")
for radio in range(len(bands)):
    want = [pr["freq_khz"] for pr in real["profils"] if pr.get("band") == bands[radio] and (pr.get("rx") or {}).get(gen.LISTEN_DEFAULT_KEY)]
    check(defaults[radio] == (want[0] if want else 0),
          f"G8b radio {radio} ({bands[radio]}) : porteuse d'ecoute par defaut {defaults[radio]} = celle de rx.listen_default {want}")
atom = json.load(open(os.path.join(ROOT, "boards/m5-atom-lite.json"), encoding="utf-8"))
d_atom, t_atom, _ = gen.listen_plan(real, atom)
check(len(t_atom) == 1 and all(d[0] == 0 for d in d_atom) and len(d_atom) == sum(
      1 for pr in real["profils"] if (pr.get("rx") or {}).get(gen.DECODER_KEY) and pr.get("band") == atom["radios"][0]["band"]),
      "G9 carte a une radio : seuls les profils de sa bande, rien d'autre")
def plan_refused(cat, board):
    try:
        gen.listen_plan(cat, board)
    except ValueError:
        return True
    return False
check(plan_refused({"profils": [{"nom": "x", "band": "868", "rx": {"decoder": KEELOQ, "frame_symbols": 78}}]}, super_board),
      "G10 profil recu sans porteuse : refuse")
check(plan_refused({"profils": [{"nom": "x", "band": "433", "freq_khz": 433920, "rx": {"decoder": "came-top432"}}]}, super_board),
      "G11 radio 0 sans forme de trame (decoupage DMA) : refuse")
check(plan_refused({"profils": [{"nom": "k", "band": "868", "freq_khz": 868425, "rx": {"decoder": KEELOQ, "frame_symbols": 78}},
                                {"nom": "a", "band": "433", "freq_khz": 433420, "rx": {"decoder": "somfy-rts", "listen_default": True}},
                                {"nom": "b", "band": "433", "freq_khz": 433920, "rx": {"decoder": "came-top432", "listen_default": True}}]}, super_board),
      "G12 deux porteuses d'ecoute par defaut sur la meme bande : refuse")


def define(path, name):
    m = re.search(rf"#define\s+{name}\s+(\d+)", open(path, encoding="utf-8").read())
    if not m:
        sys.exit(f"{name} introuvable dans {path} : controle a mettre a jour")
    return int(m.group(1))


preamble = define(os.path.join(MAIN, "hardware_config.h"), "PROFALUX_PREAMBLE_ELEMENTS")
bits = define(os.path.join(MAIN, "rx_confirm.h"), "RXC_FULL_BITS")
# Alternances H,L,...,H du preambule puis le silence d'entete : une paire haut et bas par symbole.
keeloq_symbols = (preamble + 1) // 2 + bits
profiles = json.load(open(os.path.join(MAIN, "web/profiles.json"), encoding="utf-8"))["profils"]
keeloq = [p for p in profiles if "te_us" in (p.get("tx") or {})]
check(len(keeloq) > 0, "K0 le catalogue a des profils KeeLoq")
for p in keeloq:
    got = (p.get("rx") or {}).get(KEY)
    check(got == keeloq_symbols, f"K1 {p.get('nom')} : rx.{KEY} = {got}, trame KeeLoq = {keeloq_symbols}")
    check((p.get("rx") or {}).get(gen.DECODER_KEY) == KEELOQ, f"K2 {p.get('nom')} : rx.{gen.DECODER_KEY} = {KEELOQ}")

print("ECHEC : %d controle(s)" % fails if fails else "OK")
sys.exit(1 if fails else 0)
