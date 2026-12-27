#!/usr/bin/env python3
"""Les essais (src/lib/positionLayout.test.ts, src/display.test.ts) prouvent les calculs et le choix garde. Ils ne
prouvent pas que l'onglet Volets et Systeme › Appareil s'en SERVENT. Ce controle lit les composants et refuse :
  - un clic qui ne passe pas par positionAt, ou compte sur le cadre de la fenetre au lieu de sa vitre ;
  - une position envoyee sans la garde de positionAt (NaN d'une jauge sans taille) ;
  - des fleches qui ne passent pas par stepped, ou ignorent le dessin ;
  - une jauge qui n'est pas une barre par defaut ;
  - une fenetre sur une tuile sans position, ou sur un portail ; une tuile ordinaire sans sa barre ;
  - une carte « Affichage » qui ne garde pas le choix.

  python3 check_wiring.py [racine ui/src]      (par defaut : ../../src)
"""
import pathlib, re, sys

src = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent / "../../src")
bar = (src / "components/domain/PositionBar.vue").read_text(encoding="utf-8")
tile = (src / "components/domain/ShutterTile.vue").read_text(encoding="utf-8")
card = (src / "views/system/DeviceSection.vue").read_text(encoding="utf-8")
errors = []


def body(code, name):
    """Le corps d'une fonction, jusqu'a la premiere accolade fermante en debut de ligne."""
    m = re.search(r"function " + name + r"\([^)]*\): void \{\n([\s\S]*?)\n\}", code)
    return m.group(1) if m else ""


click, key = body(bar, "onClick"), body(bar, "onKey")
if not re.search(r"const chosen = vertical\.value \? positionAt\(e\.clientY - r\.top - el\.clientTop, el\.clientHeight\) : positionAt\(e\.clientX - r\.left, r\.width\);", click):
    errors.append("le clic ne compte pas par positionAt, sur la vitre de la fenetre et sur la largeur de la barre")
if not re.search(r"^\s*if \(chosen !== null\) emit\('choose', chosen\);$", click, re.M):
    errors.append("le clic envoie une position sans la garde de positionAt")
if not re.search(r"const next = stepped\(props\.position, e\.key, props\.layout\);", key) \
        or not re.search(r"if \(next !== null\) \{ e\.preventDefault\(\); emit\('choose', next\); \}", key):
    errors.append("les fleches ne passent pas par stepped, selon le dessin")
if len(re.findall(r"emit\('choose'", bar)) != 2:
    errors.append("PositionBar envoie une position ailleurs que par le clic et les fleches")
if not re.search(r"\{ position: null, layout: POSITION_LAYOUT\.bar \}", bar):
    errors.append("la jauge n'est pas une barre par defaut")
if not re.search(r"const vertical = computed\(\(\) => props\.layout === POSITION_LAYOUT\.window\);", bar):
    errors.append("la jauge ne se dessine pas en fenetre selon son dessin")

if not re.search(r"const vertical = computed\(\(\) => positional\.value && !isGate\.value && positionLayout\.value === POSITION_LAYOUT\.window\);", tile):
    errors.append("une tuile passe en fenetre sans position a montrer, ou en portail, ou sans le choix du navigateur")
order = re.search(r'<GateControl v-if="isGate"[^\n]*\n\s*<div v-else-if="vertical" class="drive">\n'
                  r'\s*<ShutterControl vertical [^\n]*\n'
                  r'\s*<PositionBar :layout="POSITION_LAYOUT\.window" :position="device\.position" [^\n]*@choose="p => send\(COMMAND\.position, p\)" />\n'
                  r'\s*</div>\n\s*<ShutterControl v-else ', tile)
if not order:
    errors.append("la tuile en fenetre n'a pas son pave en colonne et sa fenetre, apres le portail")
if not re.search(r'<PositionBar v-if="positional && !vertical" :position="device\.position" [^\n]*@choose="p => send\(COMMAND\.position, p\)" />', tile):
    errors.append("une tuile qui montre une position, hors fenetre, n'a plus sa barre")
if len(re.findall(r"<PositionBar ", tile)) != 2:
    errors.append("la tuile dessine la position ailleurs qu'en fenetre ou en barre")

if not re.search(r'<OpSelect id="layout-select" :model-value="positionLayout" :options="layoutOptions" @update:model-value="chooseLayout" />', card):
    errors.append("la carte « Affichage » ne montre pas le dessin choisi, ou ne le change pas")
if not re.search(r"const next = POSITION_LAYOUTS\.find\(l => l === value\);\n\s*if \(next\) setPositionLayout\(next\);", body(card, "chooseLayout")):
    errors.append("le choix de la carte « Affichage » n'est pas garde (setPositionLayout)")

for e in errors:
    print("ECHEC :", e)
print("cablage du dessin de la position : ok" if not errors else f"{len(errors)} erreur(s)")
sys.exit(1 if errors else 0)
