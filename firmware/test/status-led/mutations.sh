#!/usr/bin/env bash
# Temoins de mutation de la LED d'etat et du retour au launcher par appui long : chaque defaut ci-dessous est injecte dans une COPIE du
# code, et le banc ou le controle qui le garde doit ECHOUER. Un controle qui ne sait pas echouer ne
# prouve rien. Rend 1 si une mutation passe inapercue, ou si un motif n'est plus trouve (le temoin
# serait alors vide : a mettre a jour avec le code).
#
#   firmware/test/status-led/mutations.sh        (depuis n'importe ou)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
fail=0

# Remplace exactement une occurrence de $2 par $3 dans le fichier $1 (copie), sinon echoue.
mutate() {
  python3 - "$1" "$2" "$3" <<'PY'
import sys
p, old, new = sys.argv[1:4]
s = open(p, encoding="utf-8").read()
if s.count(old) != 1:
    sys.exit(f"motif trouve {s.count(old)} fois dans {p} : temoin a mettre a jour\n  {old}")
open(p, "w", encoding="utf-8").write(s.replace(old, new))
PY
}

fresh() {   # une copie neuve de firmware/main, de la vue OTA et de tools/gen_board.py
  rm -rf "$work/main" "$work/ui" "$work/gen_board.py"
  cp -r "$root/firmware/main" "$work/main"
  mkdir -p "$work/ui/src/views" && cp "$root/ui/src/views/OtaView.vue" "$work/ui/src/views/"
  cp "$root/tools/gen_board.py" "$work/gen_board.py"
}

bench() {   # le banc sur l'hote, compile sur la copie
  python3 "$root/tools/gen_board.py" "$root/boards/isno-super.json" "$work/board_pins.h"
  cc -std=gnu11 -Wall -Wextra -I "$work/main" -I "$work" \
     "$here/main/test_main.c" "$work/main/status_led.c" "$work/main/button_hold.c" -o "$work/bench" && "$work/bench" >/dev/null
}
wiring() { python3 "$here/check_wiring.py" "$work/main" "$work/ui" >/dev/null; }
header() { python3 "$here/check_board_header.py" "$work/gen_board.py" >/dev/null; }

# expect_fail <description> <controle> : le controle doit echouer sur la copie mutee.
expect_fail() {
  if "$2"; then echo "FAIL temoin : $1, passe inapercu"; fail=1; else echo "ok   temoin : $1, vu"; fi
}

# Polarite inversee, dans la decision puis dans la generation.
fresh; mutate "$work/main/status_led.c" "return active_high ? on : duty_full - on;" "return active_high ? duty_full - on : on;"
expect_fail "polarite inversee dans status_led_duty" bench
fresh; mutate "$work/gen_board.py" '(1 if ui.get("led_active_high", True) else 0)' '(0 if ui.get("led_active_high", True) else 1)'
expect_fail "polarite inversee par gen_board.py" header

# Etat fige : la decision ne suit plus le lien, puis le Wi-Fi ne le dit plus a la LED.
fresh; mutate "$work/main/status_led.c" "case STATUS_LINK_SETUP_AP:   return STATUS_WIFI_SETUP_AP;" "case STATUS_LINK_SETUP_AP:   return STATUS_WIFI_UNCONFIGURED;"
expect_fail "point d'acces montre comme non configure" bench
fresh; mutate "$work/main/status_led.c" "[STATUS_WIFI_CONNECTING]   = { STATUS_LED_COLOR_BLUE,    STATUS_LED_BLINK }," "[STATUS_WIFI_CONNECTING]   = { STATUS_LED_COLOR_BLUE,    STATUS_LED_STEADY },"
expect_fail "connexion figee en bleu fixe" bench
fresh; mutate "$work/main/wifi_bridge.c" "        status_led_set_wifi(STATUS_LINK_CONNECTED);" "        (void)0;"
expect_fail "adresse obtenue sans le dire a la LED" wiring
fresh; mutate "$work/main/wifi_bridge.c" "    status_led_set_wifi(STATUS_LINK_SETUP_AP);" "    (void)0;"
expect_fail "point d'acces leve sans le dire a la LED" wiring
fresh; mutate "$work/main/wifi_bridge.c" "        status_led_set_wifi(STATUS_LINK_CONNECTING);   /* lien perdu, qui se retente */" "        (void)0;"
expect_fail "lien perdu sans le dire a la LED" wiring
fresh; mutate "$work/main/main.c" "    status_led_start();" "    (void)0;"
expect_fail "tache de la LED jamais lancee" wiring
fresh; mutate "$work/main/main.c" "    status_led_init();
    log_ring_init();" "    log_ring_init();"
