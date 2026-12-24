#!/usr/bin/env python3
"""Les valeurs qu'un ecran demande (entities.c) ne valent que si le firmware note ce qui arrive. Ce controle lit le
code et refuse :
  - un ordre de volet envoye (shutters_cmd_synced) qui n'est pas retenu, ou qui l'est meme en cas d'echec ;
  - une trame recue, ou un volet bouge par sa telecommande, qui n'est plus retenu, ou qui l'est sous le LOCK ;
  - une bande de reception ou d'emission qui n'est plus retenue (radio.c) ;
  - un niveau qui ne serait plus releve pendant l'ecoute, ou plus publie avant la fin de la fenetre, ou releve alors
    que personne ne le demande (cc1101.c) ;
  - une memoire d'activite qui toucherait la radio (box_state.c).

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


def code(src: str) -> str:
    """Le source sans ses commentaires, et ses chaines et caracteres vides ("", '') : un appel mis en
    commentaire ne compte pas, et une accolade dans une chaine JSON ne fausse pas body()."""
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if src.startswith("//", i):
            i = src.find("\n", i)
            i = n if i < 0 else i
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            i = n if j < 0 else j + 2
            out.append(" ")
        elif c in "\"'":
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if src[j] == "\\" else 1
            out.append(c + c)
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


errors = []
shutters = code((main / "shutters.c").read_text(encoding="utf-8"))
state = code((main / "box_state.c").read_text(encoding="utf-8"))
click = code((main / "click.c").read_text(encoding="utf-8"))
cc = code((main / "cc1101.c").read_text(encoding="utf-8"))
radio = code((main / "radio.c").read_text(encoding="utf-8"))

# 1. Chaque ordre envoye est note pour l'ecran, apres l'emission et seulement si elle a reussi
synced = body(shutters, "int shutters_cmd_synced(")
send = synced.find("shutters_cmd(id, cmd, value)")
note = re.search(r"if \(rc == 0\) box_note_command\(id, cmd, value\);", synced)
if send < 0:
    errors.append("shutters_cmd_synced n'emet plus par shutters_cmd : controle a revoir")
elif not note:
    errors.append("shutters_cmd_synced ne note pas l'ordre reussi pour l'ecran (box_note_command sous rc == 0)")
elif note.start() < send:
    errors.append("l'ordre est note pour l'ecran avant d'etre envoye")

# 2. La memoire d'activite
read = body(state, "void box_state(box_state_t *s)")
for call in ("wifi_bridge_is_connected()", "wifi_bridge_in_fallback()", "wifi_bridge_ap_active()", "read_ip(", "wifi_bridge_hostname()", "if (s->has_cmd) read_motion(s);"):
    if call not in read:
        errors.append("box_state ne lit plus " + call)
if "shutters_motion(s->cmd_name," not in body(state, "static void read_motion("):
    errors.append("read_motion ne lit plus la position du volet de l'ordre (shutters_motion)")
noted = body(state, "void box_note_command(")
if "box_action_from_cmd(" not in noted:
    errors.append("box_note_command ne traduit plus l'ordre par box_action_from_cmd (teste)")
if "note_shutter(id, a, value, radio_last_tx_radio(), BOX_ORIGIN_TX)" not in noted:
    errors.append("box_note_command ne retient plus la radio et l'origine de l'emission")
if "note_shutter(id, action, 0, radio_last_rx_radio(), BOX_ORIGIN_RX)" not in body(state, "void box_note_remote("):
    errors.append("box_note_remote ne retient plus la radio et l'origine de la reception")
if "s_box.shutter.origin = origin;" not in body(state, "static void note_shutter("):
    errors.append("note_shutter ne retient plus l'origine du mouvement (emission ou reception)")
if "s_box.frame = *f;" not in body(state, "void box_note_frame("):
    errors.append("box_note_frame ne garde plus la trame")
for f in sorted(set(re.findall(r"\b((?:cc1101|radio)_\w+)\s*\(", state)) - {"radio_last_tx_radio", "radio_last_rx_radio"}):
    errors.append("box_state.c appelle %s : retenir l'activite ne doit pas toucher la radio" % f)
# Le niveau : releve a la demande d'un ecran, coupe quand la carte change
allowed = {"cc1101_rx_level", "cc1101_rx_level_enable", "cc1101_radio_count", "cc1101_radio_info"}
for f in sorted(set(re.findall(r"\b(cc1101_\w+)\s*\(", click)) - allowed):
    errors.append("click.c appelle %s : une Click ne doit pas toucher la radio (bus, registre, selection)" % f)
if "cc1101_rx_level_enable(true);" not in body(click, "static void read_radios("):
    errors.append("read_radios ne demande plus le releve du niveau (cc1101_rx_level_enable)")
if "cc1101_rx_level_enable(false);" not in body(click, "void click_apply("):
    errors.append("click_apply ne coupe plus le releve du niveau quand la carte change")

# Les valeurs des entites : lues, puis donnees a la Click
for call in ("entities_value(&state, entity, out)", ".value = value,", "box_state(&state.box);", "read_radios(&state, now);"):
    if call not in click:
        errors.append("click.c n'appelle plus " + call)

# 3. Le niveau est releve PENDANT l'ecoute, par qui tient deja le bus, a une place qui ne retarde
# jamais le traitement d'un evenement ni le rearmement de la capture (relecture de la PR #201), et
# publie avant le SIDLE.
listen = body(cc, "int cc1101_rx_listen_bits(")
IDLE_READ = "if (!got) { level_track(&peak); continue; }"
END_READ = "level_track(&peak); level_publish(peak);"
# Trois boucles d'attente : l'ecoute continue de la Super (DMA, #197), le S3 sans DMA, l'ESP32
if listen.count(IDLE_READ) < 3:
    errors.append("cc1101_rx_listen_bits ne releve plus le niveau, seulement quand rien n'est recu, dans ses trois boucles (DMA, S3, ESP32)")
if listen.count("level_track(&peak)") != listen.count(IDLE_READ) + listen.count(END_READ):
    errors.append("cc1101_rx_listen_bits lit le niveau ailleurs que sans evenement ou en fin de fenetre : "
                  "la lecture SPI retarderait le traitement ou le rearmement")
if "if (s_live) { level_track(&peak); level_publish(peak); }" not in listen:
    errors.append("l'ecoute continue (DMA) ne publie plus le niveau de sa fenetre, puce encore en RX (level_publish)")
last_pub = listen.rfind("level_publish(peak);")
last_idle = listen.rfind("strobe(CC_SIDLE);")
if listen.count(END_READ) < 2:
    errors.append("cc1101_rx_listen_bits ne publie plus le niveau de la fenetre sur tous ses chemins (level_publish)")
elif last_idle < last_pub:
    errors.append("le niveau est publie apres la sortie de RX (SIDLE) : il ne mesurerait plus la fenetre")
# L'ecoute de toutes les radios (Super, #200) : une lecture par tour, APRES les vidanges et les
# rearmements du tour, et la publication de chaque radio en fin de fenetre.
frame = body(cc, "int cc1101_rx_listen_frame(")
tall = frame.find("level_track_all(peaks);")
if tall < 0 or frame.count("level_track_all(") != 1:
    errors.append("l'ecoute de toutes les radios ne releve plus le niveau une fois par tour (level_track_all)")
elif tall < max(frame.rfind("rx_stream_decode("), frame.rfind("sec_rearm("), frame.rfind("rmt_receive(")):
    errors.append("l'ecoute de toutes les radios lit le niveau avant d'avoir traite ses evenements et rearme ses captures")
if "if (s_live) for (int k = 0; k < CC1101_COUNT; k++) level_publish_radio(k, peaks[k]);" not in frame:
    errors.append("l'ecoute de toutes les radios ne publie plus le niveau de chaque radio en fin de fenetre")
if "if (!s_level_on) return;" not in body(cc, "static void level_track_all("):
    errors.append("level_track_all lit le RSSI meme sans ecran (s_level_on)")
if "if (!s_level_on) return;" not in body(cc, "static void level_track("):
    errors.append("level_track lit le RSSI meme sans ecran (s_level_on)")
for fn in ("cc1101_tx_raw_bits(", "cc1101_tx_ook_pulses(", "cc1101_tx_ook_frame("):
    if "level_track(" in body(cc, "int " + fn):
        errors.append("le niveau est releve pendant une emission (%s)" % fn.rstrip("("))

# 4. La trame recue est notee, hors du LOCK ; la radio retient ses bandes
onrx = body(shutters, "void shutters_on_rx(")
fd, unl, nf = onrx.find("describe_frame("), onrx.rfind("UNLOCK();"), onrx.find("box_note_frame(&df);")
if fd < 0 or nf < 0:
    errors.append("shutters_on_rx ne note plus la trame recue pour l'ecran (describe_frame, box_note_frame)")
elif nf < unl:
    errors.append("shutters_on_rx note la trame pour l'ecran sous le LOCK")
# Une telecommande associee qui fait bouger un volet : l'ecran passe sur CE volet, hors du LOCK
track = body(shutters, "static void track_shutter_position(")
for d, a in (("+1", "BOX_ACTION_OPEN"), ("-1", "BOX_ACTION_CLOSE")):
    if not re.search(r"track_move\(v, %s\); zone_follow\(v, %s\); note_moved\(moved, v, %s\);" % (re.escape(d), re.escape(d), a), track):
        errors.append("track_shutter_position ne retient plus le volet que l'appui met en mouvement (%s)" % a)
if "if (moved->id[0]) return;" not in body(shutters, "static void note_moved("):
    errors.append("note_moved ne garde plus le PREMIER volet mis en mouvement (regle d'une telecommande generale)")
# Une trame d'un autre protocole (Somfy RTS, CAME : radio 433) est notee aussi, hors du LOCK, avec le
# protocole de son decodeur ; et le volet qu'elle met en mouvement prend l'ecran
onp = body(shutters, "void shutters_on_rx_proto(")
pfd, punl, pnf = onp.find("describe_frame(shex, button, rssi, PROTO_OF[decoder], &df);"), onp.rfind("UNLOCK();"), onp.find("box_note_frame(&df);")
if pfd < 0 or pnf < 0:
    errors.append("shutters_on_rx_proto ne note plus la trame 433 pour l'ecran (describe_frame avec PROTO_OF[decoder], box_note_frame)")
elif pnf < punl or pfd > punl:
    errors.append("shutters_on_rx_proto note la trame pour l'ecran sous le LOCK, ou la decrit hors du LOCK")
pnr = onp.find("if (moved.id[0]) box_note_remote(moved.id, moved.action);")
if pnr < 0 or "&moved);" not in onp:
    errors.append("shutters_on_rx_proto ne montre plus le volet que la telecommande 433 met en mouvement")
elif pnr < punl:
    errors.append("shutters_on_rx_proto montre le volet bouge sous le LOCK")
nr = onrx.find("if (moved.id[0]) box_note_remote(moved.id, moved.action);")
if "track_shutter_position(shex, button, 0, 0, 0, &moved);" not in onrx or nr < 0:
    errors.append("shutters_on_rx ne montre plus a l'ecran le volet bouge par sa telecommande (box_note_remote)")
elif nr < unl:
    errors.append("shutters_on_rx montre le volet bouge sous le LOCK")
if "strlcpy(f->name, v->id, sizeof f->name);" not in body(shutters, "static void describe_frame("):
    errors.append("describe_frame ne donne plus le nom du volet de la telecommande")
if "radio_last_rx_radio()" not in body(shutters, "static void describe_frame("):
    errors.append("describe_frame ne dit plus quelle radio a recu la trame (radio_last_rx_radio)")
if "s_rx_radio = radio;" not in body(radio, "static void rx_task("):   # la radio qui a recu la trame (ecoute de toutes les radios)
    errors.append("rx_task ne retient plus la radio de la trame recue (s_rx_radio)")
for fn in ("void radio_tx(", "void radio_tx_device(", "int radio_tx_ook_pulses("):
    if "s_tx_radio =" not in body(radio, fn):
        errors.append("%s ne retient plus la radio de l'emission (s_tx_radio)" % fn.split()[1].rstrip("("))

# 5. L'ecoute reprend apres un ordre (sinon un trou de toute la course du volet, vu sur la Super le 2026-12-21), sauf
# STOP chronometre en attente.
cmd_body = body(shutters, "int shutters_cmd(")
rl = cmd_body.find("resume_listen_after_cmd();")
if rl < 0 or rl > cmd_body.rfind("UNLOCK();") or rl < cmd_body.rfind("start_move("):
    errors.append("shutters_cmd ne reprend plus l'ecoute une fois ses rafales parties (resume_listen_after_cmd)")
tsp = body(shutters, "static bool timed_stop_pending(")
if "w->own_move && w->dir && w->target > 0 && w->target < 100" not in tsp:
    errors.append("la pause de l'ecoute n'est plus reservee aux STOP chronometres (position intermediaire)")
if "if (!timed_stop_pending()) radio_pause_rx(false);" not in body(shutters, "static void resume_listen_after_cmd("):
    errors.append("resume_listen_after_cmd ne rend plus l'ecoute")
# La vue du volet part de la position SUIVIE par le boitier : le meme champ que /api/status
mot = body(shutters, "int shutters_motion(")
if "(int)(v->position + 0.5f)" not in mot or not re.search(r'cJSON_AddNumberToObject\(o, "", \(int\)\(v->position \+ 0\.5f\)\)', shutters):
    errors.append("la vue du volet ne lit plus la position suivie (v->position) que publie /api/status")

if errors:
    print("Memoire de l'activite : %d defaut(s)" % len(errors))
    for e in errors:
        print("  - " + e)
    sys.exit(1)
print("Memoire de l'activite : ok")
