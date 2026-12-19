#!/usr/bin/env python3
"""Le banc prouve que enrol_tx_listen_khz rend la porteuse de la session. Il ne prouve pas que la capture
d'enrolement s'en SERT. Ce controle lit web_ui.c et refuse :
  - un h_pfx_capture qui ne retient pas la porteuse d'ecoute (s_pcap_khz = enrol_tx_listen_khz) ;
  - une tache de capture qui n'ecoute pas a cette porteuse (radio_listen_confirmed_on_freq sur s_pcap_khz).
Vu le 2026-12-19 : telecommande a 868,359 MHz trouvee par le calage, capture a 868,425, rien recu.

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


errors = []
ui = (main / "web_ui.c").read_text(encoding="utf-8")

if not re.search(r"s_pcap_khz\s*=\s*enrol_tx_listen_khz\(&s_enrol_tx\);", body(ui, "static esp_err_t h_pfx_capture(")):
    errors.append("h_pfx_capture ne retient pas la porteuse d'ecoute de la session")
task = body(ui, "static void pfx_capture_task(")
if not re.search(r"radio_listen_confirmed_on_freq\(\s*idx\s*,\s*khz\s*,", task) or "s_pcap_khz" not in task:
    errors.append("la tache de capture n'ecoute pas a la porteuse de la session")

for e in errors:
    print("ECHEC :", e)
print("cablage de la capture : ok" if not errors else f"{len(errors)} erreur(s)")
sys.exit(1 if errors else 0)
