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
fresh; mutate "$m/radio.c" "            unsigned verdict = rx_accept(kc, &lone[r], mine ? bits : NULL, n, rssi, mine && known,
                                         now_us, lone_bits, &lone_rssi);" "            unsigned verdict = (mine && rx_confirm_push(kc, bits, n, now_us)) ? RXA_CONFIRMED : RXA_NONE;
            (void)known; (void)lone; (void)lone_bits;"
expect_fail "rx_task sans rx_accept (retour a la seule paire)"
fresh; mutate "$m/radio.c" "        rx_confirm_t *c = (frame && !keeloq) ? &s_conf[radio][dec] : NULL;" "        rx_confirm_t *c = frame ? &s_conf[radio][dec] : NULL;"
expect_fail "trame KeeLoq poussee deux fois (paire directe en plus de rx_accept)"
fresh; mutate "$m/radio.c" "                if (s_cb) deliver(lone_bits, lone_rssi);" ""
expect_fail "trame isolee jamais livree par rx_task"
fresh; mutate "$m/radio.c" "                s_rx_radio = r; delivered = true;
                s_rx_press_us = lone[r].lone_us;" "                delivered = true;
                s_rx_press_us = lone[r].lone_us;"
expect_fail "trame isolee livree sans retenir sa radio (ecran)"
fresh; mutate "$m/radio.c" "        const bool known = keeloq && known_fn && known_fn(lsb(bits, 32, 28));" "        const bool known = false; (void)known_fn;"
expect_fail "rx_task sans demander si la telecommande est connue"
fresh; mutate "$m/radio.c" "void radio_set_known_serial(radio_known_serial_fn_t fn) { s_known = fn; }" "void radio_set_known_serial(radio_known_serial_fn_t fn) { (void)fn; }"
expect_fail "rappel des telecommandes connues jamais range"
fresh; mutate "$m/shutters.c" "    radio_set_known_serial(known_remote_serial);   /* trame isolee d'une telecommande connue (murales Eveno) */" ""
expect_fail "shutters_init sans radio_set_known_serial"
fresh; mutate "$m/shutters.c" "    bool known = !ignored(shex) && shutters_heard_serial_used(serial);" "    bool known = shutters_heard_serial_used(serial); (void)shex;"
expect_fail "telecommande ignoree tenue pour connue"

fresh; mutate "$m/radio.c" "    s_take_gen++;" "    (void)0;"
expect_fail "radio_take ne signale pas la prise de la radio (revue Codex)"
fresh; mutate "$m/radio.c" "            for (int r = 0; r < CC1101_COUNT; r++) rx_lone_drop_held(&lone[r]);" "            (void)0;"
expect_fail "rx_task garde l'appui en attente apres un ordre de la carte (revue Codex)"

fresh; mutate "$m/radio.c" "            if (verdict & RXA_CONFIRMED) {" "            else if (verdict & RXA_CONFIRMED) {"
expect_fail "rx_task ne livre qu'un des deux verdicts venus ensemble (revue Codex)"

