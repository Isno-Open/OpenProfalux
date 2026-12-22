#!/usr/bin/env bash
# Temoins de mutation de la trame isolee (#195) : chaque defaut est injecte dans une COPIE de
# firmware/main, et run.sh doit ECHOUER dessus. Rend 1 si une mutation passe inapercue, ou si un
# motif n'est plus trouve (le temoin serait vide : a mettre a jour avec le code).
#
#   firmware/test/rx-confirm/mutations.sh
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
fail=0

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
fresh() {   # une copie neuve de ce que run.sh lit
  rm -rf "$work/r"; mkdir -p "$work/r/firmware"
  cp -r "$root/firmware/main" "$work/r/firmware/main"
}
bench() { "$here/run.sh" "$work/r" >/dev/null 2>&1; }
expect_fail() {
  if bench; then echo "FAIL temoin : $1, passe inapercu"; fail=1; else echo "ok   temoin : $1, vu"; fi
}
m="$work/r/firmware/main"

fresh
if ! bench; then echo "FAIL : le banc echoue deja sur la copie non mutee"; exit 1; fi

# Les appels retires un a un (revue de la PR #196, point 3).
fresh; mutate "$m/radio.c" "            rx_accept_t verdict = rx_accept(kc, &lone[r], mine ? bits : NULL, n, rssi, mine && known,
                                            now_us, lone_bits, &lone_rssi);" "            rx_accept_t verdict = (mine && rx_confirm_push(kc, bits, n, now_us)) ? RXA_CONFIRMED : RXA_NONE;
            (void)known; (void)lone; (void)lone_bits;"
expect_fail "rx_task sans rx_accept (retour a la seule paire)"
fresh; mutate "$m/radio.c" "        rx_confirm_t *c = (frame && !keeloq) ? &s_conf[radio][dec] : NULL;" "        rx_confirm_t *c = frame ? &s_conf[radio][dec] : NULL;"
expect_fail "trame KeeLoq poussee deux fois (paire directe en plus de rx_accept)"
fresh; mutate "$m/radio.c" "                if (s_cb) deliver(lone_bits, lone_rssi);" ""
expect_fail "trame isolee jamais livree par rx_task"
fresh; mutate "$m/radio.c" "                s_rx_radio = r; delivered = true;
                if (s_cb) deliver(lone_bits, lone_rssi);" "                delivered = true;
                if (s_cb) deliver(lone_bits, lone_rssi);"
expect_fail "trame isolee livree sans retenir sa radio (ecran)"
fresh; mutate "$m/radio.c" "        const bool known = keeloq && known_fn && known_fn(lsb(bits, 32, 28));" "        const bool known = false; (void)known_fn;"
expect_fail "rx_task sans demander si la telecommande est connue"
fresh; mutate "$m/radio.c" "void radio_set_known_serial(radio_known_serial_fn_t fn) { s_known = fn; }" "void radio_set_known_serial(radio_known_serial_fn_t fn) { (void)fn; }"
expect_fail "rappel des telecommandes connues jamais range"
fresh; mutate "$m/shutters.c" "    radio_set_known_serial(known_remote_serial);   /* trame isolee d'une telecommande connue (murales Eveno) */" ""
expect_fail "shutters_init sans radio_set_known_serial"
fresh; mutate "$m/shutters.c" "    bool known = !ignored(shex) && shutters_heard_serial_used(serial);" "    bool known = shutters_heard_serial_used(serial); (void)shex;"
expect_fail "telecommande ignoree tenue pour connue"

# La decision elle-meme (rx_confirm.c).
fresh; mutate "$m/rx_confirm.c" "    return ones == 1;" "    return ones >= 1;"
expect_fail "plusieurs bits de bouton acceptes"
fresh; mutate "$m/rx_confirm.c" "    if (rx_confirm_single(bits, n, known)) {" "    if (n >= RXC_FULL_BITS) {"
expect_fail "trame isolee d'une telecommande inconnue mise en attente"
fresh; mutate "$m/rx_confirm.c" "        bool same_remote = frame && memcmp(bits + SERIAL_FROM, l->bits + SERIAL_FROM, SERIAL_BITS) == 0;" "        bool same_remote = false;"
expect_fail "trame abimee livree quand la meme telecommande reparle"
fresh; mutate "$m/rx_confirm.c" "        } else if (frame || age >= RXC_LONE_HOLD_US) {" "        } else {"
expect_fail "trame isolee livree sans attendre de rester seule"
fresh; mutate "$m/rx_confirm.c" "    if (age <= RXC_WINDOW_MAX_US) {" "    if (true) {"
expect_fail "trame en attente livree en retard apres une longue pause"
fresh; mutate "$m/rx_confirm.c" "        r = RXA_LONE;
    }
    l->bits[0] = 0;" "        r = RXA_LONE;
    }"
expect_fail "trame isolee livree plusieurs fois"
fresh; mutate "$m/rx_confirm.c" "    bool in_burst = same_burst_remote && burst_age <= RXC_LONE_HOLD_US;" "    bool in_burst = false;"
expect_fail "copie abimee apres une paire livree comme un appui de plus"
fresh; mutate "$m/rx_confirm.c" "            if (!repeat) {" "            if (false) {"
expect_fail "deux trames differentes de la meme telecommande : la 2e livree seule (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "        if (same_remote && !repeat && age >= RXC_LONE_HOLD_US) {" "        if (false) {"
expect_fail "appui echu pendant la fenetre efface par l'appui suivant (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "    if (in_burst || late_copy) { l->burst_us = now_us; return r; }" "    if (in_burst) { (void)late_copy; l->burst_us = now_us; return r; }"
expect_fail "copie abimee tardive (reception clairsemee) livree comme un appui (revue Codex)"
fresh; mutate "$m/rx_confirm.h" "#define RXC_COPY_MAX_FLIPS 4" "#define RXC_COPY_MAX_FLIPS 5"
expect_fail "seuil de copie abimee elargi (un vrai appui pris pour une copie)"
fresh; mutate "$m/rx_confirm.c" "                  && hop_flips(bits, l->burst) <= RXC_COPY_MAX_FLIPS;" "                  ;"
expect_fail "toute trame tardive de la meme telecommande prise pour une copie"

exit "$fail"
