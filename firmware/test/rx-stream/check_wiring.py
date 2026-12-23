#!/usr/bin/env python3
"""Controle de cablage de l'ecoute continue de la Super (rx_stream).

    python3 check_wiring.py [dossier firmware/main]   (defaut : celui du depot)

Le banc (main/test_main.c) prouve le comportement de rx_stream.c ; il ne voit ni cc1101.c ni
radio.c. Ce controle lit leurs sources, commentaires retires, et exige :
  S1 dans cc1101_rx_listen_bits, branche DMA (S3) : la reception ne s'arme que si l'ecoute ne
     tourne pas deja (s_live), chaque evenement passe par rx_stream_event, et apres l'armement
     ni SIDLE ni rmt_disable : la fenetre suivante continue le meme flux ; seule une perte
     d'evenements (file pleine, peut-etre la fin de reception) re-arme le RMT, testee a chaque tour ;
  S1e l'armement de la puce arrete d'abord l'ecoute, et met GDO0 en entree apres ses ecritures ;
  S2 radio.c : toute prise du mutex radio passe par radio_take, qui arrete l'ecoute continue,
     sauf celle de rx_task (l'ecoute permanente elle-meme) ;
  S2c une seule profondeur de file (RX_EVENT_QUEUE_DEPTH) pour la file et pour rx_stream_reset ;
  S3 cc1101.h : toute fonction publique dont le corps touche la puce commence par
     cc1101_rx_listen_stop, hors deux lectures d'etat et le cycle de vie de l'ecoute (declares
     ci-dessous) ; un changement de gain marque l'ecoute a re-armer.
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
check(re.search(r"if\s*\(\s*!s_live\s*\|\|\s*s_live_all\s*\|\|\s*s_live_stale\s*\)", dma) is not None,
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

# S1e : l'armement de la puce arrete d'abord l'ecoute, et ne met GDO0 en entree qu'apres sa
# derniere ecriture de registre (chaque ecriture peut arreter l'ecoute, qui remet GDO0 en sortie).
arm = body(cc, "static void listen_arm_chip(void)")
first = arm[1:].strip().split(";")[0] if arm else ""
gdo_in = arm.rfind("gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT)")
check(first.startswith("cc1101_rx_listen_stop()") and gdo_in > arm.rfind("cc1101_write_reg("),
      "S1e l'armement arrete d'abord l'ecoute, et met GDO0 en entree apres sa derniere ecriture")

# S2
take = body(radio, "static void radio_take(void)")
check("cc1101_rx_listen_stop()" in take, "S2a radio_take arrete l'ecoute continue")
task = body(radio, "static void rx_task(void *arg)")
# trace_radio_lock : la seule autre prise. Elle arrete aussi l'ecoute, mais n'emet rien (s_take_gen inchange).
trace = body(radio, "static void trace_radio_lock(void)")
direct = radio.count("xSemaphoreTake(s_mtx") - sum(b.count("xSemaphoreTake(s_mtx") for b in (take, task, trace))
check(direct == 0 and "cc1101_rx_listen_stop()" in trace and "s_take_gen" not in trace,
      f"S2b hors rx_task, le mutex radio ne se prend que par radio_take, ou trace_radio_lock ({direct} prise(s) directe(s))")

# S2c : une seule profondeur de file, pour la file et pour la zone sure de l'anneau.
depths = re.findall(r"xQueueCreate\(\s*([^,]+?)\s*,", cc)
check(len(depths) >= 1 and all(d == "RX_EVENT_QUEUE_DEPTH" for d in depths),
      f"S2c toutes les files d'evenements sont creees avec RX_EVENT_QUEUE_DEPTH (lu : {depths})")
resets = re.findall(r"rx_stream_reset\(([^;]*)\);", cc)
check(len(resets) > 0 and all(r.split(",")[-1].strip() == "RX_EVENT_QUEUE_DEPTH" for r in resets),
      f"S2c chaque rx_stream_reset recoit RX_EVENT_QUEUE_DEPTH ({len(resets)} appel(s))")

# S3 : regle inverse, sur TOUTES les fonctions publiques de cc1101.h. Une fonction dont le corps
# touche la puce (SPI, strobe, broches, RMT, tache) commence par cc1101_rx_listen_stop, sauf :
#  - READS : lectures de registres d'etat qui ne changent rien a la puce, permises pendant l'ecoute
#    (l'ecoute elle-meme et son diagnostic les utilisent) ;
#  - LIFECYCLE : l'initialisation (avant toute ecoute), l'ecoute et son arret.
READS = {"cc1101_read_reg", "cc1101_get_rssi", "cc1101_get_rssi_radio"}
LIFECYCLE = {"cc1101_init", "cc1101_rx_listen_bits", "cc1101_rx_listen_frame", "cc1101_rx_listen_stop"}
CHIP = ("spi_xfer(", "strobe(", "write_raw(", "cs_low(", "cc1101_write_reg(", "cc1101_read_reg(",
        "gpio_set_level(", "gpio_set_direction(", "rmt_", "xTaskCreate(", "cc1101_capture_init(",
        "cc1101_configure_active_chip(", "cc1101_tx_")
hdr = strip_comments(open(os.path.join(MAIN, "cc1101.h"), encoding="utf-8").read())
public = sorted(set(re.findall(r"^\s*[a-z_0-9]+\s+\**(cc1101_[a-z_0-9]+)\s*\(", hdr, flags=re.M)))
check(len(public) > 20, f"S3 fonctions publiques lues dans cc1101.h ({len(public)})")
touching = 0
for name in public:
    m = re.search(rf"^[a-z_0-9]+\s+\**{name}\s*\([^)]*\)\s*\{{", cc, flags=re.M)
    if not m:
        continue
    b = body(cc[m.start():], name + "(")
    if name in READS or name in LIFECYCLE or not any(k in b for k in CHIP):
        continue
    touching += 1
    first = b[1:].strip().split(";")[0]
    check(first.startswith("cc1101_rx_listen_stop()"), f"S3 {name} touche la puce et commence par cc1101_rx_listen_stop")
check(touching >= 10, f"S3 fonctions qui touchent la puce reperees ({touching})")
gain = body(cc, "void cc1101_set_rx_gain(")
check("s_live_stale = true" in gain, "S3 un changement de gain marque l'ecoute a re-armer")

# S5 : plusieurs radios. Une operation sur N'IMPORTE QUELLE radio arrete l'ecoute des DEUX (bus SPI
# commun) : l'arret passe chaque radio secondaire en IDLE et arrete son canal ; l'armement ne pose
# s_live qu'une fois toutes les radios armees (sinon une ecriture de registre de la 2e radio, qui
# arrete l'ecoute, defairait la 1re).
stop = body(cc, "void cc1101_rx_listen_stop(void)")
loop_at = stop.find("for (int r = 1; r < CC1101_COUNT; r++)")
sec = body(stop[loop_at:], "for (int r = 1; r < CC1101_COUNT; r++)") if loop_at >= 0 else ""
check("if (s_live_all)" in stop and "rmt_disable(s_lcap[r])" in sec and "strobe(CC_SIDLE)" in sec and "listen_tune_restore(r)" in sec,
      "S5a l'arret de l'ecoute passe CHAQUE radio en IDLE, rend son reglage et arrete son canal")
arm = body(cc, "static int listen_arm_all(void)")
check(arm.rfind("listen_arm_chip()") >= 0 and arm.find("s_live = true") > arm.rfind("listen_arm_chip()")
      and arm.find("s_live = true") > arm.rfind("sec_receive("),
      "S5b l'ecoute de toutes les radios ne se dit armee qu'apres la derniere radio")
# S1f : l'ecoute de toutes les radios lit les deux files, chacune avec les decodeurs de sa radio.
frame = body(cc, "int cc1101_rx_listen_frame(")
check(re.search(r"if\s*\(\s*!s_live\s*\|\|\s*!s_live_all\s*\|\|\s*s_live_stale\s*\)", frame) is not None
      and "&s_listen_decs[0]" in frame
      # L'appel du decodage de la file secondaire lui-meme : le reliquat porte aussi &s_listen_decs[k],
      # un simple « present dans la fonction » ne verrait pas un flux 433 decode par les decodeurs 868.
      and re.search(r"rx_stream_decode\(\s*&s_lrs\[k\],\s*s_lring\[k\],\s*s_work,\s*sev\.is_last,\s*&s_listen_decs\[k\],", frame) is not None,
      "S1f l'ecoute de toutes les radios decode chaque file avec les decodeurs de SA radio")
check("rx_stream_decode_pending(&s_lrs[k]" in frame, "S1g l'ecoute decode le reliquat d'une trame rendue sans attendre (radio secondaire)")
# S7 : une telecommande 433 associee a un volet le suit, par la fonction de suivi commune, sous le LOCK.
sh = strip_comments(open(os.path.join(MAIN, "shutters.c"), encoding="utf-8").read())
onp = body(sh, "void shutters_on_rx_proto(")
# Le dernier argument (&moved) recoit le volet mis en mouvement, pour l'ecran du mikroBUS (#201).
tr, unl = onp.find("track_shutter_position(shex, button, SOMFY_RTS_CMD_UP, SOMFY_RTS_CMD_DOWN, SOMFY_RTS_CMD_MY, &moved);"), onp.rfind("UNLOCK();")
check(tr >= 0 and tr < unl and "track_shutter_position(shex, button, 0, 0, 0, &moved);" in onp,
      "S7 une trame 433 confirmee suit la position du volet associe (track_shutter_position, sous le LOCK)")
# S6 : #39 par radio et par protocole, dans radio.c.
task = body(radio, "static void rx_task(void *arg)")
check("cc1101_rx_listen_frame(" in task and re.search(r"rx_confirm_push_window\(\s*c\s*,", task) is not None
      and "&s_conf[radio][dec]" in task and "d->cmp_bits, d->frame_bits" in task
      and "d->fixed_code ? RXC_WINDOW_US : RXC_WINDOW_MAX_US" in task,
      "S6 l'ecoute permanente confirme par radio ET par protocole (#39 sur chaque radio), code fixe en fenetre courte")

print("ECHEC : %d controle(s)" % fails if fails else "OK")
sys.exit(1 if fails else 0)