# La decision elle-meme (rx_confirm.c).
fresh; mutate "$m/rx_confirm.c" "    return ones == 1;" "    return ones >= 1;"
expect_fail "plusieurs bits de bouton acceptes"
fresh; mutate "$m/rx_confirm.c" "        } else if (rx_confirm_single(bits, n, known)) {" "        } else if (n >= RXC_FULL_BITS) {"
expect_fail "trame isolee d'une telecommande inconnue mise en attente"
fresh; mutate "$m/rx_confirm.c" "    rx_remote_t *me = frame ? remote_find(l, bits) : NULL;" "    rx_remote_t *me = NULL;"
expect_fail "trame abimee livree quand la meme telecommande reparle"
fresh; mutate "$m/rx_confirm.c" "        if (m->bits[0] && now_us - m->since_us >= RXC_LONE_HOLD_US)" "        if (m->bits[0])"
expect_fail "trame isolee livree sans attendre de rester seule"
fresh; mutate "$m/rx_confirm.c" "    if (age <= RXC_WINDOW_MAX_US) {" "    if (true) {"
expect_fail "trame en attente livree en retard apres une longue pause"
fresh; mutate "$m/rx_confirm.c" "    }
    m->bits[0] = 0;
}" "    }
}"
expect_fail "trame isolee livree plusieurs fois"
fresh; mutate "$m/rx_confirm.c" "        bool in_burst = burst_age >= 0 && burst_age < RXC_LONE_HOLD_US;" "        bool in_burst = false;"
expect_fail "copie abimee apres une paire livree comme un appui de plus"
fresh; mutate "$m/rx_confirm.c" "            if (!repeat) burst_note(me, bits, now_us);" "            (void)0;"
expect_fail "deux trames differentes de la meme telecommande : la 2e livree seule (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "        if (!repeat && !copy && age >= RXC_LONE_HOLD_US) {" "        if (false) {"
expect_fail "appui echu pendant la fenetre efface par l'appui suivant (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "        bool late_copy = burst_age >= 0 && burst_age <= RXC_WINDOW_MAX_US" "        bool late_copy = false && burst_age <= RXC_WINDOW_MAX_US"
expect_fail "copie abimee tardive (reception clairsemee) livree comme un appui (revue Codex)"
fresh; mutate "$m/rx_confirm.h" "#define RXC_COPY_MAX_FLIPS 4" "#define RXC_COPY_MAX_FLIPS 5"
expect_fail "seuil de copie abimee elargi (un vrai appui pris pour une copie)"
fresh; mutate "$m/rx_confirm.c" "                      && hop_flips(bits, me->burst) <= RXC_COPY_MAX_FLIPS;" "                      ;"
expect_fail "toute trame tardive de la meme telecommande prise pour une copie"
fresh; mutate "$m/rx_confirm.c" "    for (int i = 0; i < RXC_LONE_REMOTES; i++) l->remote[i].bits[0] = 0;" "    (void)l;"
expect_fail "rx_lone_drop_held n'abandonne rien"
fresh; mutate "$m/rx_confirm.c" "        if (m->bits[0] && now_us - m->since_us >= RXC_LONE_HOLD_US)" "        if (m->bits[0] && (frame || now_us - m->since_us >= RXC_LONE_HOLD_US))"
expect_fail "une autre telecommande libere l'attente avant l'echeance (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "        if (m->bits[0] && now_us - m->since_us >= RXC_LONE_HOLD_US)" "        if (frame && m->bits[0] && now_us - m->since_us >= RXC_LONE_HOLD_US)"
expect_fail "attente jamais livree sans trame"
fresh; mutate "$m/rx_confirm.c" "        r |= RXA_CONFIRMED;" "        return RXA_CONFIRMED;"
expect_fail "une paire confirmee retient les attentes echues (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "        } else if (known) {" "        } else if (false) {"
expect_fail "premiere trame de 64 bits sans rafale : la suivante abimee livree seule (revue Codex)"

fresh; mutate "$m/rx_confirm.c" "        burst_note(m, m->bits, m->since_us);" "        (void)0;"
expect_fail "repetition abimee tardive d'un appui livre seul, livree comme un appui de plus (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "    while (at > 0 && l->due[at - 1].since_us > m->since_us) { l->due[at] = l->due[at - 1]; at--; }" "    (void)0;"
expect_fail "appuis echus ensemble livres dans l'ordre des cases, pas des appuis (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "    l->ndue = 0;" "    (void)0;"
expect_fail "un ordre de la carte laisse des appuis dans la file"
fresh; mutate "$m/radio.c" "            for (bool more = verdict & RXA_LONE; more; more = rx_lone_next(&lone[r], lone_bits, &lone_rssi)) {" "            if (verdict & RXA_LONE) {"
expect_fail "rx_task ne vide pas la file avant la trame confirmee"

fresh; mutate "$m/rx_confirm.c" "        bool copy = hop_flips(bits, me->bits) <= RXC_COPY_MAX_FLIPS;" "        bool copy = false;"
expect_fail "trame abimee livree quand sa repetition intacte arrive apres l'echeance (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "    if (at_us < *last_us) return false;" "    (void)0;"
expect_fail "un appui plus ancien defait le plus recent (revue Codex)"
fresh; mutate "$m/rx_confirm.c" "        if (!ongoing) {" "        if (true) { (void)ongoing;"
expect_fail "la suite d'une rafale passe pour un nouvel appui"
fresh; mutate "$m/rx_confirm.c" "    l->lone_us = l->due[0].since_us;" "    (void)0;"
expect_fail "appui isole livre sans sa date"
fresh; mutate "$m/radio.c" "                s_rx_press_us = lone[r].lone_us;" ""
expect_fail "rx_task ne dit pas le moment de l'appui isole"
fresh; mutate "$m/shutters.c" "        if (!order || !rx_press_newer(&v->press_us, radio_last_rx_press_us())) continue;" "        if (!order) continue;"
expect_fail "le suivi applique un appui plus ancien que le dernier (revue Codex)"
fresh; mutate "$m/shutters.c" "        if (!rx_press_newer(&m->press_us, z->press_us)) continue;" "        (void)0;"
expect_fail "une zone defait l'appui plus recent d'un suiveur"
fresh; mutate "$m/shutters.c" "        v->press_us = esp_timer_get_time();
        zone_follow(v, 0);" "        zone_follow(v, 0);"
expect_fail "un STOP de la carte ne date pas le suivi"

fresh; mutate "$m/rx_confirm.c" "memcmp(me->press, bits, RXC_CMP_BITS) == 0;" "memcmp(me->burst, bits, RXC_CMP_BITS) == 0;"
expect_fail "un appui a 1re trame abimee garde la date du precedent (revue Codex)"

exit "$fail"
