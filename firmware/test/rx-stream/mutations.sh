#!/usr/bin/env bash
# Temoins de mutation de l'ecoute continue : chaque defaut est injecte dans une COPIE de
# firmware/main, et run.sh doit ECHOUER dessus. Rend 1 si une mutation passe inapercue, ou si un
# motif n'est plus trouve (le temoin serait vide : a mettre a jour avec le code).
#
#   firmware/test/rx-stream/mutations.sh        dans l'image espressif/idf:v6.1 (IDF_PATH)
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
# Chaque temoin a sa copie et tourne en tache de fond, autant a la fois que de coeurs : en serie,
# le banc depassait la limite du job de CI. Les verdicts s'affichent ensuite dans l'ordre du fichier.
n=0
jobs_max="$(nproc)"
fresh() {   # une copie neuve de ce que run.sh lit, propre au temoin suivant
  n=$((n + 1)); r="$work/$n"; m="$r/firmware/main"
  mkdir -p "$r/firmware" "$r/tools"
  cp -r "$root/firmware/main" "$m"; cp "$root/tools/gen_rx_frames.py" "$r/tools/"; cp -r "$root/boards" "$r/boards"
}
# Un passage sain dure quelques secondes ; un mutant peut faire tourner la simulation sans fin (une
# trame rendue sans consommer ses symboles se redecode a l'infini). Au-dela de la limite, le banc a
# echoue : le defaut est vu. Sans limite, ce mutant tenait le job jusqu'a sa coupure.
bench_timeout_s=60
bench() { timeout "$bench_timeout_s" "$here/run.sh" "$1" >/dev/null 2>&1; }
expect_fail() {
  while [ "$(jobs -rp | wc -l)" -ge "$jobs_max" ]; do wait -n || true; done
  ( t0=$(date +%s)
    if bench "$r"; then v="FAIL temoin : $1, passe inapercu"; else rc=$?; v="ok   temoin : $1, vu"; [ "$rc" = 124 ] && v="$v (simulation sans fin)"; fi
    echo "$v [$(( $(date +%s) - t0 )) s]" > "$r.verdict"; rm -rf "$r" ) &
}

fresh
if ! bench "$r"; then echo "FAIL : le banc echoue deja sur la copie non mutee"; exit 1; fi

# Regle #39 : une trame rendue doit consommer ses symboles, sinon une meme emission se confirme seule.
fresh; mutate "$m/rx_stream.c" "            if (rd >= dec->cmp_bits) { s->consumed = from + keep; s->frames++; *which = d; r = rd; found = true; }" "            if (rd >= dec->cmp_bits) { (void)keep; s->frames++; *which = d; r = rd; found = true; }"
expect_fail "trame rendue sans consommer ses symboles (une emission se confirme seule)"
fresh; mutate "$m/keeloq_decode.c" "        if (!final && ran_out) { resume = i; continue; }" "        if (!final && ran_out) resume = i;"
expect_fail "repetition en cours comptee dans la trame, et gardee (meme emission deux fois)"
fresh; mutate "$m/keeloq_decode.c" "resume < w ? edge_symbol(raw, raw_n, resume) : raw_n;" "raw_n;"
expect_fail "repetition en cours jamais reprise (trame coupee entre deux descripteurs perdue)"
fresh; mutate "$m/keeloq_decode.c" "    if (nb < 66 && i >= w) *ran_out = true;" ""
expect_fail "repetition coupee au bord d'un descripteur tenue pour complete (bits 65 et 66 perdus)"

# Zone sure de l'anneau : le DMA peut avoir l'avance de toute la file (revue de la PR #197).
fresh; mutate "$m/rx_stream.c" "    size_t ahead = node * (queue_depth + 1);" "    size_t ahead = node;"
expect_fail "zone sure qui ignore la profondeur de file (trame lue avant son evenement)"
fresh; mutate "$m/cc1101.c" "    if (!s_capq) s_capq = xQueueCreate(RX_EVENT_QUEUE_DEPTH, sizeof(rmt_rx_done_event_data_t));" "    if (!s_capq) s_capq = xQueueCreate(16, sizeof(rmt_rx_done_event_data_t));"
expect_fail "file creee plus profonde que la zone sure ne le suppose"
fresh; mutate "$m/cc1101.c" "        rx_stream_reset(&s_rs, CAP_SYMBOLS, RX_DMA_NODE_SYMBOLS, RX_EVENT_QUEUE_DEPTH);
        partials0" "        rx_stream_reset(&s_rs, CAP_SYMBOLS, RX_DMA_NODE_SYMBOLS, 0);
        partials0"
expect_fail "armement sans la profondeur de file"

# La repetition en cours de reception doit etre gardee, sinon un appui de deux trames se perd.
fresh; mutate "$m/rx_stream.c" "            if (rd >= dec->cmp_bits) { s->consumed = from + keep; s->frames++; *which = d; r = rd; found = true; }" "            if (rd >= dec->cmp_bits) { s->consumed = s->head; (void)keep; s->frames++; *which = d; r = rd; found = true; }"
expect_fail "trame rendue qui consomme aussi la repetition suivante, deja entamee"

# Un evenement qui ne suit pas le precedent (perte non signalee) : on repart de lui.
fresh; mutate "$m/rx_stream.c" "    if (start != s->head) { s->consumed = start; s->overruns++; }" ""
expect_fail "evenement non contigu decode avec ce qui precede (perte non signalee)"

