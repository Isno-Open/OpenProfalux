#!/usr/bin/env python3
"""Controle de cablage de l'ecoute continue de la Super (rx_stream).

    python3 check_wiring.py [dossier firmware/main]   (defaut : celui du depot)

Le banc (main/test_main.c) prouve le comportement de rx_stream.c ; il ne voit ni cc1101.c ni
radio.c. Ce controle lit leurs sources, commentaires retires, et exige :
  S1 dans cc1101_rx_listen_bits, branche DMA (S3) : la reception ne s'arme que si l'ecoute ne
     tourne pas deja (s_live), chaque evenement passe par rx_stream_event, et apres l'armement
     ni SIDLE ni rmt_disable : la fenetre suivante continue le meme flux ; seule une perte
     d'evenements (file pleine, peut-etre la fin de reception) re-arme le RMT, testee a chaque tour ;
  S2 radio.c : toute prise du mutex radio passe par radio_take, qui arrete l'ecoute continue,
     sauf celle de rx_task (l'ecoute permanente elle-meme) ;
  S3 cc1101.c : chaque fonction qui pilote la puce commence par cc1101_rx_listen_stop, et un
     changement de gain marque l'ecoute a re-armer.
Rend 1 au premier ecart.
"""
import os
import re
import sys

MAIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "../../main"))
fails = 0


def check(ok, name):
    global fails
    print(("  ok   " if ok else "  FAIL ") + name)
    if not ok:
        fails += 1


def strip_comments(src):
    src = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), src, flags=re.S)
    return re.sub(r"//[^\n]*", "", src)


def body(src, signature):
    i = src.find(signature)
    if i < 0:
        return ""
    j = src.index("{", i)
    depth = 0
    for k in range(j, len(src)):
        depth += {"{": 1, "}": -1}.get(src[k], 0)
        if depth == 0:
            return src[j:k + 1]
    return ""


def branch(text, opener):
    i = text.find(opener)
    if i < 0:
        return ""
    m = re.search(r"^\s*#\s*(elif|else|endif)\b", text[i + len(opener):], flags=re.M)
    return text[i + len(opener): i + len(opener) + m.start()] if m else ""


cc = strip_comments(open(os.path.join(MAIN, "cc1101.c"), encoding="utf-8").read())
radio = strip_comments(open(os.path.join(MAIN, "radio.c"), encoding="utf-8").read())
print("Cablage de l'ecoute continue (cc1101.c, radio.c)")

# S1
dma = branch(body(cc, "int cc1101_rx_listen_bits("), "#if SOC_RMT_SUPPORT_DMA")
check(re.search(r"if\s*\(\s*!s_live\s*\|\|\s*s_live_stale\s*\)", dma) is not None,
      "S1a l'ecoute ne s'arme que si elle ne tourne pas deja")
loop = dma[dma.find("while (esp_timer_get_time() < t_end)"):] if "while (esp_timer_get_time() < t_end)" in dma else ""
check("rx_stream_event(" in loop, "S1b chaque evenement passe par rx_stream_event")
after = loop[loop.find("rx_diag_window("):] if "rx_diag_window(" in loop else loop
# Le bloc de recuperation des pertes (S1d) est le seul endroit ou la boucle re-arme le RMT.
drop_at = loop.find("if (s_capq_drops != s_drops_seen)")
drop = body(loop[drop_at:], "if (s_capq_drops != s_drops_seen)") if drop_at >= 0 else ""
rest = loop.replace(drop, "", 1) if drop else loop
check(loop != "" and "strobe(CC_SIDLE)" not in after and "rmt_disable(" not in rest,
      "S1c ni SIDLE ni rmt_disable une fois l'ecoute armee (hors pertes) : la fenetre suivante continue")
wait_at = loop.find("xQueueReceive(")
check(drop != "" and 0 <= drop_at < wait_at and "rx_stream_reset(" in drop and "rmt_receive(" in drop,
      "S1d une perte d'evenements re-arme le RMT, testee a chaque tour avant l'attente (fin de reception perdue)")

# S2
take = body(radio, "static void radio_take(void)")
check("cc1101_rx_listen_stop()" in take, "S2a radio_take arrete l'ecoute continue")
task = body(radio, "static void rx_task(void *arg)")
direct = radio.count("xSemaphoreTake(s_mtx") - take.count("xSemaphoreTake(s_mtx") - task.count("xSemaphoreTake(s_mtx")
check(direct == 0, f"S2b hors rx_task, le mutex radio ne se prend que par radio_take ({direct} prise(s) directe(s))")

# S3
DRIVERS = ["int cc1101_select(", "int cc1101_set_freq_khz(", "int cc1101_tx_selftest(", "int cc1101_tx_ook_frame(",
           "int cc1101_tx_raw_bits(", "int cc1101_tx_ook_pulses(", "int cc1101_tx_and_capture_bits(",
           "int cc1101_rx_probe(", "int cc1101_rx_capture_pulses(", "int cc1101_rssi_scan(",
           "void cc1101_apply_config_ook(", "void cc1101_strobe_cmd("]
for sig in DRIVERS:
    b = body(cc, sig)
    first = b[1:].strip().split(";")[0] if b else ""
    check(first.startswith("cc1101_rx_listen_stop()"), f"S3 {sig.split('(')[0].split()[-1]} commence par cc1101_rx_listen_stop")
gain = body(cc, "void cc1101_set_rx_gain(")
check("s_live_stale = true" in gain, "S3 un changement de gain marque l'ecoute a re-armer")

print("ECHEC : %d controle(s)" % fails if fails else "OK")
sys.exit(1 if fails else 0)
