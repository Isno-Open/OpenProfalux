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
  - des routes /api/sched absentes, ou une lecture qui repond {} faute de memoire ;
  - une publication des horaires sans la liste complete (sched/list, le JSON de GET /api/sched pour le portail) ;
  - des annonces HA des horaires lancees en rafale, sans attendre que la precedente soit partie (mqtt_wait_drained) ;
  - un etat publie sans la generation de la copie qu'il decrit, ou un enregistrement qui ne compare pas la
    generation recue a la sienne sous le verrou des ecrivains ;
  - une publication des horaires perdue (memoire, file pleine) sans nouvel essai : l'echec n'arme pas
    sched_retry_failed, ou la boucle des volets ne consulte pas l'echeance (sched_retry_poll), ou l'echeance ne
    redemande pas la publication ;
  - des textes des horaires (liste, etat, annonces HA) fabriques par un arbre cJSON au lieu des redacteurs au fil
    de l'eau (sched_status_write, sched_state_write, sched_ha_switch_write) : environ 14 Ko d'un coup pour la liste ;
  - une graine de la simulation de presence pas chargee avant la tache, tiree hors de la source d'entropie du
    demarrage, oubliee par un calcul de l'heure du jour (tache, enregistrement, liste), lue ou ecrite hors de
    load_seed, ou qui sort dans un texte, un journal ou un autre fichier ; un sched_start apres wifi_bridge_init.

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
    """Le source sans ses commentaires : un appel mis en commentaire ne compte pas."""
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", src, flags=re.S))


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

# l'enregistrement (API, MQTT) passe par commit, controle plus bas ; commit et la restauration ecrivent d'abord
for sig, label in (("static sched_set_rc_t commit(", "l'enregistrement"), ("esp_err_t sched_import(", "la restauration")):
    b = body(task_src, sig)
    save, apply_ = b.find("save_nvs("), b.find("apply(")
    if save < 0 or apply_ < 0 or apply_ < save:
        errors.append(f"{label} applique les horaires avant de les ecrire en NVS")
    elif not re.search(r"if \(saved == ESP_OK\) \{? ?apply\(", b) and not re.search(r"if \(save_nvs\([^)]*\) != ESP_OK\) \{[^}]*return SCHED_SET_NOT_SAVED;\s*\}\s*apply\(", b):
        errors.append(f"{label} applique les horaires meme quand l'ecriture en NVS echoue")

# La sauvegarde se fait sous le verrou des volets (export_locked) : shutters_export_json, et la copie de « Revenir »
# avant une restauration. Les horaires y sont, sous leur cle BACKUP_KEY_SCHED.
export = body(shutters, "static char *export_locked(void)")
if "export_locked()" not in body(shutters, "char *shutters_export_json(void)"):
    errors.append("la sauvegarde ne passe pas par export_locked (horaires compris)")
if not re.search(r"if \(sched_export\(&h\) != 0\) return NULL;", export):
    errors.append("la sauvegarde n'exporte pas les horaires, ou part sans eux quand la memoire manque pour les ecrire")
if not re.search(r"if \(h && !cJSON_AddItemToObject\(root, BACKUP_KEY_SCHED, h\)\)", export):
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

# ── Horaires vers Home Assistant et le portail (sched_text.c, mqtt_rx.c) ──
bridge = (main / "mqtt_bridge.c").read_text(encoding="utf-8")
commit = body(task_src, "static sched_set_rc_t commit(")
if not commit or not (0 <= commit.find("save_nvs(") < commit.find("apply(") < commit.find("changed();")):
    errors.append("un changement d'horaires n'est pas ecrit en NVS, puis applique, puis annonce (commit)")
for sig, what in (("sched_set_rc_t sched_set_json(", "la liste entiere"), ("sched_set_rc_t sched_set_presence(", "la presence"),
                  ("sched_set_rc_t sched_set_program_on(", "un programme")):
    if "commit(" not in body(task_src, sig):
        errors.append(f"{what} ne passe pas par commit (ecrire, appliquer, annoncer)")
if "sched_check(&tmp[idx], shutters_target_kind(" not in body(task_src, "sched_set_rc_t sched_set_program_on("):
    errors.append("activer un programme par MQTT ne recontrole pas sa cible")
imp = body(task_src, "esp_err_t sched_import(")
if "changed();" not in imp:
    errors.append("une restauration ne republie pas les horaires (changed)")
init = body(shutters, "void shutters_init(void)")
if "sched_set_change_cb(on_sched_change);" not in init:
    errors.append("shutters_init n'abonne pas HA et le portail aux changements d'horaires")
