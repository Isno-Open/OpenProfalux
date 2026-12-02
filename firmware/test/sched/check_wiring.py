#!/usr/bin/env python3
"""Le banc prouve que sched.c prend les bonnes decisions. Il ne prouve pas que le firmware s'en SERT :
retirer le recontrole d'un portail avant l'ordre, ou appliquer des horaires avant de les avoir ecrits,
laissait le banc vert. Ce controle lit le code et refuse :
  - une tache qui ne decide pas par sched_due, ou qui n'envoie pas l'ordre par shutters_cmd_synced ;
  - un ordre envoye sans recontroler la cible (sched_check sur shutters_target_kind) juste avant ;
  - un enregistrement ou une restauration qui applique les horaires avant de les avoir ecrits en NVS ;
  - une sauvegarde sans les horaires, ou qui part sans eux quand la memoire manque pour les ecrire (elle doit
    echouer), une restauration qui ne les controle pas AVANT de rien changer,
    ou qui ne les importe pas, ou dont l'echec d'ecriture ne remonte pas ;
  - une nature de cible calculee ailleurs que dans la regle testee (sched_target_kind) ;
  - une nouvelle tentative (radio occupee) qui reconnait le programme a une partie de ses champs seulement ;
  - un enregistrement qui recalcule les executions du jour sans sched_carry_last (second ordre le meme jour) ;
  - des horaires ecrits en NVS autrement qu'en binaire (sched_pack, nvs_set_blob) : une chaine de 16 programmes
    devait tenir dans une seule page de la NVS ; ou un demarrage qui ne les relit pas par sched_unpack ;
  - un demarrage qui lance les horaires avant ce dont un ordre a besoin (volets, identite des volets enroles,
    reglages radio : TE, options, radios secondaires) ou avant le fuseau horaire, ou apres le serveur web (qui
    prend leur verrou) ;
  - des routes /api/sched absentes, ou une lecture qui repond {} faute de memoire.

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
task_src = (main / "sched_task.c").read_text(encoding="utf-8")
shutters = (main / "shutters.c").read_text(encoding="utf-8")
boot = (main / "main.c").read_text(encoding="utf-8")
web = (main / "web_ui.c").read_text(encoding="utf-8")

task = body(task_src, "static void task(void *arg)")
if "sched_due(" not in task:
    errors.append("la tache ne decide pas par sched_due")
if not re.search(r"const char \*why = sched_check\(&p, shutters_target_kind\(p\.target\)\);\s*"
                 r"if \(why\) \{[^}]*continue; \}", task):
    errors.append("la tache n'arrete pas un ordre dont la cible ne se programme plus (sched_check sur shutters_target_kind)")
order = task.find("shutters_cmd_synced(")
recheck = task.find("sched_check(&p, shutters_target_kind(")
if order < 0:
    errors.append("la tache n'envoie pas l'ordre par shutters_cmd_synced")
elif recheck < 0 or recheck > order:
    errors.append("la tache envoie l'ordre avant d'avoir recontrole la cible")
if "sched_same_program(&s_progs[i], &p)" not in task:
    errors.append("la nouvelle tentative (radio occupee) ne reconnait pas le programme en entier (sched_same_program)")
if re.search(r"\bshutters_cmd\(", task):
    errors.append("la tache envoie un ordre hors de shutters_cmd_synced (verrou d'emission entre cartes)")

for sig, label in (("sched_set_rc_t sched_set_json(", "l'enregistrement"), ("esp_err_t sched_import(", "la restauration")):
    b = body(task_src, sig)
    save, apply_ = b.find("save_nvs("), b.find("apply(")
    if save < 0 or apply_ < 0 or apply_ < save:
        errors.append(f"{label} applique les horaires avant de les ecrire en NVS")
    elif not re.search(r"if \((rc == SCHED_SET_OK && )?saved == ESP_OK\) apply\(", b):
        errors.append(f"{label} applique les horaires meme quand l'ecriture en NVS echoue")

export = body(shutters, "char *shutters_export_json(void)")
if not re.search(r"if \(sched_export\(&h\) != 0\) return NULL;", export):
    errors.append("la sauvegarde n'exporte pas les horaires, ou part sans eux quand la memoire manque pour les ecrire")
if not re.search(r"if \(h && !cJSON_AddItemToObject\(root, \"horaires\", h\)\)", export):
    errors.append("la sauvegarde ne verifie pas l'ajout des horaires au document")
imp = body(shutters, "int shutters_import_json(")
check, reset, sched_imp = imp.find("sched_backup_check("), imp.find("reset_state();"), imp.find("sched_import(")
if check < 0 or reset < 0 or check > reset:
    errors.append("la restauration ne controle pas les horaires AVANT de changer la config")
if sched_imp < 0:
    errors.append("la restauration n'importe pas les horaires")
if not re.search(r"if \(saved == ESP_OK\) saved = sched_saved;", imp):
    errors.append("un echec d'ecriture des horaires a la restauration ne remonte pas (nvs)")

app = body(boot, "void app_main(void)")
start = app.find("sched_start();")
if start < 0:
    errors.append("le demarrage ne lance pas sched_start()")
else:
    # Ce dont un ordre a besoin, pose avant ; le serveur web (qui prend le verrou des horaires), apres.
    for need, why in (("wifi_bridge_set_local_time_zone();", "le fuseau horaire"), ("shutters_init();", "les volets"),
                      ("pfx_enrol_init();", "l'identite des volets enroles"), ("cc1101_set_tx_te(", "le TE d'emission"),
                      ("cc1101_set_tx_rmt(", "les options d'emission"), ("radio_apply(", "les reglages des radios secondaires")):
        at = app.rfind(need)
        if at < 0 or at > start:
            errors.append(f"le demarrage lance les horaires avant {why}")
    web_at = app.find("web_ui_start();")
    if web_at < 0 or web_at < start:
        errors.append("le serveur web demarre avant les horaires (verrou des horaires pas encore cree)")
if 'setenv("TZ"' not in body((main / "wifi_bridge.c").read_text(encoding="utf-8"), "void wifi_bridge_set_local_time_zone(void)"):
    errors.append("wifi_bridge_set_local_time_zone ne pose pas TZ")

kind = body(shutters, "sched_target_kind_t shutters_target_kind(const char *id)")
if "sched_target_kind(devs, n, id)" not in kind or "is_zone(" in kind or "->type" in kind:
    errors.append("shutters_target_kind classe la cible elle-meme au lieu d'appeler sched_target_kind (regle testee)")
if "sched_carry_last(" not in body(task_src, "static void apply("):
    errors.append("l'enregistrement recalcule les executions du jour sans sched_carry_last")
save_body = body(task_src, "static esp_err_t save_nvs(")
if "sched_pack(" not in save_body or "nvs_set_blob(h, NVS_KEY" not in save_body:
    errors.append("les horaires ne sont pas ecrits en binaire (sched_pack, nvs_set_blob)")
if "nvs_set_str(" in task_src:
    errors.append("des horaires ecrits en chaine (nvs_set_str) : une chaine doit tenir dans une seule page de la NVS")
if "sched_unpack(" not in body(task_src, "void sched_start(void)"):
    errors.append("le demarrage ne relit pas les horaires par sched_unpack")

for method, handler in (("HTTP_GET", "h_sched_get"), ("HTTP_POST", "h_sched_post")):
    if not re.search(r'reg\(s, "/api/sched",\s*' + method + r",\s*" + handler + r"\)", web):
        errors.append(f"route /api/sched {method} absente")
if not re.search(r"if \(!js\) return httpd_resp_send_err\(r, HTTPD_500_INTERNAL_SERVER_ERROR",
                 body(web, "static esp_err_t h_sched_get(")):
    errors.append("GET /api/sched repond sans les horaires quand la memoire manque (au lieu d'une erreur)")

for e in errors:
    print("FAIL", e)
print("cablage de la programmation horaire :", "en echec" if errors else "ok")
sys.exit(1 if errors else 0)
