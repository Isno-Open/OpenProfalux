#!/usr/bin/env python3
"""Les broches de l'ecran viennent de deux declarations, la carte (bloc `mikrobus`) et l'ecran
(boards/mikrobus/oled-c.json), croisees par tools/gen_board.py. Ce controle verifie :
  - que chaque carte de boards/ s'engendre encore, et que BOARD_HAS_MIKROBUS suit sa declaration ;
  - que chaque role de l'ecran (D/C, RST, CS, EN, R/W) tombe sur le GPIO que la CARTE donne a la broche du
    mikroBUS que l'ECRAN nomme : les valeurs attendues sont relues dans les deux JSON, pas recopiees ici ;
  - que gen_board refuse ce qui casserait en silence : une puce sans second bus SPI, un role sur une broche
    qui n'est pas du mikroBUS, deux roles sur la meme broche, un mikroBUS qui reprend un GPIO des radios,
    un controleur inconnu, une carte a mikroBUS sans declaration d'ecran.

  python3 check_gen.py [chemin de gen_board.py]      (par defaut : ../../../tools/gen_board.py)
"""
import copy, glob, json, pathlib, re, subprocess, sys, tempfile

here = pathlib.Path(__file__).resolve().parent
root = here / "../../.."
gen = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else root / "tools/gen_board.py"
display_json = root / "boards/mikrobus/oled-c.json"
errors = []
tmp = pathlib.Path(tempfile.mkdtemp())


def run(board, disp):
    """Engendre board_pins.h ; rend (code de sortie, texte, sortie d'erreur)."""
    bf, df, out = tmp / "carte.json", tmp / "ecran.json", tmp / "board_pins.h"
    bf.write_text(json.dumps(board))
    args = [sys.executable, str(gen), str(bf), str(out)]
    if disp is not None:
        df.write_text(json.dumps(disp))
        args.append(str(df))
    if out.exists():
        out.unlink()
    r = subprocess.run(args, capture_output=True, text=True)
    return r.returncode, out.read_text() if out.exists() else "", r.stderr + r.stdout


def macros(text):
    return dict(re.findall(r"^#define (\w+)\s+(.+?)(?:\s+/\*.*)?$", text, flags=re.M))


disp = json.loads(display_json.read_text())

# 1. Toutes les cartes declarees
boards = {pathlib.Path(f).stem: json.loads(pathlib.Path(f).read_text()) for f in sorted(glob.glob(str(root / "boards/*.json")))}
if not boards:
    errors.append("aucune carte lue dans boards/")
for name, b in boards.items():
    rc, text, err = run(b, disp)
    if rc:
        errors.append("%s ne s'engendre plus : %s" % (name, err.strip()))
        continue
    m = macros(text)
    want = "1" if b.get("mikrobus") else "0"
    if m.get("BOARD_HAS_MIKROBUS") != want:
        errors.append("%s : BOARD_HAS_MIKROBUS %s, sa declaration dit %s" % (name, m.get("BOARD_HAS_MIKROBUS"), want))
    if not b.get("mikrobus"):
        continue
    # 2. Chaque role de l'ecran sur le GPIO de la carte, lu dans les deux declarations
    for role, bus_pin in disp["pins"].items():
        macro = "DISPLAY_PIN_" + role.upper()
        target = m.get(macro, "")
        gpio = m.get(target, "")
        if gpio != str(b["mikrobus"][bus_pin]):
            errors.append("%s : %s = %s = %s, attendu GPIO%d (mikrobus.%s de la carte)"
                          % (name, macro, target, gpio, b["mikrobus"][bus_pin], bus_pin))
    for k in ("width", "height", "col_offset", "row_offset", "spi_hz"):
        if m.get("DISPLAY_" + k.upper()) != str(disp[k]):
            errors.append("%s : DISPLAY_%s ne reprend pas la declaration de l'ecran" % (name, k.upper()))
    if m.get("MIKROBUS_SPI_HOST") == m.get("CC1101_SPI_HOST"):
        errors.append("%s : l'ecran partage le bus SPI des radios" % name)

# 3. Ce que gen_board doit refuser
mb_board = next((b for b in boards.values() if b.get("mikrobus")), None)
if mb_board is None:
    errors.append("aucune carte a mikroBUS dans boards/ : les refus ne sont pas eprouves")
else:
    def refused(why, board=mb_board, d=disp, with_disp=True):
        rc, _, _ = run(board, d if with_disp else None)
        if rc == 0:
            errors.append("gen_board accepte : " + why)

    b = copy.deepcopy(mb_board); b["mcu"] = "esp32c3"
    refused("un mikroBUS sur une puce sans second bus SPI (esp32c3)", board=b)
    d = copy.deepcopy(disp); d["pins"]["dc"] = "rx"
    refused("un role sur une broche qui n'est pas du mikroBUS", d=d)
    d = copy.deepcopy(disp); d["pins"]["dc"] = d["pins"]["cs"]
    refused("deux roles sur la meme broche du mikroBUS", d=d)
    d = copy.deepcopy(disp); d["pins"]["rst"] = "sck"
    refused("un role sur l'horloge SPI du mikroBUS", d=d)
    b = copy.deepcopy(mb_board); b["mikrobus"]["pwm"] = b["radios"][0]["pins"]["cs"]
    refused("un mikroBUS qui reprend la selection d'une radio", board=b)
    b = copy.deepcopy(mb_board); b["mikrobus"]["sck"] = b["radios"][0]["pins"]["sck"]
    refused("un mikroBUS sur le bus SPI des radios", board=b)
    d = copy.deepcopy(disp); d["controller"] = "ssd1306"
    refused("un controleur que le firmware ne pilote pas", d=d)
    d = copy.deepcopy(disp); del d["panel"]["remap"]
    refused("une dalle sans son reglage remap", d=d)
    refused("une carte a mikroBUS sans declaration d'ecran", with_disp=False)

if errors:
    print("Declarations de l'ecran (gen_board.py) : %d defaut(s)" % len(errors))
    for e in errors:
        print("  - " + e)
    sys.exit(1)
print("Declarations de l'ecran (gen_board.py) : ok (%d cartes)" % len(boards))