# Ecoute re-armee a chaque fenetre (le defaut constate sur la carte).
fresh; mutate "$m/cc1101.c" "    if (!s_live || s_live_all || s_live_stale) {" "    if (true) {"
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

# Re-armement apres un changement de gain : GDO0 doit rester en entree (revue Codex).
fresh; mutate "$m/cc1101.c" "    cc1101_rx_listen_stop();
    cc1101_write_reg(0x02, 0x0D);" "    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT);
    cc1101_write_reg(0x02, 0x0D);"
expect_fail "armement qui met GDO0 en entree avant ses ecritures, sans arreter l'ecoute"

# Plusieurs radios : une operation arrete l'ecoute des DEUX, et #39 tient sur chaque radio.
fresh; mutate "$m/cc1101.c" "            s_active = r;
            strobe(CC_SIDLE);
            listen_tune_restore(r);" "            s_active = r;
            listen_tune_restore(r);"
expect_fail "arret de l'ecoute qui laisse la radio 433 en RX"
fresh; mutate "$m/cc1101.c" "    s_live = true; s_live_all = true;
    return 0;" "    s_live_all = true;
    return 0;"
expect_fail "ecoute de toutes les radios jamais dite armee (re-armee a chaque fenetre)"
fresh; mutate "$m/radio.c" "        rx_confirm_t *c = (frame && !keeloq) ? &s_conf[radio][dec] : NULL;" "        rx_confirm_t *c = (frame && !keeloq) ? &s_conf[0][dec] : NULL;"
expect_fail "confirmation partagee entre radios (une trame 433 confirmerait une 868)"
fresh; mutate "$m/cc1101.c" "                int n = rx_stream_decode(&s_lrs[k], s_lring[k], s_work, sev.is_last, &s_listen_decs[k], &which," "                int n = rx_stream_decode(&s_lrs[k], s_lring[k], s_work, sev.is_last, &s_listen_decs[0], &which,"
expect_fail "flux 433 decode avec les decodeurs de la radio 868"

# Decodage par paquets de la radio 433 : jamais au-dela de la zone sure de l'anneau.
fresh; mutate "$m/rx_stream.h" "#define RX_SEC_DECODE_EVENTS 4" "#define RX_SEC_DECODE_EVENTS 16"
expect_fail "radio 433 decodee trop rarement (au-dela de la zone sure : trames perdues)"

# Reliquat apres une trame : decode tout de suite (revue Codex de la PR #200).
fresh; mutate "$m/rx_stream.c" "    if (s->continuous && found) { s->final_pending = true; s->pending_final = is_last; }" ""
expect_fail "reliquat apres une trame laisse au paquet suivant (repetition perdue)"
fresh; mutate "$m/cc1101.c" "            int n = rx_stream_decode_pending(&s_lrs[k], s_lring[k], s_work, &s_listen_decs[k], &which, out_bits, max_bits, NULL);" "            int n = -4; (void)which;"
expect_fail "ecoute qui n'appelle pas le decodage du reliquat"

# Suivi de position d'un volet par sa telecommande 433.
fresh; mutate "$m/shutters.c" "    if (decoder == RX_DEC_SOMFY_RTS) track_shutter_position(shex, button, SOMFY_RTS_CMD_UP, SOMFY_RTS_CMD_DOWN, SOMFY_RTS_CMD_MY, &moved);" "    if (decoder == RX_DEC_SOMFY_RTS) (void)0;"
expect_fail "telecommande Somfy associee qui ne fait plus suivre son volet"

# Les autres operations doivent arreter l'ecoute continue avant de toucher la puce.
fresh; mutate "$m/radio.c" "static void radio_take(void) {
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    cc1101_rx_listen_stop();" "static void radio_take(void) {
    xSemaphoreTake(s_mtx, portMAX_DELAY);"
expect_fail "radio_take sans arreter l'ecoute"
fresh; mutate "$m/radio.c" "static void trace_radio_lock(void) {
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    cc1101_rx_listen_stop();" "static void trace_radio_lock(void) {
    xSemaphoreTake(s_mtx, portMAX_DELAY);"
expect_fail "ecriture de la trace io sans arreter l'ecoute"
fresh; mutate "$m/radio.c" "    if (!s_mtx || !levels || !us || n <= 0) return -1;
    bool was = s_paused; s_paused = true;
    radio_take();" "    if (!s_mtx || !levels || !us || n <= 0) return -1;
    bool was = s_paused; s_paused = true;
    xSemaphoreTake(s_mtx, portMAX_DELAY);"
expect_fail "emission OOK qui prend le mutex sans arreter l'ecoute"
fresh; mutate "$m/cc1101.c" "int cc1101_tx_raw_bits(const char *bits, int n, int repeats) {
    cc1101_rx_listen_stop();" "int cc1101_tx_raw_bits(const char *bits, int n, int repeats) {"
expect_fail "emission KeeLoq sans arreter l'ecoute"
fresh; mutate "$m/cc1101.c" "    cc1101_rx_listen_stop();   /* une ecriture change l'etat de la puce : l'ecoute continue s'arrete */" ""
expect_fail "ecriture de registre publique sans arreter l'ecoute"

wait
# Un temoin sans verdict (tache morte) compte comme un echec, comme un temoin passe inapercu.
for i in $(seq 2 "$n"); do
  if [ -f "$work/$i.verdict" ]; then cat "$work/$i.verdict"; grep -q '^FAIL' "$work/$i.verdict" && fail=1
  else echo "FAIL temoin $i : pas de verdict"; fail=1; fi
done
exit "$fail"
