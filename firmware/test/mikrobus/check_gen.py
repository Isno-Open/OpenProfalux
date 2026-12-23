#!/usr/bin/env python3
"""Le mikroBUS que tools/gen_board.py tire de chaque carte : BOARD_HAS_MIKROBUS suit la declaration, et ce qui casserait
en silence est refuse (puce sans second bus SPI, GPIO deja pris par une radio, deux broches sur le meme GPIO).

  python3 check_gen.py [chemin de gen_board.py]      (par defaut : ../../../tools/gen_board.py)
"""
import copy, importlib.util, json, pathlib, re, sys

sys.dont_write_bytecode = True
root = pathlib.Path(__file__).resolve().parents[3]
spec = importlib.util.spec_from_file_location("gen_board", sys.argv[1] if len(sys.argv) > 1 else root / "tools/gen_board.py")
gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gen)
errors = []
boards = [json.loads(f.read_text(encoding="utf-8")) for f in sorted((root / "boards").glob("*.json"))]
for b in boards:
    got = re.search(r"^#define BOARD_HAS_MIKROBUS\s+(\d)", gen.header(b), re.M)
    if not got or int(got[1]) != int("mikrobus" in b):
        errors.append("%s : BOARD_HAS_MIKROBUS ne suit pas sa declaration" % b["id"])
base = next(b for b in boards if "mikrobus" in b)


def refused(why, change):
    b = copy.deepcopy(base)
    change(b)
    try:
        gen.header(b)
    except SystemExit:
        return
    errors.append("gen_board accepte : " + why)


refused("un mikroBUS sur une puce sans second bus SPI", lambda b: b.update(mcu="esp32c3"))
refused("un mikroBUS qui reprend la selection d'une radio", lambda b: b["mikrobus"].update(pwm=b["radios"][0]["pins"]["cs"]))
refused("un mikroBUS sur le bus SPI des radios", lambda b: b["mikrobus"].update(sck=b["radios"][0]["pins"]["sck"]))
refused("deux broches du mikroBUS sur le meme GPIO", lambda b: b["mikrobus"].update(pwm=b["mikrobus"]["an"]))
refused("un mikroBUS incomplet", lambda b: b["mikrobus"].pop("an"))
print("\n".join(errors) or "mikroBUS (gen_board.py) : ok (%d cartes)" % len(boards))
sys.exit(bool(errors))
