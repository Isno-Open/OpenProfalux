#!/usr/bin/env python3
"""Le compteur partage entre boitiers : ce controle lit shutters.c et refuse une connexion qui ne republierait pas
les compteurs que le broker a perdus ou qu'il a en retard.

  python3 check_wiring.py [racine firmware/main]      (par defaut : ../../main)
"""
import pathlib, re, sys

main = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent / "../../main")
src = re.sub(r"/\*.*?\*/|//[^\n]*", " ", (main / "shutters.c").read_text(encoding="utf-8"), flags=re.S)


def body(signature: str) -> str:
    """Le corps de la definition qui commence par signature (une declaration seule est sautee)."""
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


errors = []


def need(ok: object, what: str) -> None:
    if not ok:
        errors.append(what)


need("counters_expect();" in body("void shutters_mqtt_announce("), "la connexion ne prepare plus la republication")
need("counters_share();" in body("static void tick_task("), "la republication n'est plus appelee")
expect, share = body("static void counters_expect("), body("static void counters_share(")
heard = body("static void counter_heard(")
need("counter_due = counter_shared(&s_volets[i]);" in expect, "un compteur perdu par le broker n'est plus a publier")
need("+ COUNTER_SHARE_DELAY_MS" in expect, "plus de delai : un compteur en retard ecraserait celui du broker")
need("v->proto != VOLET_PROTO_IO" in body("static bool counter_shared("), "le compteur io est publie")
need("esp_timer_get_time() < s_counters_at_us" in share, "l'echeance n'est plus attendue")
need("if (!v->counter_due) continue;" in share, "un compteur deja a jour chez le broker est republie")
need("pub_defer(t, p, 0, 1)" in share, "le compteur n'est plus retenu par le broker")
need("mqtt_pub_raw" not in share, "publication sous le verrou")
need("counter_due" not in share.replace("if (!v->counter_due) continue;", ""), "un compteur est cru recu avant que le broker l'ait rendu")
need("left ? esp_timer_get_time() + COUNTER_SHARE_DELAY_MS" in share and "left = true;" in share, "un message perdu n'est plus retente")
need("v->counter_due = vc_ahead(v->virt_counter, broker);" in heard, "un broker en retard n'est plus vu")
need("if (v->counter_due && !s_counters_at_us) s_counters_at_us =" in heard, "un broker en retard n'est plus corrige apres le premier passage")
need("counter_heard(&s_volets[i], rx);" in src, "un compteur recu n'est plus compare au notre")
for e in errors:
    print("ERREUR :", e)
sys.exit(1 if errors else 0)
