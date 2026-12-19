#!/usr/bin/env python3
"""Le banc prouve que ha_update.c sait dire « en cours » et decider d'une installation. Il ne
prouve pas que le firmware s'en SERT. Ce controle lit le code et refuse :
  - un etat publie vers HA qui ne passe pas par ha_update_state_json (pas de progression) ;
  - un suiveur de telechargement non enregistre (ota_set_progress_cb) ;
  - un telechargement qui ne signale ni ses morceaux ni ses echecs (progress()) ;
  - une fin d'installation qui laisse HA « en cours » quand la version qui demarre ne le publie pas ;
  - un ordre « Installer » qui ne passe pas par ha_install_decide ;
  - une verification GitHub qui oublie l'installation qui l'attendait.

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
sh = (main / "shutters.c").read_text(encoding="utf-8")
ota = (main / "ota.c").read_text(encoding="utf-8")

if "ha_update_state_json(" not in body(sh, "static void publish_update_state("):
    errors.append("publish_update_state ne passe pas par ha_update_state_json")
if not re.search(r"ota_set_progress_cb\(on_ota_progress\);", body(sh, "void shutters_init(")):
    errors.append("shutters_init n'enregistre pas le suiveur de telechargement")
if "publish_update_state()" not in body(sh, "static void on_ota_progress("):
    errors.append("le suiveur de telechargement ne publie rien vers HA")

# Le telechargement lui-meme est pull_claimed (la mise a jour deja reservee) : ota_pull_from_url et la tache
# d'ota_pull_async passent par lui. Sa definition, pas sa declaration anticipee : l'en-tete suivi de l'accolade.
pull = body(ota, "static esp_err_t pull_claimed(const char *url)\n{")
for entry, signature in (("ota_pull_from_url", "esp_err_t ota_pull_from_url("), ("la tache d'ota_pull_async", "static void ota_pull_task(")):
    if not re.search(r"\bpull_claimed\(url\)", body(ota, signature)):
        errors.append(f"{entry} ne passe pas par pull_claimed")
if not re.search(r"while \(\(err = esp_https_ota_perform\(handle\)\) == ESP_ERR_HTTPS_OTA_IN_PROGRESS\) \{[^}]*progress\(\);", pull):
    errors.append("le telechargement (pull_claimed) ne signale pas ses morceaux")
fails = len(re.findall(r"status\.state = OTA_STATE_FAILED;", pull))
signalled = len(re.findall(r"status\.state = OTA_STATE_FAILED; progress\(\);", pull))
if fails == 0 or fails != signalled:
    errors.append(f"le telechargement (pull_claimed) : {fails - signalled} echec(s) sur {fails} non signale(s) a HA")

if not re.search(r"status\.state = OTA_STATE_REBOOTING;\s*progress\(\);", pull):
    errors.append("le telechargement (pull_claimed) ne signale pas la fin avant de redemarrer")
if not re.search(r"state == OTA_STATE_REBOOTING\)\s*\{[^}]*s_upd_pct = HA_UPDATE_IDLE;", body(sh, "static void on_ota_progress(")):
    errors.append("le suiveur laisse HA « en cours » au redemarrage")

msg = body(sh, "void shutters_mqtt_on_message(")
if not re.search(r'if \(!strcmp\(topic, "openprofalux/update/install"\)\) \{\s*update_install\(\);', msg):
    errors.append("l'ordre Installer de HA ne passe pas par update_install")
if "ha_install_decide(" not in body(sh, "static void update_install("):
    errors.append("update_install ne passe pas par ha_install_decide")
if not re.search(r"ota_check_github\(\);\s*if \(s_upd_install_pending\)", body(sh, "static void update_check_task(")):
    errors.append("la verification GitHub n'installe pas ce qu'un Installer attendait")

for e in errors:
    print("ERREUR :", e)
print("cablage de l'entite update : " + ("KO" if errors else "ok"))
sys.exit(1 if errors else 0)
