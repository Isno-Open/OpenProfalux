#!/usr/bin/env python3
"""Le banc prouve la decision (enrol_remote.c). Il ne prouve pas que le firmware s'en SERT. Ce controle lit
web_ui.c et shutters.c et refuse :
  - un enregistrement de volet enrole (h_pfx_save_volet) qui n'appelle pas l'association, une fois le volet cree ;
  - une association qui ne passe pas par shutters_attach_remote (la meme que « Associer a un volet ») ;
  - une capture qui n'ouvre pas la session, ou dont la trame n'entre ni au journal RF ni dans la session ;
  - une session qui ne pose pas son observateur, que la deselection ne ferme pas, ou sans echeance ;
  - une ecoute coupee des l'enregistrement (« Completer le suivi » ne pourrait rien relire) ;
  - une ecoute qui ne transmet pas les trames a l'observateur, ou qui s'eteint malgre lui.
Vu le 2026-12-21 : 4 volets enroles, aucun avec sa telecommande, 16 telecommandes captees.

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
    """Le bloc qui suit la condition (accolades equilibrees), "" si absente."""
    start = src.find(condition)
    return body(src[start:], condition) if start >= 0 else ""


ui = (main / "web_ui.c").read_text(encoding="utf-8")
sh = (main / "shutters.c").read_text(encoding="utf-8")
errors = []

save = body(ui, "static esp_err_t h_pfx_save_volet(")
if not re.search(r"\bfollow_original_remote\(\s*name\s*,\s*&id\s*,\s*o\s*\)", branch(save, "if (rc == 0) {")):
    errors.append("h_pfx_save_volet n'associe pas la telecommande d'origine au volet cree")
follow = body(ui, "static void follow_original_remote(")
if not re.search(r"\ber_decide\(", follow):
    errors.append("follow_original_remote ne lit pas la decision de la session")
if not re.search(r"\bshutters_attach_remote\(\s*name\s*,\s*hex\s*,", branch(follow, "if (f == ER_FOLLOW_ATTACHED) {")):
    errors.append("follow_original_remote n'appelle pas shutters_attach_remote pour la telecommande unique")
if not re.search(r"\beremote_follow_up\(\)", follow) or re.search(r"\beremote_close\(\)", follow):
    errors.append("follow_original_remote ne ferme pas la session, ou coupe l'ecoute avant « Completer le suivi »")
if not re.search(r"\beremote_listen_for\(\s*ER_FOLLOW_UP_MS\s*\)", body(ui, "static void eremote_follow_up(")):
    errors.append("apres l'enregistrement, l'ecoute n'est pas gardee le temps de completer")
if not re.search(r"\beremote_listen_for\(\s*ER_SESSION_MS\s*\)", body(ui, "static void eremote_open(")):
    errors.append("l'ecoute forcee de la session n'a pas d'echeance")
if not re.search(r"\bshutters_observe_air\(\s*NULL\s*\)", body(ui, "static void eremote_release(")):
    errors.append("l'echeance ne rend pas l'ecoute")

if not re.search(r"\beremote_open\(\);", branch(body(ui, "static esp_err_t h_pfx_capture("), "if (!s_pcap_active) {")):
    errors.append("h_pfx_capture n'ouvre pas la session de la telecommande d'origine")
if not re.search(r"\bshutters_observe_air\(\s*eremote_heard\s*\)", body(ui, "static void eremote_open(")):
    errors.append("eremote_open ne pose pas l'observateur de l'ecoute")
task = branch(body(ui, "static void pfx_capture_task("), "if (n >= 64) {")
if not re.search(r"\bshutters_on_rx\(\s*bits\s*,\s*rem\s*,\s*btn\s*,", task):
    errors.append("la trame de la capture n'entre pas au journal RF")
if not re.search(r"\beremote_heard\(\s*rem\s*,\s*btn\s*\)", task):
    errors.append("la trame de la capture ne compte pas pour la session")
if not re.search(r"\beremote_close\(\)", body(ui, "static esp_err_t h_pfx_forget(")):
    errors.append("la deselection ne ferme pas la session")

if not re.search(r"\bif\s*\(\s*observer\s*\)\s*observer\(\s*serial\s*,\s*button\s*\)", body(sh, "static void on_air(")):
    errors.append("l'ecoute ne transmet pas les trames a l'observateur")
if not re.search(r"radio_set_listening\(\s*s_log_frames\s*\|\|\s*s_air_observer\s*!=\s*NULL\s*\)", body(sh, "static void update_listening(void) {")):
    errors.append("l'ecoute s'eteint malgre un observateur pose")

for e in errors:
    print("ECHEC :", e)
print("cablage de la telecommande d'origine : ok" if not errors else f"{len(errors)} erreur(s)")
sys.exit(1 if errors else 0)
