#!/usr/bin/env python3
"""pos_share.c decide bien ; encore faut-il que le firmware l'appelle. Ce controle lit le code et refuse :
  - un mouvement ou un arret d'ici qui ne serait plus a annoncer, ou une annonce jamais envoyee ;
  - un mouvement en cours retenu par le broker (il serait rejoue plus tard) ;
  - un suiveur qui publie sa position en local, ou qui annonce a son tour ;
  - une reception ou un emetteur : suivre n'emet jamais rien vers le moteur ;
  - un sujet non abonne, non aiguille, ou envoye au cloud.

  python3 check_wiring.py [racine firmware/main]      (par defaut : ../../main)
"""
import pathlib, re, sys

main = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent / "../../main")


def source(name: str) -> str:
    text = (main / name).read_text(encoding="utf-8")
    return re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)


def body(src: str, signature: str) -> str:
    """Le corps de la DEFINITION qui commence par signature (une declaration seule est sautee)."""
    start = src.find(signature)
    while start >= 0:
        brace, semi = src.find("{", start), src.find(";", start)
        if 0 <= brace < semi:
            depth = 0
            for j in range(brace, len(src)):
                depth += {"{": 1, "}": -1}.get(src[j], 0)
                if depth == 0:
                    return src[brace:j + 1]
        start = src.find(signature, start + 1)
    return ""


shutters, bridge, cloud = source("shutters.c"), source("mqtt_bridge.c"), source("cloud_topic.c")
errors = []


def need(ok: object, what: str) -> None:
    if not ok:
        errors.append(what)


for function in ("static bool start_move(", "static bool do_stop(", "static void track_move(", "static void freeze("):
    need("note_led_here(v)" in body(shutters, function), f"{function} n'annonce plus le mouvement")
publish = body(shutters, "static void publish_volet_state(")
need("share_motion(v, slug);" in publish, "publish_volet_state n'annonce rien")
need("if (v->follows) s_pub_cloud_only = true;" in publish, "un suiveur publie sa position en local")
need("pub_defer(topic, text, 0, m.dir == 0)" in body(shutters, "static void share_motion("), "un mouvement en cours est retenu")
received = body(shutters, "static void motion_received(")
need("pos_share_decide(" in received, "la decision n'est plus prise")
need("v->follows = true; v->unshared = false;" in received, "un suiveur annonce a son tour")
need(received and not re.search(r"\b(start_move|do_stop|emit_\w+|shutters_cmd\w*|zone_follow)\(", received), "suivre un autre boitier emet vers le moteur")
need("pos_share_decide(&l, self, mqtt_rx_retained(), m.dir)" in received, "une position retenue passe pour un arret")
need("if (act == POS_SHARE_MOVE || act == POS_SHARE_STOP) resume_listen_after_cmd();" in received, "l'ecoute peut rester coupee")
need("note_led_here" not in body(shutters, "int shutters_cmd("), "un arret annonce sans rien envoyer au moteur")
need("if (v->follows) { rest(v); v->follows = false; }" in body(shutters, "static void tick_task("), "un suiveur annonce sa butee estimee")
need("if (v->dir != 0) { freeze(v); publish_volet_state(v); }" in body(shutters, "static void track_shutter_position("), "un STOP de la telecommande fige le volet sans le publier")
need("motion_received(topic + sizeof(MOTION_TOPIC) - 1, data, len);" in shutters, "une annonce recue n'est pas traitee")
need('"motion/#"' in body(bridge, "SUBS_LOCAL_ONLY[]"), "sujet non abonne sur le broker local")
need("s_rx_retained = evt->retain;" in bridge, "le drapeau du broker n'est pas lu")
need('TOPIC_BASE "/motion/"' in body(bridge, "static void handle_incoming("), "sujet non aiguille vers les volets")
need('"motion/"' in body(cloud, "CLOUD_LOCAL_ONLY[]"), "annonces envoyees au cloud")
for e in errors:
    print("ERREUR :", e)
sys.exit(1 if errors else 0)
