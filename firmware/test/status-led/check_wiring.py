#!/usr/bin/env python3
"""Le banc prouve que status_led.c sait decider la couleur. Il ne prouve pas que le firmware s'en
SERT : en 0.2.21 la carte declarait sa LED, gen_board.py en engendrait la broche, et aucun code ne
la pilotait (Super v1.1 eteinte, essai du 2026-12-19). Ce controle lit le code et refuse :
  - un demarrage qui ne prend pas la LED en tout premier, ou qui ne lance pas sa tache apres la
    reprise du WiFi du launcher ;
  - un wifi_bridge.c qui ne signale pas a la LED chacun des changements du lien : client lance,
    adresse obtenue, lien perdu, point d'acces de configuration, mode secours ;
  - un pilote qui ne pose pas les trois canaux declares, ou qui ne lit pas la polarite declaree ;
  - un autre fichier que status_led_target.c qui touche les broches de la LED RGB (deux pilotes
    sur la meme broche : « gpio: conflict found », vu sur le launcher le 2026-12-18) ;
  - un composant qui ne compile pas status_led.c et status_led_target.c.

  python3 check_wiring.py [racine firmware/main]      (par defaut : ../../main)
"""
import pathlib, re, sys

main = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent / "../../main")


def body(src: str, signature: str) -> str:
    """Le corps de la fonction dont la definition commence par signature (accolades equilibrees)."""
    start = src.find(signature)
    if start < 0:
        return ""
    i = src.index("{", start)
    depth = 0
    for j in range(i, len(src)):
        depth += {"{": 1, "}": -1}.get(src[j], 0)
        if depth == 0:
            return src[i:j + 1]
    return ""


def branch(src: str, condition: str) -> str:
    """Le bloc qui suit `condition` dans une chaine de if / else if (accolades equilibrees)."""
    start = src.find(condition)
    if start < 0:
        return ""
    return body(src[start:], condition)


def calls(src: str, link: str) -> bool:
    return re.search(r"\bstatus_led_set_wifi\(\s*%s\s*\)" % re.escape(link), src) is not None


errors = []
boot = (main / "main.c").read_text(encoding="utf-8")
bridge = (main / "wifi_bridge.c").read_text(encoding="utf-8")
target = (main / "status_led_target.c").read_text(encoding="utf-8")
cmake = (main / "CMakeLists.txt").read_text(encoding="utf-8")

# Le demarrage : la LED prise en premier (le rouge de R92 ment des la mise sous tension), puis
# montree une fois le reseau connu, donc APRES la reprise du WiFi du launcher.
app = body(boot, "void app_main(void)")
first = re.search(r"\{\s*(?:/\*.*?\*/\s*)*status_led_init\(\);", app, re.S)
if not first:
    errors.append("app_main ne prend pas la LED en toute premiere instruction")
adopt = app.find("launcher_wifi_adopt(")
initial = re.search(r"status_led_set_wifi\(\s*s_wifi_ssid\[0\]\s*\?\s*STATUS_LINK_CONNECTING\s*:\s*STATUS_LINK_UNCONFIGURED\s*\)", app)
start = app.find("status_led_start();")
if not initial:
    errors.append("app_main ne donne pas a la LED l'etat du reseau connu (configure ou non)")
elif adopt < 0 or initial.start() < adopt:
    errors.append("l'etat initial de la LED est pose AVANT la reprise du WiFi du launcher : un reseau repris serait montre non configure")
if start < 0:
    errors.append("app_main ne lance pas la tache de la LED (status_led_start)")
elif initial and start < initial.start():
    errors.append("la tache de la LED demarre avant de connaitre l'etat du reseau")

# wifi_bridge.c : chaque changement du lien est dit a la LED, au bon endroit.
want = [
    (body(bridge, "int wifi_bridge_start_sta("), "STATUS_LINK_CONNECTING", "le lancement du client"),
    (body(bridge, "int wifi_bridge_start_softap("), "STATUS_LINK_SETUP_AP", "le point d'acces de configuration"),
    (body(bridge, "int wifi_bridge_start_fallback("), "STATUS_LINK_CONNECTING", "le mode secours"),
    (branch(bridge, "if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)"), "STATUS_LINK_CONNECTING", "la perte du lien"),
    (branch(bridge, "if (base == IP_EVENT && (id == IP_EVENT_STA_GOT_IP || id == IP_EVENT_ETH_GOT_IP))"), "STATUS_LINK_CONNECTED", "l'adresse obtenue"),
]
for src, link, what in want:
    if not src:
        errors.append(f"wifi_bridge.c : {what} introuvable, le controle est a mettre a jour")
    elif not calls(src, link):
        errors.append(f"wifi_bridge.c : {what} ne le dit pas a la LED ({link})")
if not re.search(r'#include "status_led_target.h"', bridge):
    errors.append("wifi_bridge.c n'inclut pas status_led_target.h")

# Le pilote : les trois canaux declares, la polarite declaree, la luminosite de chaque canal.
for ch in ("RED", "GREEN", "BLUE"):
    if not re.search(r"\[STATUS_LED_CH_%s\]\s*=\s*LED_PIN_%s\b" % (ch, ch), target):
        errors.append(f"status_led_target.c ne pose pas le canal {ch} sur LED_PIN_{ch}")
    if not re.search(r"\[STATUS_LED_CH_%s\]\s*=\s*LED_BRIGHTNESS_%s_PCT\b" % (ch, ch), target):
        errors.append(f"status_led_target.c ne lit pas la luminosite declaree du canal {ch}")
if len(re.findall(r"LED_ACTIVE_HIGH != 0", target)) < 2:
    errors.append("status_led_target.c ne lit pas la polarite declaree (LED_ACTIVE_HIGH) a l'allumage ET a l'init")
if not re.search(r"for \(int ch = 0; ch < STATUS_LED_CH_COUNT; ch\+\+\)[\s\S]{0,400}?ledc_update_duty", target):
    errors.append("status_led_target.c ne pose pas tous les canaux a chaque couleur")

# Un seul pilote possede les broches de la LED RGB.
for path in sorted(main.glob("*.c")):
    if path.name == "status_led_target.c":
        continue
    src = path.read_text(encoding="utf-8")
    for m in re.finditer(r"\bLED_PIN_(RED|GREEN|BLUE)\b", src):
        line = src.count("\n", 0, m.start()) + 1
        errors.append(f"{path.name}:{line} touche une broche de la LED RGB hors de status_led_target.c")

for f in ("status_led.c", "status_led_target.c"):
    if f'"{f}"' not in cmake:
        errors.append(f"{f} n'est pas compile (CMakeLists.txt du composant)")

for e in errors:
    print("FAIL", e)
print("cablage de la LED d'etat :", "en echec" if errors else "ok")
sys.exit(1 if errors else 0)
