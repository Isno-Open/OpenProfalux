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
  - un composant qui ne compile pas status_led.c et status_led_target.c ;
  - un retour au launcher par le bouton qui n'est pas lance au demarrage (apres la LED), qui ne
    trouve pas la note par son sous-type, qui redemarre sans l'avoir effacee, qui ecoute sans
    launcher, qui ne passe pas par la decision de button_hold.c, ou qui ne montre pas l'appui ;
  - une adresse de flash ecrite en dur dans launcher_return.c, ou le bouton lu ailleurs ;
  - un retour par la page web dont la route existe sans launcher, qui n'efface pas par la
    fonction commune, qui redemarre sans effacement reussi ni reponse, ou un bouton affiche
    sans que le boitier annonce le launcher.

  python3 check_wiring.py [firmware/main [ui]]      (par defaut : ../../main et ../../../ui)
"""
import pathlib, re, sys

main = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent / "../../main")
ui = pathlib.Path(sys.argv[2] if len(sys.argv) > 2 else pathlib.Path(__file__).parent / "../../../ui")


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

# Le retour au launcher par un appui long (launcher_return.c, contrat du launcher : lchr_boot).
ret = (main / "launcher_return.c").read_text(encoding="utf-8")
rstart = app.find("launcher_return_start();")
if rstart < 0:
    errors.append("app_main ne lance pas l'ecoute du bouton (launcher_return_start)")
elif start >= 0 and rstart < start:
    errors.append("l'ecoute du bouton demarre avant la LED : l'appui long ne se verrait pas")
# Detection et effacement : UNE fonction de chaque, partagee par le bouton et la page web.
note_fn = body(ret, "static const esp_partition_t *boot_note(void)")
if not re.search(r"#if BOARD_IS_ISNO\s*return esp_partition_find_first\(\s*ESP_PARTITION_TYPE_DATA,\s*\(esp_partition_subtype_t\)LAUNCHER_BOOT_NOTE_SUBTYPE[^;]*;\s*#else\s*return NULL;\s*#endif", note_fn):
    errors.append("boot_note ne cherche pas la note par son sous-type, ou la cherche sur une carte qui ne se declare pas ISNO")
if not re.search(r"return boot_note\(\) != NULL;", body(ret, "bool launcher_return_available(void)")):
    errors.append("launcher_return_available ne dit pas si la note du launcher existe")
erase_fn = body(ret, "bool launcher_return_erase(void)")
if not re.search(r"const esp_partition_t \*note = boot_note\(\);\s*if \(note == NULL\)\s*\{[^}]*return false;", erase_fn):
    errors.append("launcher_return_erase efface sans avoir trouve la note du launcher")
if "esp_partition_erase_range(note, 0, note->size)" not in erase_fn:
    errors.append("launcher_return_erase n'efface pas le secteur entier de la note du launcher")
if not re.search(r"if \(err != ESP_OK\)\s*\{[^}]*return false;", erase_fn):
    errors.append("launcher_return_erase annonce un effacement reussi meme quand il a echoue")
lstart = body(ret, "void launcher_return_start(void)\n{")
if not re.search(r"if \(!launcher_return_available\(\)\)\s*\{[^}]*return;", lstart) or \
   lstart.find("launcher_return_available") > lstart.find("xTaskCreate("):
    errors.append("launcher_return_start ecoute le bouton sans avoir trouve le launcher")
task = body(ret, "static void button_task(")
if "button_hold_step(&hold, low," not in task:
    errors.append("la tache du bouton ne passe pas par la decision de button_hold.c")
if not re.search(r"gpio_get_level\(\(gpio_num_t\)BTN_PIN\)\s*==\s*BUTTON_PRESSED_LEVEL", task):
    errors.append("la tache du bouton ne lit pas la broche declaree (BTN_PIN) au niveau de l'appui")
if "status_led_set_return(led_for(st));" not in task:
    errors.append("la tache du bouton ne montre pas le geste sur la LED")
led = body(ret, "static status_led_return_t led_for(")
if not re.search(r"case BUTTON_HOLD_HOLDING:\s*return STATUS_RETURN_HOLDING;", led) or \
   not re.search(r"case BUTTON_HOLD_WAIT_RELEASE:[\s\S]*?return STATUS_RETURN_ACCEPTED;", led):
    errors.append("led_for ne montre pas l'appui (clignotement) puis « relache » (fixe)")
if not re.search(r"if \(st == BUTTON_HOLD_RETURN && !launcher_return_erase\(\)\)\s*\{\s*button_hold_abort\(&hold\);", task):
    errors.append("la tache n'efface pas la note a la fin de l'appui long, ou ne renonce pas quand l'effacement echoue")
# Le redemarrage : UN seul, et seulement quand la decision a vu le bouton relache (GPIO0 est la
# broche d'amorcage : doigt pose, la Super part en mode telechargement, carte 2, 2026-12-19).
restarts = [m.start() for m in re.finditer(r"esp_restart\(\);", ret)]
guard = re.search(r"\} else if \(st == BUTTON_HOLD_RESTART\) \{", task)
if len(restarts) != 1:
    errors.append(f"launcher_return.c redemarre en {len(restarts)} endroits : un seul, apres le relachement")
elif not guard:
    errors.append("le redemarrage n'est pas garde par BUTTON_HOLD_RESTART (relachement vu par la decision)")
else:
    after = task[guard.end():]   # la branche s'arrete a sa premiere accolade fermante
    if "esp_restart();" not in after[:after.find("}")]:
        errors.append("le redemarrage n'est pas dans la branche BUTTON_HOLD_RESTART : il partirait doigt pose")
if re.search(r"0x[0-9a-fA-F]{4,}", ret):
    errors.append("launcher_return.c ecrit une adresse en dur : la note se trouve par son sous-type")
for path in sorted(main.glob("*.c")):
    if path.name == "launcher_return.c":
        continue
    src = path.read_text(encoding="utf-8")
    for m in re.finditer(r"\bBTN_PIN\b", src):
        line = src.count("\n", 0, m.start()) + 1
        errors.append(f"{path.name}:{line} lit le bouton hors de launcher_return.c")

# Le retour au launcher par la page web (web_ui.c) : route enregistree seulement sur une carte ISNO
# avec launcher (ailleurs : 404), effacement par la fonction commune, redemarrage seulement apres un
# effacement reussi et la reponse envoyee, et l'interface prevenue par la meme valeur.
web = (main / "web_ui.c").read_text(encoding="utf-8")
if not re.search(r's_launcher = launcher_return_available\(\);\s*if \(s_launcher\)\s*reg\(s, "/api/launcher/return", HTTP_POST, h_launcher_return\);', web):
    errors.append("la route /api/launcher/return n'est pas reservee aux cartes ISNO avec launcher")
if web.count('"/api/launcher/return"') != 1:
    errors.append("la route /api/launcher/return est enregistree ailleurs que sous la condition du launcher")
if not re.search(r'\\"launcher\\":%d[\s\S]*?s_launcher \? 1 : 0', body(web, "static esp_err_t h_ota_status(")):
    errors.append("/api/ota/status ne dit pas a l'interface si le launcher est la")
hret = body(web, "static esp_err_t h_launcher_return(")
erase_at = hret.find("if (!launcher_return_erase()) {")
reply_at = hret.find('httpd_resp_sendstr(r, "{\\"ok\\":1}");')
restart_at = hret.find("esp_restart();")
if erase_at < 0:
    errors.append("la route du launcher n'appelle pas launcher_return_erase (la fonction commune au bouton)")
elif not re.search(r"if \(!launcher_return_erase\(\)\) \{[^}]*return httpd_resp_sendstr", hret):
    errors.append("la route du launcher continue alors que l'effacement a echoue")
if restart_at < 0 or not (0 <= erase_at < reply_at < restart_at):
    errors.append("la route du launcher redemarre sans avoir efface la note puis repondu")
elif "vTaskDelay(pdMS_TO_TICKS(LAUNCHER_RETURN_RESTART_MS));" not in hret[reply_at:restart_at]:
    errors.append("la route du launcher redemarre sans laisser partir la reponse")
for path in sorted(main.glob("*.[ch]")):
    if path.name in ("launcher_return.c", "launcher_return.h"):
        continue
    if re.search(r"LAUNCHER_BOOT_NOTE_SUBTYPE|esp_partition_erase_range\(note", path.read_text(encoding="utf-8")):
        errors.append(f"{path.name} touche la note du launcher lui-meme : une seule fonction, dans launcher_return.c")
# L'interface : le bouton seulement si le boitier annonce le launcher (absent = pas de bouton).
ota_view = (ui / "src/views/OtaView.vue").read_text(encoding="utf-8")
if "const hasLauncher = computed(() => isFlagOn(status.value?.launcher, false));" not in ota_view:
    errors.append("l'interface ne lit pas le launcher dans le statut, ou montre le bouton quand le statut ne dit rien")
if not re.search(r'<template v-if="hasLauncher">[\s\S]*?Revenir au launcher[\s\S]*?</template>', ota_view):
    errors.append("le bouton « Revenir au launcher » s'affiche sans condition")

for f in ("status_led.c", "status_led_target.c", "button_hold.c", "launcher_return.c"):
    if f'"{f}"' not in cmake:
        errors.append(f"{f} n'est pas compile (CMakeLists.txt du composant)")

for e in errors:
    print("FAIL", e)
print("cablage de la LED d'etat :", "en echec" if errors else "ok")
sys.exit(1 if errors else 0)
