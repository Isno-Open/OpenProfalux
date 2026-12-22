#!/usr/bin/env bash
# Temoins de mutation de la LED d'etat : chaque defaut ci-dessous est injecte dans une COPIE du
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

fresh() {   # une copie neuve de firmware/main et de tools/gen_board.py
  rm -rf "$work/main" "$work/gen_board.py"
  cp -r "$root/firmware/main" "$work/main"
  cp "$root/tools/gen_board.py" "$work/gen_board.py"
}

bench() {   # le banc sur l'hote, compile sur la copie
  python3 "$root/tools/gen_board.py" "$root/boards/isno-super.json" "$work/board_pins.h" "$root/boards/mikrobus/oled-c.json"
  cc -std=gnu11 -Wall -Wextra -I "$work/main" -I "$work" \
     "$here/main/test_main.c" "$work/main/status_led.c" -o "$work/bench" && "$work/bench" >/dev/null
}
wiring() { python3 "$here/check_wiring.py" "$work/main" >/dev/null; }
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

# L'eclat de reception : la regle (banc), puis l'APPEL et sa consommation (cablage).
fresh; mutate "$work/main/status_led.c" "    if (status != STATUS_WIFI_CONNECTED) {
        return false;" "    if (false) {
        return false;"
expect_fail "eclat montre hors bleu fixe" bench
fresh; mutate "$work/main/status_led.c" "    if (rx && !f->guarded) {" "    if (rx) {"
expect_fail "eclat sans fenetre de garde (guirlande)" bench
fresh; mutate "$work/main/status_led.c" "    return f->guarded && now_ms - f->start_ms < STATUS_LED_RX_DIP_MS;" "    return f->guarded;"
expect_fail "creux qui ne rend pas le bleu fixe avant la fin de la garde" bench
fresh; mutate "$work/main/status_led.c" "    if (f->guarded && now_ms - f->start_ms >= STATUS_LED_RX_GUARD_MS) {" "    if (false) {"
expect_fail "garde qui n'expire jamais (un seul eclat par demarrage)" bench
fresh; mutate "$work/main/shutters.c" "        status_led_rx_flash();
        int slot = s_rfhead;" "        int slot = s_rfhead;"
expect_fail "trame confirmee sans demander l'eclat (appel retire de shutters_on_rx)" wiring
fresh; mutate "$work/main/shutters.c" "        status_led_rx_flash();
        int slot = s_rfhead;" "        int slot = s_rfhead;"
mutate "$work/main/shutters.c" "    LOCK();
    char shex[SH_SERIAL_LEN];" "    status_led_rx_flash();
    LOCK();
    char shex[SH_SERIAL_LEN];"
expect_fail "eclat a chaque repetition au lieu de chaque nouvel appui" wiring
fresh; mutate "$work/main/main.c" "    status_led_start();" "    status_led_start(); status_led_rx_flash();"
expect_fail "eclat demande hors de shutters_on_rx" wiring
fresh; mutate "$work/main/status_led_target.c" "        bool rx = atomic_exchange(&s_rx_pending, false);" "        bool rx = false;"
expect_fail "demande d'eclat jamais consommee par la tache" wiring
fresh; mutate "$work/main/status_led_target.c" "        status_led_color_t color = dip ? STATUS_LED_COLOR_OFF" "        status_led_color_t color = false ? STATUS_LED_COLOR_OFF"
expect_fail "creux decide mais jamais montre" wiring
fresh; mutate "$work/main/status_led_target.c" "    atomic_store(&s_rx_pending, true);" "    (void)0;"
expect_fail "status_led_rx_flash qui ne pose rien" wiring

exit $fail