msg = body(shutters, "void shutters_mqtt_on_message(")
for need, what in (("sched_set_json(body", "sched/set n'appelle pas sched_set_json (le meme chemin que l'API)"),
                   ("sched_set_presence(on == 1", "sched/presence/set n'appelle pas sched_set_presence"),
                   ("sched_set_program_on(idx, on == 1", "sched/program/<n>/set n'appelle pas sched_set_program_on"),
                   ("sched_switch_payload(data, len)", "les commandes ciblees ne passent pas par sched_switch_payload (regle testee)"),
                   ("sched_program_from_topic(topic", "le numero de programme n'est pas lu par sched_program_from_topic (regle testee)")):
    if need not in msg:
        errors.append(what)
pub = body(shutters, "static void publish_sched(")
if "sched_state_json(" not in pub or "pub_defer(OPF_ROOT SCHED_TOPIC_STATE" not in pub or "sched_label(" not in pub:
    errors.append("publish_sched ne publie pas l'etat (sched_state_json) ou les libelles (sched_label)")
# La liste complete (portail) : le JSON de GET /api/sched, par la MEME fonction (une seule definition du format),
# publiee a chaque publication de l'etat (demarrage, API, sched/set, interrupteurs, connexions locale et cloud).
if "if (!publish_sched_list(cloud_only)) ok = false;" not in pub:
    errors.append("publish_sched ne publie pas la liste complete des horaires (publish_sched_list) avec l'etat")
lst = body(shutters, "static bool publish_sched_list(bool cloud_only)")
if ("sched_status_json()" not in lst
        or "mqtt_pub_retained_direct(OPF_ROOT SCHED_TOPIC_LIST, list, cloud_only)" not in lst):
    errors.append("publish_sched_list ne publie pas sur sched/list le JSON de GET /api/sched (sched_status_json), "
                  "ou pas vers le seul cloud a sa reconnexion")
if "sched_status_json()" not in body(web, "static esp_err_t h_sched_get("):
    errors.append("GET /api/sched ne rend pas sched_status_json : deux definitions du format de la liste")
if 'pub_defer(topic, "", 1, 1);' not in pub:
    errors.append("un programme disparu garde son interrupteur HA (annonce non effacee)")
if "publish_sched(true, false);" not in body(shutters, "static void announce_all(void)"):
    errors.append("la connexion au broker local n'annonce pas les horaires a HA")
if "publish_sched(false, true);" not in body(shutters, "static void resync_all(void)"):
    errors.append("la connexion au cloud ne republie pas les horaires au portail")
if "publish_sched(true, false)" not in body(shutters, "static void bulk_task(void *arg)"):
    errors.append("un changement d'horaires n'est pas republie (bulk_task)")
# Les abonnements communs aux deux connexions (SUBS_COMMON, envoyes par subscribe_all au local et au cloud).
subs_at = bridge.find("static const char *const SUBS_COMMON[] = {")
subs_common = bridge[subs_at:bridge.find("};", subs_at)] if subs_at >= 0 else ""
for topic in ("SCHED_TOPIC_SET", "SCHED_TOPIC_PRESENCE_SET", "SCHED_TOPIC_PROGRAM"):
    if topic not in subs_common:
        errors.append(f"abonnement {topic} absent des abonnements communs (broker local et cloud)")
if 'TOPIC_BASE "/" SCHED_TOPIC_ROOT' not in body(bridge, "static void handle_incoming("):
    errors.append("les topics des horaires ne sont pas routes vers shutters")
if bridge.count("mqtt_rx_release(&s_rx_local)") < 3 or bridge.count("mqtt_rx_release(&s_rx_cloud)") < 3:
    errors.append("un message coupe n'est pas libere (fin, deconnexion, arret du client), local et cloud")
if "s_sched_announced = SCHED_MAX;" not in body(shutters, "static void announce_all(void)"):
    errors.append("une reconnexion locale n'efface pas toutes les places au-dela de la liste (effacement perdu)")
if not re.search(r"^#define MQTT_RX_MAX SCHED_STATUS_JSON_MAX\b", bridge, re.M) or bridge.count("MQTT_RX_MAX)") < 2:
    errors.append("la reception MQTT ne reassemble pas jusqu'a la longueur de sched/list (MQTT_RX_MAX = SCHED_STATUS_JSON_MAX) :"
                  " le portail ne pourrait pas renvoyer la liste telle quelle par sched/set")
if bridge.count("mqtt_rx_feed(") < 2:
    errors.append("un message en morceaux n'est pas reassemble (mqtt_rx_feed, local et cloud) : sched/set arriverait coupe")

