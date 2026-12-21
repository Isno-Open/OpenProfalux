#!/usr/bin/env python3
"""tools/gen_board.py engendre la LED d'etat de chaque carte declaree : ce controle relit l'en-tete
engendre et le confronte a la declaration, carte par carte. Il refuse :
  - une broche, une luminosite ou une polarite engendree qui n'est pas celle declaree (broche
    oubliee, polarite inversee : la Super 0.2.21 etait declaree active haute, a l'envers) ;
  - une carte sans `ui.led_rgb` a qui l'on donnerait une LED RGB (elle doit rester comme avant) ;
  - un generateur qui accepte une declaration incomplete ou fausse au lieu de la refuser.

  python3 check_board_header.py [tools/gen_board.py]   (par defaut : celui du depot)
"""
import copy, importlib.util, json, pathlib, re, sys

sys.dont_write_bytecode = True   # rien a laisser dans tools/ (tools/__pycache__)

root = pathlib.Path(__file__).resolve().parents[3]
gen_path = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else root / "tools" / "gen_board.py"
spec = importlib.util.spec_from_file_location("gen_board", gen_path)
gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gen)

CHANNELS = ("red", "green", "blue")
# Une carte a mikroBUS s'engendre avec la declaration de l'ecran qu'on y branche, comme le fait
# firmware/main/CMakeLists.txt (DISPLAY_JSON) : sans elle, gen_board.py refuse la carte, et un refus
# de LED vu ici le serait pour une autre raison.
DISPLAY_JSON = root / "boards" / "mikrobus" / "oled-c.json"
display_decl = json.loads(DISPLAY_JSON.read_text(encoding="utf-8"))


def generate(d):
    return gen.header(d, display_decl, str(DISPLAY_JSON)) if "mikrobus" in d else gen.header(d)

errors = []


def macros(text):
    return dict(re.findall(r"^#define\s+(\w+)\s+(.+?)\s*$", text, re.M))


boards = sorted((root / "boards").glob("*.json"))
rgb_boards = 0
for path in boards:
    d = json.loads(path.read_text(encoding="utf-8"))
    ui = d.get("ui", {})
    m = macros(generate(d))
    name = path.name
    if "led_rgb" in ui:
        rgb_boards += 1
        want_kind = gen.LED_RGB_KIND_C[ui["led_rgb_kind"]]   # la sorte declaree, nommee par le generateur
        if m.get("LED_RGB_KIND") != want_kind:
            errors.append(f"{name} : LED_RGB_KIND {m.get('LED_RGB_KIND')!r}, attendu {want_kind!r}")
        for c in CHANNELS:
            if m.get(f"LED_PIN_{c.upper()}") != str(ui["led_rgb"][c]):
                errors.append(f"{name} : LED_PIN_{c.upper()} = {m.get(f'LED_PIN_{c.upper()}')}, declaree {ui['led_rgb'][c]}")
            if m.get(f"LED_BRIGHTNESS_{c.upper()}_PCT") != str(ui["led_brightness_pct"][c]):
                errors.append(f"{name} : luminosite {c} engendree {m.get(f'LED_BRIGHTNESS_{c.upper()}_PCT')}, declaree {ui['led_brightness_pct'][c]}")
        if m.get("LED_ACTIVE_HIGH") != ("1" if ui["led_active_high"] else "0"):
            errors.append(f"{name} : polarite engendree LED_ACTIVE_HIGH={m.get('LED_ACTIVE_HIGH')}, declaree {ui['led_active_high']}")
    else:
        if m.get("LED_RGB_KIND") != gen.LED_RGB_KIND_NONE_C:
            errors.append(f"{name} : aucune LED RGB declaree, mais LED_RGB_KIND = {m.get('LED_RGB_KIND')!r}")
        for c in CHANNELS:
            if m.get(f"LED_PIN_{c.upper()}") != "-1":
                errors.append(f"{name} : aucune LED RGB declaree, mais LED_PIN_{c.upper()} = {m.get(f'LED_PIN_{c.upper()}')}")
if rgb_boards == 0:
    errors.append("aucune carte ne declare de LED RGB : le controle ne prouverait rien (la Super en declare une)")

# Les refus, sur la Super : chaque declaration fausse doit arreter la generation.
super_d = json.loads((root / "boards" / "isno-super.json").read_text(encoding="utf-8"))


def refused(what, mutate):
    d = copy.deepcopy(super_d)
    mutate(d["ui"])
    try:
        generate(d)
    except SystemExit:
        return
    errors.append(f"gen_board.py accepte {what}")


refused("une LED RGB sans canal vert", lambda u: u["led_rgb"].pop("green"))
refused("une luminosite absente pour un canal", lambda u: u["led_brightness_pct"].pop("blue"))
refused("une LED RGB sans luminosite", lambda u: u.pop("led_brightness_pct"))
refused("une luminosite hors de 0..100", lambda u: u["led_brightness_pct"].update(red=101))
refused("une sorte de LED inconnue", lambda u: u.update(led_rgb_kind=u["led_rgb_kind"] + "_inconnue"))
refused("deux canaux sur la meme broche", lambda u: u["led_rgb"].update(green=u["led_rgb"]["red"]))
refused("une LED simple qui n'est aucun des canaux", lambda u: u.update(led=14))
refused("une LED RGB sans polarite declaree", lambda u: u.pop("led_active_high"))
refused("une broche negative", lambda u: u["led_rgb"].update(blue=-1))
refused("une sorte de LED sans LED RGB", lambda u: u.pop("led_rgb"))

for e in errors:
    print("FAIL", e)
print(f"LED d'etat engendree ({len(boards)} cartes) :", "en echec" if errors else "ok")
sys.exit(1 if errors else 0)
