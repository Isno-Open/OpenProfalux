#!/usr/bin/env bash
# Temoins de mutation de l'ecoute continue : chaque defaut est injecte dans une COPIE de
# firmware/main, et run.sh doit ECHOUER dessus. Rend 1 si une mutation passe inapercue, ou si un
# motif n'est plus trouve (le temoin serait vide : a mettre a jour avec le code).
#
#   firmware/test/rx-stream/mutations.sh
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
fresh() { rm -rf "$work/r"; mkdir -p "$work/r/firmware"; cp -r "$root/firmware/main" "$work/r/firmware/main"; }
bench() { "$here/run.sh" "$work/r" >/dev/null 2>&1; }
expect_fail() {
  if bench; then echo "FAIL temoin : $1, passe inapercu"; fail=1; else echo "ok   temoin : $1, vu"; fi
}
m="$work/r/firmware/main"

fresh
if ! bench; then echo "FAIL : le banc echoue deja sur la copie non mutee"; exit 1; fi

# Regle #39 : une trame rendue doit consommer ses symboles, sinon une meme emission se confirme seule.
fresh; mutate "$m/rx_stream.c" "        if (r >= 64) { s->consumed = from + keep; s->frames++; }" "        if (r >= 64) { (void)keep; s->frames++; }"
expect_fail "trame rendue sans consommer ses symboles (une emission se confirme seule)"
fresh; mutate "$m/keeloq_decode.c" "last_nb < KEELOQ_COMPLETE_BITS" "last_nb < 67"
expect_fail "repetition complete gardee pour le decodage suivant (meme emission deux fois)"

# La repetition en cours de reception doit etre gardee, sinon un appui de deux trames se perd.
fresh; mutate "$m/rx_stream.c" "        if (r >= 64) { s->consumed = from + keep; s->frames++; }" "        if (r >= 64) { s->consumed = s->head; (void)keep; s->frames++; }"
expect_fail "trame rendue qui consomme aussi la repetition suivante, deja entamee"

# L'anneau : un evenement qui commence avant la position courante vient apres un rebouclage.
fresh; mutate "$m/rx_stream.c" "    if (off < pos) start += s->cap;" ""
expect_fail "rebouclage de l'anneau ignore"

# Ecoute re-armee a chaque fenetre (le defaut constate sur la carte).
fresh; mutate "$m/cc1101.c" "    if (!s_live || s_live_stale) {" "    if (true) {"
expect_fail "ecoute re-armee a chaque fenetre"
fresh; mutate "$m/cc1101.c" "    /* Pas de SIDLE : la puce reste en RX, la fenetre suivante continue le meme flux. */
    return r;" "    strobe(CC_SIDLE);
    return r;"
expect_fail "SIDLE en fin de fenetre"

# Une fin de reception perdue (file pleine) doit re-armer le RMT, sinon l'ecoute reste muette.
fresh; mutate "$m/cc1101.c" "            if (rmt_receive(s_cap, s_capbuf, s_capbuf_sz, &rc) != ESP_OK) { cc1101_rx_listen_stop(); r = -2; break; }
            d_arms++;
        }
        bool got" "            d_arms++;
        }
        bool got"
expect_fail "perte d'evenements sans re-armer le RMT"

# Les autres operations doivent arreter l'ecoute continue avant de toucher la puce.
fresh; mutate "$m/radio.c" "    xSemaphoreTake(s_mtx, portMAX_DELAY);
    cc1101_rx_listen_stop();" "    xSemaphoreTake(s_mtx, portMAX_DELAY);"
expect_fail "radio_take sans arreter l'ecoute"
fresh; mutate "$m/radio.c" "    if (!s_mtx || !levels || !us || n <= 0) return -1;
    bool was = s_paused; s_paused = true;
    radio_take();" "    if (!s_mtx || !levels || !us || n <= 0) return -1;
    bool was = s_paused; s_paused = true;
    xSemaphoreTake(s_mtx, portMAX_DELAY);"
expect_fail "emission OOK qui prend le mutex sans arreter l'ecoute"
fresh; mutate "$m/cc1101.c" "int cc1101_tx_raw_bits(const char *bits, int n, int repeats) {
    cc1101_rx_listen_stop();" "int cc1101_tx_raw_bits(const char *bits, int n, int repeats) {"
expect_fail "emission KeeLoq sans arreter l'ecoute"

exit "$fail"