expect_fail "LED prise tard (le rouge de R92 reste au demarrage)" wiring

# Broche oubliee, dans la generation puis dans le pilote.
fresh; mutate "$work/gen_board.py" '% (c.upper(), pins[c]) for c in LED_RGB_CHANNELS]' '% (c.upper(), pins[c] if c != LED_CHANNEL_GREEN else -1) for c in LED_RGB_CHANNELS]'
expect_fail "canal vert engendre sans sa broche" header
fresh; mutate "$work/gen_board.py" '    if len(set(pins.values())) != len(LED_RGB_CHANNELS):' '    if False:'
expect_fail "deux canaux sur la meme broche acceptes" header
fresh; mutate "$work/main/status_led_target.c" "    [STATUS_LED_CH_GREEN] = LED_PIN_GREEN," "    [STATUS_LED_CH_GREEN] = -1,"
expect_fail "pilote sans le canal vert" wiring

# Un second pilote sur les broches de la LED.
fresh; mutate "$work/main/main.c" "    status_led_start();" "    status_led_start(); gpio_set_level(LED_PIN_RED, 0);"
expect_fail "une broche de la LED touchee hors du pilote" wiring

# Retour au launcher par appui long : la decision, puis son cablage.
fresh; mutate "$work/main/button_hold.c" "    if (!h->armed) {" "    if (false) {"
expect_fail "bouton bloque a la masse compte comme un appui" bench
fresh; mutate "$work/main/button_hold.c" "    if (h->lows == 0) {" "    if (true) {"
expect_fail "duree de l'appui jamais comptee (retour impossible)" bench
fresh; mutate "$work/main/button_hold.c" "    h->phase = BUTTON_PHASE_DONE;
    return BUTTON_HOLD_RESTART;" "    return BUTTON_HOLD_RESTART;"
expect_fail "redemarrage demande en boucle" bench
fresh; mutate "$work/main/status_led.c" "    if (ret == STATUS_RETURN_HOLDING) {" "    if (false) {"
expect_fail "appui long invisible sur la LED (etat fige sur le Wi-Fi)" bench
fresh; mutate "$work/main/main.c" "    launcher_return_start();" "    (void)0;"
expect_fail "bouton jamais ecoute" wiring
fresh; mutate "$work/main/launcher_return.c" "    esp_err_t err = esp_partition_erase_range(note, 0, note->size);" "    esp_err_t err = ESP_OK;"
expect_fail "redemarrage sans effacer la note du launcher" wiring
fresh; mutate "$work/main/launcher_return.c" "    if (!launcher_return_available()) {" "    if (false) {"
expect_fail "ecoute du bouton sans launcher" wiring
fresh; mutate "$work/main/launcher_return.c" "    if (note == NULL) {" "    if (false) {"
expect_fail "effacement tente sans note du launcher" wiring
fresh; mutate "$work/main/launcher_return.c" "#if BOARD_IS_ISNO" "#if 1"
expect_fail "launcher cherche sur une carte qui ne se declare pas ISNO" wiring
fresh; mutate "$work/main/launcher_return.c" "        status_led_set_return(led_for(st));" "        (void)0;"
expect_fail "appui long non montre par la tache du bouton" wiring
fresh; mutate "$work/main/status_led.c" "    if (ret == STATUS_RETURN_ACCEPTED) {" "    if (false) {"
expect_fail "retour accepte invisible (« relache » jamais montre)" bench