# Ecrivains serialises (revue Codex de #171) : lire, modifier, ecrire d'un seul tenant, et jamais le verrou des volets
# en tenant celui des ecrivains (la restauration les prend dans l'autre ordre).
for sig in ("sched_set_rc_t sched_set_json(", "sched_set_rc_t sched_set_presence(", "sched_set_rc_t sched_set_program_on(", "esp_err_t sched_import("):
    b = body(task_src, sig)
    take, give, com = b.find("writer_take();"), b.rfind("writer_give();"), max(b.find("commit("), b.find("save_nvs("))
    if take < 0 or give < 0 or not (take < com < give):
        errors.append(f"{sig.split('(')[0].split()[-1]} ecrit les horaires hors du verrou des ecrivains")
    elif "shutters_target_kind(" in b[take:give]:
        errors.append(f"{sig.split('(')[0].split()[-1]} prend le verrou des volets en tenant celui des ecrivains (interblocage avec la restauration)")
pon = body(task_src, "sched_set_rc_t sched_set_program_on(")
if pon.find("sched_snapshot(", pon.find("writer_take();")) < 0:
    errors.append("sched_set_program_on ne relit pas la liste sous le verrou des ecrivains")

# Nouvel essai d'une publication perdue (regle testee dans sched_text.c, T19) : arme a l'echec, consulte par la
# boucle des volets, et l'echeance redemande la publication complete.
if "if (!ok) sched_publish_failed();" not in pub or pub.count("ok = false;") < 5:
    errors.append("publish_sched n'arme pas de nouvel essai quand l'etat, la liste ou une annonce HA se perd")
if "sched_publish_done();" not in pub:
    errors.append("une publication complete reussie ne solde pas le nouvel essai")
if "sched_retry_failed(&s_sched_retry" not in body(shutters, "static void sched_publish_failed(void)"):
    errors.append("un echec de publication des horaires n'arme pas sched_retry_failed")
poll = body(shutters, "static void sched_retry_poll(void) {")
if "sched_retry_due(&s_sched_retry" not in poll or "if (due) on_sched_change();" not in poll:
    errors.append("l'echeance du nouvel essai ne redemande pas la publication des horaires")
if "sched_retry_poll();" not in body(shutters, "static void tick_task(void *arg)"):
    errors.append("la boucle des volets (tick_task) ne consulte pas l'echeance du nouvel essai des horaires")
if not re.search(r"if \(st && !pub_defer\(OPF_ROOT SCHED_TOPIC_STATE", pub):
    errors.append("publish_sched ne voit pas l'etat perdu dans la file (pub_defer)")
lst_queued = body(shutters, "static bool publish_sched_list(bool cloud_only)")
if "return rc != MQTT_PUB_LOST;" not in lst_queued:
    errors.append("publish_sched_list ne dit pas que la liste s'est perdue (envoi)")

# Les textes des horaires s'ecrivent au fil de l'eau : plus d'arbre cJSON (14 Ko pour la liste de 16 programmes).
for src, sig, writer, what in ((task_src, "char *sched_status_json(void)", "sched_status_write(&s, js, len + 1)", "la liste (sched/list, GET /api/sched)"),
                               (shutters, "static char *sched_state_json(", "sched_state_write(progs, n, o, generation, js, len + 1)", "l'etat (sched/state)"),
                               (shutters, "static bool announce_sched_switch(", "sched_ha_switch_write(&sw, pl, len + 1)", "les annonces HA des horaires")):
    b = body(src, sig)
    if writer not in b or "cJSON_" in b:
        errors.append(f"{what} n'est pas ecrit par son redacteur au fil de l'eau, ou repasse par un arbre cJSON")
lst_body = body(shutters, "static bool publish_sched_list(bool cloud_only)")
if "pub_defer(" in lst_body or "strdup(" in lst_body:
    errors.append("publish_sched_list recopie la liste (file differee, file d'envoi) au lieu de la publier depuis son texte")

# Generation de la liste (SCHED_JSON_GENERATION, sched.h) : l'etat publie celle de la copie qu'il decrit, la meme
# que la liste publiee juste apres ; sched_set_json la compare sous le verrou des ecrivains (banc sched-list, T9).
if "int n = sched_snapshot(progs, &o, &gen);" not in pub or "sched_state_json(progs, n, &o, gen)" not in pub:
    errors.append("l'etat des horaires ne publie pas la generation de la copie qu'il decrit")
setj = body(task_src, "sched_set_rc_t sched_set_json(")
take, cmp_at, com = setj.find("writer_take();"), setj.find("if (gen != s_gen)"), setj.find("commit(")
if not (0 <= take < cmp_at < com):
    errors.append("sched_set_json ne compare pas la generation recue a la sienne sous le verrou des ecrivains, avant d'ecrire")

