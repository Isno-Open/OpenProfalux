#!/usr/bin/env python3
"""Le banc prouve la decision (enrol_remote.c). Il ne prouve pas que le firmware s'en SERT. Ce controle lit
web_ui.c et shutters.c et refuse :
  - un enregistrement de volet enrole (h_pfx_save_volet) qui n'appelle pas l'association, une fois le volet cree ;
  - une association qui ne passe pas par shutters_attach_remote (la meme que « Associer a un volet ») ;
  - une capture qui n'ouvre pas la session, ou qui ne dit pas quelle telecommande est captee ;
  - une trame de capture (porteuse de session) comptee comme entendue par le suivi ;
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
if not re.search(r"char name\[SH_ID_LEN\];\s*strlcpy\(name,", save):
    errors.append("l'association ne vise pas l'identifiant tel que le volet le garde (SH_ID_LEN)")
follow = body(ui, "static void follow_original_remote(")
if not re.search(r"\ber_decide\(\s*&t\s*,\s*eremote_now_ms\(\)\s*,", follow):
    errors.append("follow_original_remote ne lit pas la decision de la session, a l'heure")
if not re.search(r"\bshutters_attach_remote\(\s*device\s*,\s*hex\s*,", branch(follow, "if (f == ER_FOLLOW_ATTACHED) {")):
    errors.append("follow_original_remote n'appelle pas shutters_attach_remote pour la telecommande captee")
if not re.search(r"\beremote_follow_up\(\)", follow) or re.search(r"\beremote_close\(\)", follow):
    errors.append("follow_original_remote ne ferme pas la session, ou coupe l'ecoute avant « Completer le suivi »")
if not re.search(r'"listen_s",\s*listen_s', follow):
    errors.append("la reponse ne dit pas combien de temps l'ecoute de complement reste allumee")
if not re.search(r"\beremote_listen_for_locked\(\s*ER_FOLLOW_UP_MS\s*\)", body(ui, "static int eremote_follow_up(")):
    errors.append("apres l'enregistrement, l'ecoute n'est pas gardee le temps de completer")
if not re.search(r"\beremote_listen_for_locked\(\s*ER_SESSION_MS\s*\)", body(ui, "static void eremote_open(")):
    errors.append("l'ecoute forcee de la session n'a pas d'echeance")
listen = body(ui, "static bool eremote_listen_for_locked(")
ok_branch = branch(listen, "== ESP_OK) {")
if "shutters_observe_air(eremote_heard)" not in ok_branch or listen.count("shutters_observe_air(eremote_heard)") != 1:
    errors.append("l'observateur se pose sans echeance armee")
deadline = body(ui, "static void eremote_deadline(")
if not re.search(r"eremote_now_ms\(\)\s*>=\s*s_eremote_until_ms", deadline) or "eremote_take()" not in deadline:
    errors.append("l'echeance ne relit pas, sous le verrou, une echeance repoussee entre-temps")
if not re.search(r"\bshutters_observe_air\(\s*NULL\s*\)", body(ui, "static void eremote_release_locked(")):
    errors.append("l'echeance ne rend pas l'ecoute")

if not re.search(r"\beremote_open\(\);", branch(body(ui, "static esp_err_t h_pfx_capture("), "if (!s_pcap_active) {")):
    errors.append("h_pfx_capture n'ouvre pas la session de la telecommande d'origine")
task = branch(body(ui, "static void pfx_capture_task("), "if (n >= 64) {")
if not re.search(r"\beremote_captured\(\s*rem\s*\)", task):
    errors.append("la session ne sait pas quelle telecommande a ete captee")
if re.search(r"\beremote_heard\(|\bshutters_on_rx\(", task):
    errors.append("la trame de la capture (porteuse de session) compte comme entendue par le suivi")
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