# Redemarrer SANS attendre le relachement : GPIO0 est la broche d'amorcage, doigt pose la Super part
# en mode telechargement (carte 2, 2026-12-19). Refuse dans la decision comme dans la tache.
fresh; mutate "$work/main/button_hold.c" "    if (low) {
        h->highs = 0;" "    if (false) {
        h->highs = 0;"
expect_fail "decision : redemarrage doigt pose" bench
fresh; mutate "$work/main/button_hold.c" "            return BUTTON_HOLD_STUCK;" "            h->phase = BUTTON_PHASE_DONE; return BUTTON_HOLD_RESTART;"
expect_fail "decision : bouton bloque 30 s, redemarrage doigt pose" bench
fresh; mutate "$work/main/button_hold.c" "    if ((uint32_t)(now_ms - h->up_ms) < BUTTON_HOLD_SETTLE_MS) {" "    if (false) {"
expect_fail "decision : redemarrage sans les 100 ms apres le relachement" bench
fresh; mutate "$work/main/button_hold.h" "#define BUTTON_HOLD_DEBOUNCE     3u" "#define BUTTON_HOLD_DEBOUNCE     1u"
expect_fail "decision : un rebond pris pour un relachement" bench
fresh; mutate "$work/main/launcher_return.c" "    ESP_LOGW(TAG, \"appui long : note effacee, relacher le bouton pour revenir au launcher ISNO\");" "    ESP_LOGW(TAG, \"appui long : note effacee\"); esp_restart();"
expect_fail "tache : redemarrage juste apres l'effacement, sans attendre le relachement" wiring
fresh; mutate "$work/main/launcher_return.c" "        } else if (st == BUTTON_HOLD_RESTART) {" "        } else if (st == BUTTON_HOLD_RETURN || st == BUTTON_HOLD_RESTART) {"
expect_fail "tache : redemarrage des la fin des 3 s" wiring
fresh; mutate "$work/main/launcher_return.c" "(esp_partition_subtype_t)LAUNCHER_BOOT_NOTE_SUBTYPE, NULL);" "ESP_PARTITION_SUBTYPE_ANY, NULL);"
expect_fail "note cherchee sans son sous-type (premiere partition de donnees venue)" wiring

# Le retour au launcher par la page web.
fresh; mutate "$work/main/web_ui.c" "    if (s_launcher)
        reg(s, \"/api/launcher/return\", HTTP_POST, h_launcher_return);" "    reg(s, \"/api/launcher/return\", HTTP_POST, h_launcher_return);"
expect_fail "page : route ouverte sans lchr_boot" wiring
fresh; mutate "$work/main/web_ui.c" "rb.previous, s_launcher ? 1 : 0);" "rb.previous, 1);"
expect_fail "page : launcher annonce a l'interface sans lchr_boot" wiring
fresh; mutate "$work/ui/src/views/OtaView.vue" "isFlagOn(status.value?.launcher, false)" "isFlagOn(status.value?.launcher, true)"
expect_fail "page : bouton montre quand le statut ne dit rien du launcher" wiring
fresh; mutate "$work/ui/src/views/OtaView.vue" '<template v-if="hasLauncher">' '<template v-if="true">'
expect_fail "page : bouton montre sans lchr_boot" wiring
fresh; mutate "$work/main/web_ui.c" "    if (!launcher_return_erase()) {" "    if (false) {"
expect_fail "page : appel de la fonction commune retire (redemarrage sans effacement)" wiring
fresh; mutate "$work/main/web_ui.c" "    if (!launcher_return_erase()) {" "    if (esp_partition_erase_range(esp_partition_find_first(ESP_PARTITION_TYPE_DATA, LAUNCHER_BOOT_NOTE_SUBTYPE, NULL), 0, 4096) != ESP_OK) {"
expect_fail "page : effacement recopie au lieu de la fonction commune" wiring
fresh; mutate "$work/main/web_ui.c" "    httpd_resp_sendstr(r, \"{\\\"ok\\\":1}\");
    vTaskDelay(pdMS_TO_TICKS(LAUNCHER_RETURN_RESTART_MS));
    esp_restart();" "    esp_restart();
    httpd_resp_sendstr(r, \"{\\\"ok\\\":1}\");"
expect_fail "page : redemarrage avant la reponse" wiring
fresh; mutate "$work/main/web_ui.c" "    vTaskDelay(pdMS_TO_TICKS(LAUNCHER_RETURN_RESTART_MS));
    esp_restart();" "    esp_restart();"
expect_fail "page : redemarrage sans laisser partir la reponse" wiring

exit $fail