# Annonces HA des horaires une a une : chacune attend que la precedente soit partie et accusee (mesure du 2026-12-03 :
# lancees d'un coup, elles vidaient le tas). Le debut attend aussi les annonces des appareils, a la connexion.
loop_at = pub.find("for (int i = 0; announced && i < upto; i++)")
if loop_at < 0 or "mqtt_wait_drained(MQTT_DRAIN_WAIT_MS);" not in pub[loop_at:]:
    errors.append("les annonces HA des horaires partent en rafale, sans attendre que la precedente soit partie")
if "if (discovery) mqtt_wait_drained(MQTT_DRAIN_WAIT_MS);" not in pub:
    errors.append("publish_sched commence sans attendre que les annonces d'avant soient parties")

# Graine de la simulation de presence (issue #176, regle testee dans sched.c, T20) : chargee avant tout calcul de
# l'heure du jour, tiree a la source d'entropie du demarrage (les horaires demarrent avant le Wi-Fi), passee a chaque
# calcul de l'heure du jour, et jamais ecrite ailleurs qu'en NVS (ni API, ni MQTT, ni sauvegarde, ni journal).
task_code = code(task_src)
seed_fn = body(task_code, "static void load_seed(void)")
start_fn = body(task_code, "void sched_start(void)")
if not seed_fn or not (0 <= start_fn.find("load_seed();") < start_fn.find("xTaskCreate(")):
    errors.append("sched_start ne charge pas la graine (load_seed) avant de lancer la tache")
enable, fill, disable = (seed_fn.find("bootloader_random_enable();"), seed_fn.find("esp_fill_random(s_seed.bytes"),
                         seed_fn.find("bootloader_random_disable();"))
if not (0 <= enable < fill < disable):
    errors.append("la graine n'est pas tiree pendant que la source d'entropie du demarrage est allumee "
                  "(bootloader_random_enable, esp_fill_random, bootloader_random_disable) : avant le Wi-Fi, "
                  "le generateur n'est que pseudo-aleatoire")
if "nvs_get_blob(h, NVS_KEY_SEED" not in seed_fn or "nvs_set_blob(h, NVS_KEY_SEED" not in seed_fn:
    errors.append("la graine n'est pas relue puis gardee en NVS (load_seed)")
rest = task_code.replace(seed_fn, "")
if rest.count("NVS_KEY_SEED") != 1 or re.search(r"\bs_seed\s*=|s_seed\.bytes", rest):
    errors.append("la graine est lue ou ecrite hors de load_seed (cle NVS_KEY_SEED, s_seed)")
for sig, call, what in (("static void task(void *arg)", r"sched_due\([^;]*&s_seed\b", "la tache (sched_due)"),
                        ("static void task(void *arg)", r"sched_minute_for\([^;]*&s_seed\b", "la tache (heure du journal)"),
                        ("static void apply(", r"sched_carry_last\([^;]*&s_seed\b", "l'enregistrement (sched_carry_last)"),
                        ("size_t sched_status_write(", r"sched_minute_for\([^;]*&s->seed\b", "la liste (heure du jour)"),
                        ("size_t sched_status_write(", r"sched_next\([^;]*&s->seed\b", "la liste (prochain)")):
    if not re.search(call, body(task_code, sig)):
        errors.append(f"{what} ne calcule pas l'heure avec la graine du boitier")
status_fn = body(task_code, "char *sched_status_json(void)")
locked, copied, unlocked = (status_fn.find("xSemaphoreTake(s_mtx"), status_fn.find("s.seed = s_seed;"),
                            status_fn.find("xSemaphoreGive(s_mtx)"))
if not (0 <= locked < copied < unlocked):
    errors.append("la liste (sched_status_json) ne recoit pas la graine du boitier")
seed_word = re.compile(r"\bs_seed\b|[.>]seed\b")
for line in task_src.splitlines():
    if seed_word.search(line) and re.search(r"json_out_|cJSON_|ESP_LOG|printf\(", line):
        errors.append(f"la graine sort dans un texte ou un journal : {line.strip()}")
for name in ("sched_text.c", "shutters.c", "web_ui.c", "mqtt_bridge.c"):
    if seed_word.search((main / name).read_text(encoding="utf-8")):
        errors.append(f"la graine est lue dans {name} : elle ne doit pas sortir de sched_task.c")
app_code = body(code(boot), "void app_main(void)")
start_at, wifi_at = app_code.find("sched_start();"), app_code.find("wifi_bridge_init();")
if not (0 <= start_at < wifi_at):
    errors.append("sched_start ne vient pas avant wifi_bridge_init : la source d'entropie du demarrage doit etre "
                  "coupee avant la radio")

for e in errors:
    print("FAIL", e)
print("cablage de la programmation horaire :", "en echec" if errors else "ok")
sys.exit(1 if errors else 0)
