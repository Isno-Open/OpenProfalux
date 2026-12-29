#!/usr/bin/env python3
"""Une carte livree avec ISNO Launcher n'a qu'un emplacement de firmware, et sa partition de fichiers a un autre nom.
Ce controle lit le code et refuse :
  - une entree de mise a jour (envoi, telechargement) qui ne verifie plus ota_by_launcher avant de reserver ;
  - une version de GitHub annoncee, ou un ordre « Installer » suivi, sur une telle carte ;
  - un nom de partition de fichiers ecrit dans le code.

  python3 check_wiring.py [racine firmware/main]      (par defaut : ../../main)
"""
import pathlib, sys

main = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent / "../../main")
read = lambda name: (main / name).read_text(encoding="utf8")


def first_lines(src: str, signature: str, until: str) -> str:
    """Le debut de la fonction, jusqu'a la premiere action a proteger."""
    start = src.find(signature)
    end = src.find(until, start)
    return src[start:end] if 0 <= start < end else ""


ota, shutters, web, launcher = read("ota.c"), read("shutters.c"), read("web_ui.c"), read("launcher_update.c")
GUARD = "if (ota_by_launcher())"
CHECKS = [
    ("envoi d'un fichier", GUARD in first_lines(ota, "esp_err_t ota_upload_begin(size_t total_bytes)\n{", "ota_claim()")),
    ("telechargement en tache", GUARD in first_lines(ota, "bool ota_pull_async(const char *url) {", "ota_claim()")),
    ("telechargement direct", GUARD in first_lines(ota, "esp_err_t ota_pull_from_url(const char *url)\n{", "ota_claim()")),
    ("verification GitHub", "if (ota_by_launcher() && !launcher_update_offered())" in first_lines(shutters, "static bool update_check_spawn(void) {", "xTaskCreate(")),
    ("ordre Installer", GUARD in first_lines(shutters, "static void update_install(void) {", "ha_install_decide(")),
    ("la demande au launcher precede le refus", "if (!ota_ask_launcher())" in first_lines(shutters, "static void update_install(void) {", "ha_install_decide(")),
    ("la demande avant l'effacement de la note", 0 <= launcher.find("nvs_set_str(h, LAUNCHER_UPDATE_KEY_SLUG, slug)") < launcher.find("esp_partition_erase_range(note")),
    ("un launcher anterieur n'est pas sollicite", "!launcher_update_offered()) return ESP_ERR_NOT_SUPPORTED;" in launcher),
    ("la page le sait", "ota_by_launcher() ? 1 : 0" in web and '\\"launcher\\":%d' in web),
    ("partition de fichiers par son type", ".partition_label = shutters_spiffs_label()" in shutters
     and "esp_spiffs_info(shutters_spiffs_label()" in web
     and "ESP_PARTITION_SUBTYPE_DATA_SPIFFS, NULL)" in shutters),
]
bad = [name for name, ok in CHECKS if not ok]
for name in bad:
    print("ECHEC :", name)
if bad:
    sys.exit(1)
print("carte du launcher : %d controles ok" % len(CHECKS))
