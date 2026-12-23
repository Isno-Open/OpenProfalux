#!/usr/bin/env python3
"""Controle de cablage de la trame isolee d'une telecommande connue (issue #195).

    python3 check_wiring.py [dossier firmware/main]   (defaut : celui du depot)

Le banc (main/test_main.c) prouve la decision de rx_accept ; il ne voit ni radio.c ni shutters.c.
Ce controle lit leurs sources, commentaires retires, et exige :
  W1 rx_task decide les trames KeeLoq par rx_accept, la paire directe ne servant qu'aux autres protocoles ;
  W2 rx_task livre les deux verdicts : RXA_CONFIRMED (la trame lue) et RXA_LONE (la trame en
     attente, avec son RSSI), et retient pour chacun la radio qui l'a recue (s_rx_radio, ecran) ;
  W3 rx_task demande au rappel s_known si la telecommande de la trame est connue (serial, bits
     32..59) et passe sa reponse a rx_accept ;
  W4 radio_set_known_serial range le rappel dans s_known ;
  W5 shutters_init enregistre known_remote_serial avant radio_start ;
  W6 known_remote_serial exige une telecommande enregistree et non ignoree ;
  W7 radio_take compte chaque prise de la radio (s_take_gen) et rx_task, a chaque changement,
     abandonne les trames en attente de toutes ses radios (rx_lone_drop_held) avant rx_accept.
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


def branch_after(text, opener):
    """Corps du bloc qui suit `opener` (une condition), accolades comprises."""
    i = text.find(opener)
    return body(text[i:], opener) if i >= 0 else ""


radio = strip_comments(open(os.path.join(MAIN, "radio.c"), encoding="utf-8").read())
shutters = strip_comments(open(os.path.join(MAIN, "shutters.c"), encoding="utf-8").read())
print("Cablage de la trame isolee (radio.c, shutters.c)")

# W1
task = body(radio, "static void rx_task(void *arg)")
check(task.count("rx_accept(") == 1 and "rx_confirm_push(" not in task
      and re.search(r"\(\s*frame\s*&&\s*!\s*keeloq\s*\)\s*\?\s*&s_conf\[radio\]\[dec\]", task) is not None,
      "W1 rx_task decide KeeLoq par rx_accept ; la paire directe ne sert qu'aux autres protocoles")

# W2
confirmed = branch_after(task, "if (verdict & RXA_CONFIRMED)")
lone = branch_after(task, "for (bool more = verdict & RXA_LONE; more; more = rx_lone_next(&lone[r], lone_bits, &lone_rssi))")
call = re.search(r"unsigned\s+verdict\s*=\s*rx_accept\(([^;]*)\);", task)
args = [a.strip() for a in call.group(1).split(",")] if call else []
check("deliver(bits, rssi)" in confirmed, "W2 RXA_CONFIRMED livre la trame lue")
check(len(args) == 9 and "deliver(" + args[7] + ", " + args[8].lstrip("&") + ")" in lone,
      "W2 RXA_LONE livre la trame en attente et son RSSI, rendus par rx_accept")
check(re.search(r"\bs_rx_radio\s*=\s*r\s*;", confirmed) is not None and re.search(r"\bs_rx_radio\s*=\s*r\s*;", lone) is not None,
      "W2 les deux verdicts retiennent la radio de la trame (s_rx_radio)")
check(re.search(r"else\s+if\s*\(\s*verdict", task) is None and 0 <= task.find("for (bool more = verdict & RXA_LONE; more; more = rx_lone_next(&lone[r], lone_bits, &lone_rssi))") < task.find("if (verdict & RXA_CONFIRMED)"),
      "W2 les deux verdicts, ensemble possibles, sont livres tous deux : la trame isolee d'abord")

# W3
known = re.search(r"bool\s+known\s*=\s*([^;]*);", task)
check(known is not None and "s_known" in task and re.search(r"\(\s*lsb\(bits,\s*32,\s*28\)\s*\)", known.group(1)) is not None
      and len(args) == 9 and args[5] == "mine && known",
      "W3 la reponse du rappel s_known (serial de la trame) est passee a rx_accept")

# W4
setter = body(radio, "void radio_set_known_serial(radio_known_serial_fn_t fn)")
check(re.search(r"s_known\s*=\s*fn\s*;", setter) is not None, "W4 radio_set_known_serial range le rappel")

# W5
init = body(shutters, "void shutters_init(void)")
reg = init.find("radio_set_known_serial(known_remote_serial);")
start = init.find("radio_start(")
check(0 <= reg < start, "W5 shutters_init enregistre known_remote_serial avant radio_start")

# W6
kr = body(shutters, "static bool known_remote_serial(uint32_t serial)")
check(re.search(r"!\s*ignored\(shex\)\s*&&\s*shutters_heard_serial_used\(serial\)", kr) is not None,
      "W6 known_remote_serial : telecommande enregistree et non ignoree")

# W7
take = body(radio, "static void radio_take(void)")
drop = re.search(r"if\s*\(\s*s_take_gen\s*!=\s*seen_gen\s*\)\s*\{\s*seen_gen\s*=\s*s_take_gen\s*;\s*"
                 r"for\s*\(\s*int\s+r\s*=\s*0\s*;\s*r\s*<\s*CC1101_COUNT\s*;\s*r\+\+\s*\)\s*rx_lone_drop_held\(&lone\[r\]\)\s*;", task)
check(re.search(r"s_take_gen\s*\+\+", take) is not None and drop is not None
      and drop.start() < task.find("rx_accept(") and "seen_gen = s_take_gen;" in task[:drop.start()],
      "W7 une prise de la radio abandonne les trames en attente, avant rx_accept")

# W8
check(re.search(r"s_rx_press_us\s*=\s*lone\[r\]\.lone_us\s*;", lone) is not None
      and re.search(r"s_rx_press_us\s*=\s*lone\[r\]\.confirmed_us\s*;", confirmed) is not None
      and re.search(r"s_rx_press_us\s*=\s*c->first_us\s*;", task) is not None,
      "W8 chaque livraison dit le moment de l'appui")
track = body(shutters, "static void track_shutter_position(")
gate = track.find("rx_press_newer(&v->press_us, radio_last_rx_press_us())")
check(0 <= gate < min(track.find("zone_follow(v, 0)"), track.find("track_move(v, +1)"), track.find("track_move(v, -1)")),
      "W8 le suivi ecarte un appui plus ancien que le dernier applique")
follow = body(shutters, "static void zone_follow(volet_t *z, int dir) {")
check(0 <= follow.find("rx_press_newer(&m->press_us, z->press_us)") < follow.find("freeze(m)"), "W8 les suiveurs d'une zone aussi")
check("v->press_us = esp_timer_get_time();" in body(shutters, "static bool start_move(")
      and "v->press_us = esp_timer_get_time();" in body(shutters, "static bool do_stop("), "W8 un ordre de la carte date le suivi")

sys.exit(1 if fails else 0)
