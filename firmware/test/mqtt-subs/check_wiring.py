#!/usr/bin/env python3
"""Le banc prouve que mqtt_sub_pack regroupe bien les abonnements. Il ne prouve pas que le firmware s'en SERT, ni
que les rafales de la reconnexion attendent leur tour. Mesure du 2026-12-03 sur l'ATOM (ESP32 sans PSRAM, build de
diagnostic, memstage) : a chaque reconnexion MQTT, le tas tombait de 16 Ko a 2 Ko pendant les 17 abonnements (17
trames Wi-Fi d'affilee), puis a 16 o pendant les annonces des appareils enchainees ; la liste des horaires, copiee
trois fois, se perdait. Ce controle lit le code et refuse :
  - une connexion (locale ou cloud) qui ne s'abonne pas par subscribe_all, ou un abonnement envoye seul
    (esp_mqtt_client_subscribe) ;
  - un subscribe_all qui ne compose pas ses paquets par mqtt_sub_pack (regle testee) ou ne les envoie pas groupes ;
  - des publications en masse (pub_bulk : annonces HA des appareils, republication vers le cloud) dont un lot part
    sans attendre que le precedent soit parti et accuse (mqtt_wait_drained) ;
  - des annonces HA a la connexion publiees hors de pub_bulk (ecoute RF, derniere trame, entite update) ;
  - une attente qui ne regarde qu'une des deux connexions ;
  - la liste des horaires recopiee dans les files au lieu d'etre publiee depuis son texte, ou publiee sans attendre
    que l'etat soit parti ;
  - un delai d'attente ecrit ailleurs que dans MQTT_DRAIN_WAIT_MS (mqtt_bridge.h), seule source.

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


def case(src: str, fn_sig: str, label: str) -> str:
    """Le texte d'un « case label: » dans la fonction fn_sig, jusqu'au case suivant."""
    b = body(src, fn_sig)
    at = b.find(f"case {label}:")
    if at < 0:
        return ""
    nxt = b.find("case MQTT_EVENT_", at + 1)
    return b[at:nxt if nxt > 0 else len(b)]


errors = []
bridge = (main / "mqtt_bridge.c").read_text(encoding="utf-8")
header = (main / "mqtt_bridge.h").read_text(encoding="utf-8")
shutters = (main / "shutters.c").read_text(encoding="utf-8")

# Abonnements regroupes, sur les deux connexions.
local = case(bridge, "static void mqtt_event_cb(", "MQTT_EVENT_CONNECTED")
cloud = case(bridge, "static void mqtt_cloud_event_cb(", "MQTT_EVENT_CONNECTED")
if "subscribe_all(s_mqtt, " not in local or "SUBS_LOCAL_ONLY, SUBS_LOCAL_ONLY_N)" not in local:
    errors.append("la connexion locale ne s'abonne pas par subscribe_all (abonnements regroupes)")
if "subscribe_all(s_mqtt_cloud, " not in cloud or "SUBS_CLOUD_ONLY, SUBS_CLOUD_ONLY_N)" not in cloud:
    errors.append("la connexion cloud ne s'abonne pas par subscribe_all (abonnements regroupes)")
if re.search(r"\besp_mqtt_client_subscribe\s*\(", bridge):
    errors.append("un abonnement part seul (esp_mqtt_client_subscribe) : une trame Wi-Fi par sujet")
sub = body(bridge, "static void subscribe_all(")
if "mqtt_sub_pack(" not in sub or "esp_mqtt_client_subscribe_multiple(" not in sub or "SUBS_COMMON" not in sub:
    errors.append("subscribe_all ne compose pas ses paquets par mqtt_sub_pack, ou ne les envoie pas groupes, "
                  "ou oublie les abonnements communs")

# Une attente qui regarde les deux connexions.
drain = body(bridge, "bool mqtt_wait_drained(uint32_t timeout_ms)")
if "outbox_drained(&s_out_local)" not in drain or "outbox_drained(&s_out_cloud)" not in drain:
    errors.append("mqtt_wait_drained ne regarde pas les deux connexions (locale et cloud)")
if "esp_mqtt_client_get_outbox_size(" not in body(bridge, "static bool outbox_drained("):
    errors.append("outbox_drained n'attend pas l'accuse du broker (file d'esp-mqtt)")

# Les publications en masse : chaque lot attend le precedent.
bulk = body(shutters, "static void pub_bulk(")
loop = bulk.find("for (int i = 0;; i++) {")
wait, call = bulk.find("mqtt_wait_drained(MQTT_DRAIN_WAIT_MS);", loop), bulk.find("fn(i);", loop)
if loop < 0 or wait < 0 or call < 0 or wait > call:
    errors.append("pub_bulk publie un lot sans attendre que le precedent soit parti et accuse (mqtt_wait_drained)")
ann = body(shutters, "static void announce_all(void)")
if "pub_bulk(&s_extras_n, announce_extra_at, false);" not in ann:
    errors.append("announce_all publie l'ecoute RF, la derniere trame et l'entite update hors de pub_bulk (en rafale)")
for direct in ("announce_update();", "announce_extra_at("):
    if direct in ann:
        errors.append(f"announce_all appelle {direct.rstrip(';')} directement, hors de pub_bulk")
for need in ("pub_bulk(&s_nvolets, announce_volet_at, false);", "pub_bulk(&s_nremotes, announce_batt_at, false);"):
    if need not in ann:
        errors.append(f"announce_all ne passe plus par {need.split(',')[1].strip()} en lots")

# La liste des horaires : publiee depuis son texte, apres l'etat.
lst = body(shutters, "static bool publish_sched_list(bool cloud_only)")
if "mqtt_pub_retained_direct(" not in lst or "pub_defer(" in lst:
    errors.append("la liste des horaires repasse par les files (copiee par connexion) au lieu de mqtt_pub_retained_direct")
pub = body(shutters, "static void publish_sched(")
w, l = pub.rfind("mqtt_wait_drained(MQTT_DRAIN_WAIT_MS);", 0, pub.find("publish_sched_list(")), pub.find("publish_sched_list(")
st = pub.find("pub_defer(OPF_ROOT SCHED_TOPIC_STATE")
if not (0 <= st < w < l):
    errors.append("la liste des horaires part sans attendre que l'etat soit parti (elle le doublerait hors file)")
direct = body(bridge, "static int direct_pub(")
if "xSemaphoreTake(o->use" not in direct or "esp_mqtt_client_publish(c, topic, payload, 0, 0, 1)" not in direct:
    errors.append("direct_pub publie sans proteger le client de sa destruction (o->use), ou pas en QoS 0 retenu")

# Une seule source pour le delai d'attente.
if not re.search(r"^#define MQTT_DRAIN_WAIT_MS \d+", header, re.M):
    errors.append("MQTT_DRAIN_WAIT_MS n'est pas declare dans mqtt_bridge.h")
for name, src in (("shutters.c", shutters), ("mqtt_bridge.c", bridge)):
    if re.search(r"mqtt_wait_drained\((?!MQTT_DRAIN_WAIT_MS\))", src.replace("bool mqtt_wait_drained(uint32_t timeout_ms)", "")):
        errors.append(f"{name} attend avec un delai ecrit a la main au lieu de MQTT_DRAIN_WAIT_MS")
    if re.search(r"#define \w*DRAIN_WAIT\w* \d", src):
        errors.append(f"{name} declare son propre delai d'attente : MQTT_DRAIN_WAIT_MS est la seule source")

for e in errors:
    print("FAIL", e)
print("cablage de la reconnexion MQTT :", "en echec" if errors else "ok")
sys.exit(1 if errors else 0)
