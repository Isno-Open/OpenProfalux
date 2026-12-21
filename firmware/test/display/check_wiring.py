#!/usr/bin/env python3
"""Le banc (main/test_main.c) prouve que display_view.c decide bien de ce qui s'affiche. Il ne prouve pas
que le firmware s'en SERT : retirer l'appel qui note un ordre de volet laissait le banc vert, et l'ecran
fige sur « aucun ». Ce controle lit le code et refuse :
  - un ordre de volet envoye (shutters_cmd_synced, le chemin de l'interface, de HA et des horaires) qui
    n'est pas note pour l'ecran (display_note_command), ou qui l'est meme en cas d'echec ;
  - un demarrage qui allume l'ecran sans lire le reglage (cle DISPLAY_NVS_KEY), ou qui l'allume d'office,
    ou qui ne l'allume jamais ;
  - un /api/config qui n'ecrit pas le reglage, ne l'applique pas (display_set_enabled), ou ne dit pas a
    l'interface si la carte a un mikroBUS (display_available) ;
  - une tache d'ecran qui ne passe plus par la logique testee (display_pick_screen, display_scene_build,
    display_render_band, display_power), qui n'echantillonne plus les courbes, qui ne relit plus la
    position du volet, ou qui ne lit plus le reseau ;
  - un ecran qui toucherait la radio : display.c n'appelle du pilote cc1101 que des lectures sans bus
    (cc1101_rx_level, cc1101_radio_count, cc1101_radio_info) et l'interrupteur du releve ;
  - un niveau qui ne serait plus releve pendant l'ecoute, ou plus publie avant la fin de la fenetre
    (cc1101_rx_listen_bits), ou plus coupe quand l'ecran l'est ;
  - une trame recue qui n'est plus notee pour l'ecran (shutters_on_rx), ou l'est sous le LOCK ;
  - une bande de reception ou d'emission qui n'est plus retenue (radio.c) ;
  - des broches ou des reglages de l'ecran ecrits en dur dans display.c au lieu d'etre lus dans
    board_pins.h (engendre depuis la declaration de la carte et de l'ecran) ;
  - un pilote compile sans garde BOARD_HAS_MIKROBUS (une carte sans mikroBUS n'a pas ces broches).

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
boot = code((main / "main.c").read_text(encoding="utf-8"))
web = code((main / "web_ui.c").read_text(encoding="utf-8"))
disp = code((main / "display.c").read_text(encoding="utf-8"))
cmake = (main / "CMakeLists.txt").read_text(encoding="utf-8")
cc = code((main / "cc1101.c").read_text(encoding="utf-8"))
radio = code((main / "radio.c").read_text(encoding="utf-8"))

# 1. Chaque ordre envoye est note pour l'ecran, apres l'emission et seulement si elle a reussi
synced = body(shutters, "int shutters_cmd_synced(")
send = synced.find("shutters_cmd(id, cmd, value)")
note = re.search(r"if \(rc == 0\) display_note_command\(id, cmd, value\);", synced)
if send < 0:
    errors.append("shutters_cmd_synced n'emet plus par shutters_cmd : controle a revoir")
elif not note:
    errors.append("shutters_cmd_synced ne note pas l'ordre reussi pour l'ecran (display_note_command sous rc == 0)")
elif note.start() < send:
    errors.append("l'ordre est note pour l'ecran avant d'etre envoye")

# 2. Le demarrage lit le reglage, et n'allume l'ecran que s'il est active
load = body(boot, "static void load_config(void)")
if not re.search(r"nvs_get_u8\(h, DISPLAY_NVS_KEY, &dp\); s_display = dp;", load):
    errors.append("le demarrage ne lit pas le reglage de l'ecran (DISPLAY_NVS_KEY) dans load_config")
if not re.search(r"static bool s_display\s*= false;", boot):
    errors.append("le reglage de l'ecran n'est pas coupe par defaut (s_display = false)")
if not re.search(r"if \(s_display\) display_set_enabled\(true\);", boot):
    errors.append("le demarrage n'allume pas l'ecran quand l'option est activee (if (s_display) display_set_enabled(true))")
if re.search(r"(?<!if \(s_display\) )display_set_enabled\(true\)", boot):
    errors.append("le demarrage allume l'ecran hors du reglage")
init = boot.find("wifi_bridge_init();")
start = boot.find("if (s_display) display_set_enabled(true);")
if init >= 0 and start >= 0 and start < init:
    errors.append("l'ecran demarre avant wifi_bridge_init (il lit les interfaces reseau)")

# 3. /api/config : lecture, ecriture, application
get = body(web, "static esp_err_t h_config_get(")
post = body(web, "static esp_err_t h_config_post(")
if "nvs_get_u8(dh, DISPLAY_NVS_KEY, &disp)" not in get or "display_available()" not in get:
    errors.append("/api/config (lecture) ne rend pas le reglage de l'ecran et sa disponibilite")
if "nvs_set_u8(h, DISPLAY_NVS_KEY, on);" not in post:
    errors.append("/api/config (ecriture) n'enregistre pas le reglage de l'ecran")
if "display_set_enabled(on);" not in post:
    errors.append("/api/config (ecriture) n'applique pas le reglage de l'ecran (display_set_enabled)")
if not re.search(r"cJSON_GetObjectItem\(j, DISPLAY_NVS_KEY\)", post):
    errors.append("/api/config (ecriture) ne lit pas le champ de l'ecran sous son nom declare (DISPLAY_NVS_KEY)")

# 4. La tache passe par la logique testee, et lit l'etat reel
task = body(disp, "static void display_task(void *arg)")
for call, why in (("display_pick_screen(", "le choix de l'ecran (display_pick_screen)"),
                  ("display_scene_build(", "la scene testee (display_scene_build)"),
                  ("display_power(", "la decision d'attenuer et d'eteindre (display_power)"),
                  ("draw_band(", "le dessin des bandes (draw_band)"),
                  ("traces_sample()", "l'echantillon des courbes (traces_sample)"),
                  ("traces_setup()", "les courbes des radios declarees (traces_setup)"),
                  ("shutters_motion(", "la position et le sens du volet (shutters_motion)"),
                  ("display_move_from_dir(", "le sens du volet traduit par la vue (display_move_from_dir)"),
                  ("read_state(&st)", "la lecture de l'etat du boitier (read_state)")):
    if call not in task:
        errors.append("la tache de l'ecran n'appelle plus " + why)
if not re.search(r"display_screen_t screen = display_pick_screen\(&pick\);", task) \
        or "display_scene_build(&st, &s_traces, screen," not in task:
    errors.append("l'ecran dessine n'est pas celui que choisit display_pick_screen")
if "display_render_band(" not in body(disp, "static bool draw_band("):
    errors.append("draw_band ne dessine plus par display_render_band (les pixels testes)")
sample = body(disp, "static void traces_sample(void)")
if "cc1101_rx_level(" not in sample or "display_traces_sample(" not in sample:
    errors.append("traces_sample ne prend plus le niveau publie (cc1101_rx_level) par display_traces_sample")
setup = body(disp, "static void traces_setup(void)")
if "cc1101_radio_count()" not in setup or "cc1101_radio_info(" not in setup or "display_traces_init(" not in setup:
    errors.append("traces_setup ne tire plus les courbes de la declaration des radios (cc1101_radio_count, cc1101_radio_info)")
state = body(disp, "static void read_state(")
for call in ("wifi_bridge_is_connected()", "wifi_bridge_in_fallback()", "wifi_bridge_ap_active()",
             "read_ip(", "wifi_bridge_hostname()"):
    if call not in state:
        errors.append("read_state ne lit plus " + call)
noted = body(disp, "void display_note_command(")
if "display_action_from_cmd(" not in noted:
    errors.append("display_note_command ne traduit plus l'ordre par display_action_from_cmd (teste)")
note_sh = body(disp, "static void note_shutter(")
if not re.search(r"s_shutter_ms = s_activity_ms = now_ms\(\);", note_sh):
    errors.append("note_shutter ne donne plus la main a l'ecran du volet, ou ne compte plus comme activite")
if "note_shutter(id, a, value, radio_last_tx_radio(), DISPLAY_ORIGIN_TX)" not in noted:
    errors.append("display_note_command ne passe plus par note_shutter avec la radio et l'origine de l'emission (DISPLAY_ORIGIN_TX)")
remote = body(disp, "void display_note_remote(")
if "note_shutter(id, action, 0, radio_last_rx_radio(), DISPLAY_ORIGIN_RX)" not in remote:
    errors.append("display_note_remote ne montre plus le volet comme apres un ordre (note_shutter, radio et origine de la reception)")
if "s_cmd.shutter.origin = origin;" not in note_sh:
    errors.append("note_shutter ne retient plus l'origine du mouvement (emission ou reception)")
frame = body(disp, "void display_note_frame(")
if "s_cmd.frame = *f;" not in frame or "s_activity_ms = now_ms();" not in frame:
    errors.append("display_note_frame ne garde plus la trame, ou ne compte plus comme activite (l'ecran resterait eteint)")
enable = body(disp, "void display_set_enabled(")
if "cc1101_rx_level_enable(on);" not in enable:
    errors.append("display_set_enabled ne commande plus le releve du niveau (cc1101_rx_level_enable)")

# 4 bis. L'ecran ne touche jamais la radio : du pilote cc1101, seulement des lectures sans bus
allowed = {"cc1101_rx_level", "cc1101_rx_level_enable", "cc1101_radio_count", "cc1101_radio_info"}
for f in sorted(set(re.findall(r"\b(cc1101_\w+)\s*\(", disp)) - allowed):
    errors.append("display.c appelle %s : l'ecran ne doit pas toucher la radio (bus, registre, selection)" % f)
for f in sorted(set(re.findall(r"\b(radio_\w+)\s*\(", disp)) - {"radio_last_tx_radio", "radio_last_rx_radio"}):
    errors.append("display.c appelle %s : l'ecran ne doit pas piloter la radio" % f)

# 4 ter. Le niveau est releve PENDANT l'ecoute, par qui tient deja le bus, a une place qui ne retarde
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

# 4 quater. La trame recue est notee, hors du LOCK ; la radio retient ses bandes
onrx = body(shutters, "void shutters_on_rx(")
fd, unl, nf = onrx.find("frame_for_display("), onrx.rfind("UNLOCK();"), onrx.find("display_note_frame(&df);")
if fd < 0 or nf < 0:
    errors.append("shutters_on_rx ne note plus la trame recue pour l'ecran (frame_for_display, display_note_frame)")
elif nf < unl:
    errors.append("shutters_on_rx note la trame pour l'ecran sous le LOCK")
# Une telecommande associee qui fait bouger un volet : l'ecran passe sur CE volet, hors du LOCK
track = body(shutters, "static void track_shutter_position(")
for d, a in (("+1", "DISPLAY_ACTION_OPEN"), ("-1", "DISPLAY_ACTION_CLOSE")):
    if not re.search(r"track_move\(v, %s\); zone_follow\(v, %s\); note_moved\(moved, v, %s\);" % (re.escape(d), re.escape(d), a), track):
        errors.append("track_shutter_position ne retient plus le volet que l'appui met en mouvement (%s)" % a)
if "if (moved->id[0]) return;" not in body(shutters, "static void note_moved("):
    errors.append("note_moved ne garde plus le PREMIER volet mis en mouvement (regle d'une telecommande generale)")
# Une trame d'un autre protocole (Somfy RTS, CAME : radio 433) est notee aussi, hors du LOCK, avec le
# protocole de son decodeur ; et le volet qu'elle met en mouvement prend l'ecran
onp = body(shutters, "void shutters_on_rx_proto(")
pfd, punl, pnf = onp.find("frame_for_display(shex, button, rssi, PROTO_OF[decoder], &df);"), onp.rfind("UNLOCK();"), onp.find("display_note_frame(&df);")
if pfd < 0 or pnf < 0:
    errors.append("shutters_on_rx_proto ne note plus la trame 433 pour l'ecran (frame_for_display avec PROTO_OF[decoder], display_note_frame)")
elif pnf < punl or pfd > punl:
    errors.append("shutters_on_rx_proto note la trame pour l'ecran sous le LOCK, ou la decrit hors du LOCK")
pnr = onp.find("if (moved.id[0]) display_note_remote(moved.id, moved.action);")
if pnr < 0 or "&moved);" not in onp:
    errors.append("shutters_on_rx_proto ne montre plus le volet que la telecommande 433 met en mouvement")
elif pnr < punl:
    errors.append("shutters_on_rx_proto montre le volet bouge sous le LOCK")
nr = onrx.find("if (moved.id[0]) display_note_remote(moved.id, moved.action);")
if "track_shutter_position(shex, button, 0, 0, 0, &moved);" not in onrx or nr < 0:
    errors.append("shutters_on_rx ne montre plus a l'ecran le volet bouge par sa telecommande (display_note_remote)")
elif nr < unl:
    errors.append("shutters_on_rx montre le volet bouge sous le LOCK")
if "strlcpy(f->name, v->id, sizeof f->name);" not in body(shutters, "static void frame_for_display("):
    errors.append("frame_for_display ne donne plus le nom du volet de la telecommande")
if "radio_last_rx_radio()" not in body(shutters, "static void frame_for_display("):
    errors.append("frame_for_display ne dit plus quelle radio a recu la trame (radio_last_rx_radio)")
if "s_rx_radio = radio;" not in body(radio, "static void rx_task("):   # la radio qui a recu la trame (ecoute de toutes les radios)
    errors.append("rx_task ne retient plus la radio de la trame recue (s_rx_radio)")
for fn in ("void radio_tx(", "void radio_tx_device(", "int radio_tx_ook_pulses("):
    if "s_tx_radio =" not in body(radio, fn):
        errors.append("%s ne retient plus la radio de l'emission (s_tx_radio)" % fn.split()[1].rstrip("("))

# 4 quinquies. Un echec de hw_claim rend ce qu'il a pris (revue Codex de la PR #201)
claim_src = body(disp, "static bool hw_claim(void)")
for why, pat in (("tampon ou semaphore manquant", r"if \(!s_band \|\| !s_trans_done[^)]*\) \{[^}]*hw_release\(false\); return false; \}"),
                 ("bus SPI refuse", r"spi_bus_initialize\([^;]*\);\s*if \(e != ESP_OK\) \{[^}]*hw_release\(false\); return false; \}"),
                 ("liaison de l'ecran refusee", r"esp_lcd_new_panel_io_spi\([^;]*\);\s*if \(e != ESP_OK\) \{[^}]*s_io = NULL; hw_release\(true\); return false; \}")):
    if not re.search(pat, claim_src):
        errors.append("hw_claim ne rend pas ce qu'il a pris sur un echec (%s)" % why)
release = body(disp, "static void hw_release(bool bus)")
for call in ("spi_bus_free(MIKROBUS_SPI_HOST)", "vSemaphoreDelete(s_trans_done)", "heap_caps_free(s_band)"):
    if call not in release:
        errors.append("hw_release ne libere plus " + call)

# 4 sexies. Copie d'ecran (GET /api/display.png) : la scene AFFICHEE, redessinee par le code teste,
# sous le verrou du rendu, dans un tampon de la requete, envoyee par l'encodeur PNG teste ; route
# protegee comme le reste de l'API.
cap = body(disp, "int display_capture_png(")
for call, why in (("display_render_band(&s_scene,", "la scene affichee redessinee par display_render_band"),
                  ("display_png_encode(fb, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_CAPTURE_SCALE,", "l'encodeur teste, aux dimensions declarees"),
                  ("xSemaphoreTake(s_render_lock, portMAX_DELAY);", "le verrou du rendu"),
                  ("return DISPLAY_CAPTURE_OFF;", "le refus sans ecran (404)")):
    if call not in cap:
        errors.append("display_capture_png ne passe plus par " + why)
if not re.search(r"heap_caps_free\(work\);\s*heap_caps_free\(fb\);\s*return rc;", cap):
    errors.append("display_capture_png ne libere plus le tampon de la requete a la fin (copie permanente ou fuite)")
if cap.find("xSemaphoreGive(s_render_lock);") < cap.find("display_render_band(") or cap.find("display_png_encode(") < cap.find("xSemaphoreGive(s_render_lock);"):
    errors.append("display_capture_png redessine hors du verrou du rendu, ou envoie le PNG en le tenant")
if task.count("xSemaphoreTake(s_render_lock, portMAX_DELAY);") < 2 or "s_shown = ok;" not in task:
    errors.append("la tache n'echantillonne plus, ne dessine plus sous le verrou du rendu, ou ne dit plus ce qui est affiche (s_shown)")
lock_at = task.find("xSemaphoreTake(s_render_lock, portMAX_DELAY);   ")
if not (task.find("traces_sample();") > task.find("xSemaphoreTake(s_render_lock")
        and task.rfind("xSemaphoreTake(s_render_lock") < task.find("display_scene_build(") < task.find("draw_band(") < task.rfind("xSemaphoreGive(s_render_lock);")):
    errors.append("la tache construit ou envoie la scene hors du verrou que la copie d'ecran prend")
web_raw = (main / "web_ui.c").read_text(encoding="utf-8")   # code() vide les chaines : l'adresse se lit dans le source
if not re.search(r'^    reg\(s, "/api/display\.png", HTTP_GET, h_display_png\);', web_raw, flags=re.M):
    errors.append("/api/display.png n'est pas une route protegee (reg) : la copie d'ecran passerait sans mot de passe")
hpng = body(web, "static esp_err_t h_display_png(")
if "display_capture_png(display_png_chunk, r)" not in hpng or "case DISPLAY_CAPTURE_OFF:" not in hpng or "HTTPD_404_NOT_FOUND" not in hpng:
    errors.append("h_display_png n'envoie plus la copie d'ecran, ou ne repond plus 404 sans ecran")

# 4 septies. Les courbes se mesurent quelle que soit la vue : l'echantillon est pris avant le choix de
# l'ecran, et l'ecoute reprend apres un ordre (sinon un trou de toute la course du volet, vu sur la
# Super le 2026-12-21), sauf STOP chronometre en attente.
samp = task.find("if (now - last_sample_ms >= DISPLAY_SAMPLE_MS) { last_sample_ms = now; traces_sample(); }")
rlock = task.rfind("xSemaphoreTake(s_render_lock, portMAX_DELAY);")
if samp < 0 or not rlock < samp < task.find("if (want != DISPLAY_POWER_OFF"):
    errors.append("l'echantillon des courbes n'est plus pris sous le verrou du rendu, avant la scene et quelle que "
                  "soit la vue ou l'etat de la dalle (copie d'ecran incoherente, ou trou dans les courbes)")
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

# 5. Rien de l'ecran en dur : broches et reglages viennent de board_pins.h
claim = body(disp, "static bool hw_claim(void)")
for macro in ("DISPLAY_PIN_SCK", "DISPLAY_PIN_MOSI", "DISPLAY_PIN_CS", "DISPLAY_PIN_DC", "MIKROBUS_SPI_HOST", "DISPLAY_SPI_HZ"):
    if macro not in claim:
        errors.append("hw_claim ne prend plus %s de la declaration" % macro)
# Chaque broche nommee dans display.c est une macro DISPLAY_PIN_* (ou -1, broche non prise)
pins = re.findall(r"gpio_set_level\(\s*([^,]+),", disp)
pins += re.findall(r"\.\w+_(?:io|gpio)_num\s*=\s*([^,]+),", disp)
pins += re.findall(r"1ULL << ([^)]+)\)", disp)
for p in pins:
    if not (re.fullmatch(r"DISPLAY_PIN_[A-Z]+", p.strip()) or p.strip() == "-1"):
        errors.append("display.c nomme une broche hors de la declaration : %s" % p.strip())
if re.search(r"\b(96|95|0x10|16)\b", re.sub(r"_Static_assert[^;]*;", "", disp)):
    errors.append("display.c ecrit en dur une dimension de l'ecran (96, 95, decalage 16) au lieu de DISPLAY_*")
if "#if BOARD_HAS_MIKROBUS" not in disp:
    errors.append("display.c n'est pas garde par BOARD_HAS_MIKROBUS")

# 6. Construit, et la declaration de l'ecran est passee a gen_board.py
for f in ("display.c", "display_view.c", "display_png.c", "font5x7.c"):
    if '"%s"' % f not in cmake:
        errors.append("%s n'est pas dans les sources du firmware" % f)
if not re.search(r'gen_board\.py"[^)]*"\$\{DISPLAY_JSON\}"', cmake, flags=re.S):
    errors.append("CMakeLists.txt ne passe pas la declaration de l'ecran a gen_board.py")

if errors:
    print("Cablage de l'ecran du mikroBUS : %d defaut(s)" % len(errors))
    for e in errors:
        print("  - " + e)
    sys.exit(1)
print("Cablage de l'ecran du mikroBUS : ok")
