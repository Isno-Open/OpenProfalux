#!/usr/bin/env python3
"""Le codec est-il branche, et la graine reste-t-elle secrete ? Lit les sources de firmware/main."""
import json
import re
import sys
from pathlib import Path

FLOW = "create-bubendorff"
main = Path(sys.argv[1])
shutters = (main / "shutters.c").read_text(encoding="utf-8")
errors = []


def body(signature):
    """Corps de la fonction dont la definition commence par `signature`."""
    start = shutters.find(signature)
    end = shutters.find("\n}\n", start)
    if start < 0 or end < 0:
        sys.exit(f"check_wiring : « {signature} » introuvable, controle a mettre a jour")
    return shutters[start:end]


header = (main / "bubendorff.h").read_text(encoding="utf-8")
freq = int(re.search(r"#define BUB_FREQ_KHZ\s+(\d+)", header).group(1))
catalog = json.loads((main / "web/profiles.json").read_text(encoding="utf-8"))
declared = [p["freq_khz"] for p in catalog["profils"] if p["flow"] == FLOW]
if declared != [freq]:
    errors.append(f"porteuse : bubendorff.h dit {freq}, profiles.json dit {declared}")
if "bub_emit_cmd(v, v->virt_counter, bub_tx_cmd_from_button(button))" not in body("static bool emit_virt(volet_t *v"):
    errors.append("emit_virt n'emet pas les ordres Bubendorff")
if "bub_emit_cmd(v, 0, BUB_CMD_UP)" not in body("int shutters_cmd(const char *id"):
    errors.append("la commande prog ne presente pas le boitier au compteur 0")
emit = body("static bool bub_emit_cmd(")
if not 0 <= emit.find("if (!v->virt_seed)") < emit.find("save_cfg()"):
    errors.append("un volet sans graine emettrait des codes faux")
if "VOLET_PROTO_BUBENDORFF" not in body("static void update_io_following(void) {"):
    errors.append("un volet Bubendorff couperait le suivi des telecommandes io")
if not 0 <= emit.find("save_cfg()") < emit.find("bub_tx_emit("):
    errors.append("le compteur doit etre enregistre AVANT l'emission")
if "seed" in body("static cJSON *status_device_json(") or re.search(r"ESP_LOG\w\([^;]*seed", shutters):
    errors.append("la graine sort dans le statut ou dans le journal")
for e in errors:
    print("FAIL", e)
print("branchement : " + ("ECHEC" if errors else "OK"))
sys.exit(1 if errors else 0)
