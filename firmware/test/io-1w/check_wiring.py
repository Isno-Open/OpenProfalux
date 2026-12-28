#!/usr/bin/env python3
"""Le suivi de la telecommande d'origine d'un volet io n'existe que s'il est branche. Ce controle lit le code et refuse :
  - une trame io entendue qui n'est plus remise a shutters.c, ou remise sans le moment de l'appui (radio.c) ;
  - une ecoute io qui prendrait la place de l'ecoute OOK alors qu'un autre protocole est present (shutters.c) ;
  - un choix de radio qui ne serait plus refait quand la liste des volets change ;
  - un appairage qui ne retiendrait plus la telecommande du geste 1 (web_ui.c).

  python3 check_wiring.py [racine firmware/main]      (par defaut : ../../main)
"""
import pathlib, sys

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


def source(name: str) -> str:
    return code((main / name).read_text(encoding="utf8"))


radio, shutters, web = source("radio.c"), source("shutters.c"), source("web_ui.c")
task = body(radio, "static void rx_task(void *arg)")
follow = body(shutters, "static void update_io_following(void) {")
heard = body(shutters, "static void shutters_on_rx_io(const uint8_t *frame, int n, int8_t rssi) {")
press, call = task.find("s_rx_press_us = esp_timer_get_time();"), task.find("s_io_cb(iob, ni, rssi);")
CHECKS = [
    ("rx_task ecoute l'io quand le suivi le demande", "if ((s_io_listen || s_io_follow) && !s_paused)" in task),
    ("rx_task date l'appui puis remet la trame io", 0 <= press < call),
    ("la trame io est remise hors du mutex radio", 0 <= task.find("xSemaphoreGive(s_mtx);") < call),
    ("shutters.c recoit les trames io", "radio_set_io_cb(shutters_on_rx_io);" in shutters),
    ("l'action vient du profil et suit le volet", "io_command_action(frame, n, &p)" in heard and "track_remote_order(v, DIR_OF[action], false, &moved);" in heard),
    ("notre echo reste ecarte pour les autres protocoles", "if ((v->own_move && maybe_echo) || v->dir == dir) return;" in body(shutters, "static void track_remote_order(")
     and body(shutters, "static void track_shutter_position(").count(", true, moved);") == 3),
    ("un refus d'enregistrement rend aussi la radio", "v->n_serials = before; update_io_following();" in body(shutters, "static int io_remote_edit(")),
    ("l'ecoute io exige l'option, un volet suivi, aucun autre protocole ni observateur",
     "radio_set_io_following(s_log_frames && s_air_observer == NULL && followed && !other);" in follow),
    ("le choix suit chaque changement de la liste", "update_io_following();" in body(shutters, "static esp_err_t save_cfg(void) {")),
    ("le choix suit l'option et les observateurs", "update_io_following();" in body(shutters, "static void update_listening(void) {")),
    ("l'appairage retient la telecommande du geste 1", "shutters_io_attach(id, IO_ADDR(remote), &why)" in body(web, "static esp_err_t io_pair_1w_run(httpd_req_t *r) {")),
]
bad = [name for name, ok in CHECKS if not ok]
for name in bad:
    print("ECHEC :", name)
if bad:
    sys.exit(1)
print("suivi io : %d branchements ok" % len(CHECKS))
