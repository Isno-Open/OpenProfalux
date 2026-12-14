#!/usr/bin/env python3
"""Le banc prouve que cloud_store_certs sait faire un appairage tout ou rien. Il ne prouve pas que
le firmware s'en SERT : retirer l'appel dans cloud_apply_bundle laissait le banc vert. Ce controle
lit le code et refuse :
  - un cloud_apply_bundle qui n'appelle pas cloud_store_certs ;
  - une ecriture directe d'un certificat cloud ailleurs que dans l'oubli du cloud (effacement) ;
  - un demarrage du cloud qui ne refuse pas l'absence de certificat client ;
  - des certificats du MQTT local ecrits un par un, hors de certs_replace ;
  - un demarrage ou un enregistrement de la configuration MQTT qui ne libere pas les certificats
    du MQTT local quand il n'est pas en TLS (la place qu'un appairage cloud demande).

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


errors = []
grant = (main / "cloud_grant.c").read_text(encoding="utf-8")
bridge = (main / "mqtt_bridge.c").read_text(encoding="utf-8")

if "cloud_store_certs(" not in body(grant, "cloud_apply_t cloud_apply_bundle("):
    errors.append("cloud_apply_bundle n'appelle pas cloud_store_certs")

# Seul l'oubli du cloud ecrit (efface) un certificat cloud directement.
forget = body(bridge, "void mqtt_cloud_forget_all(")
for path in sorted(main.glob("*.c")):
    src = path.read_text(encoding="utf-8")
    if path.name == "mqtt_bridge.c":
        src = src.replace(forget, "")
    for m in re.finditer(r'mqtt_cert_write\(\s*"cloud_', src):
        line = src.count("\n", 0, m.start()) + 1
        errors.append(f"{path.name}:{line} ecrit un certificat cloud hors de cloud_store_certs")

start = body(bridge, "int mqtt_cloud_start(")
if not re.search(r"if \(!s_cloud_cert \|\| !s_cloud_key\)\s*\{[^}]*return -2;", start):
    errors.append("mqtt_cloud_start demarre sans verifier le certificat client")

boot = (main / "main.c").read_text(encoding="utf-8")
if not re.search(r"load_config\(\);\s*mqtt_local_certs_drop_if_unused\(s_mqtt_uri\);", boot):
    errors.append("le demarrage ne libere pas les certificats d'un MQTT local sans TLS")
# Le WiFi depose par le launcher ISNO se reprend APRES le choix du nom mDNS : repris avant, il
# ferait passer un boitier neuf pour un boitier deja installe, et tous prendraient le meme nom.
adopt = boot.find("launcher_wifi_adopt(s_wifi_ssid, s_wifi_pass)")
if adopt < 0:
    errors.append("le demarrage ne reprend plus le WiFi depose par le launcher ISNO")
elif adopt < boot.find("mdns_name_first_boot("):
    errors.append("le WiFi du launcher est repris AVANT le choix du nom mDNS : un boitier neuf prendrait le nom d'un boitier installe")
web = (main / "web_ui.c").read_text(encoding="utf-8")
if not re.search(r"certs = certs_replace\(nvs_cert_store\(\), slots, pems, n\)", web):
    errors.append("les certificats du MQTT local ne passent pas par certs_replace (tout ou rien)")
if not re.search(r"if \(certs == CLOUD_CERTS_SAVED\)\s*\{[\s\S]{0,500}?mqtt_local_certs_drop_if_unused\(uri\);", web):
    errors.append("l'enregistrement MQTT ne libere pas les certificats inutiles, ou le fait aussi apres un refus")
if not re.search(r"if \(certs != CLOUD_CERTS_SAVED\)\s*\{[\s\S]{0,300}?cloud_certs_word\(certs\)", web):
    errors.append("/api/config ne transmet pas a l'interface le resultat des certificats MQTT (refus ou perte)")
for path in sorted(main.glob("*.c")):
    for m in re.finditer(r'mqtt_cert_write\(\s*"(ca|cert|key)"', path.read_text(encoding="utf-8")):
        errors.append(f"{path.name} ecrit un certificat MQTT local hors de certs_replace")

for e in errors:
    print("FAIL", e)
print("cablage de l'appairage :", "en echec" if errors else "ok")
sys.exit(1 if errors else 0)
