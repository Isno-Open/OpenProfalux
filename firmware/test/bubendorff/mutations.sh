#!/usr/bin/env bash
# Temoins de mutation : chaque defaut est injecte dans une COPIE de firmware/main, et run.sh doit ECHOUER
# dessus. Rend 1 si une mutation passe inapercue, ou si un motif n'est plus trouve.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
fail=0
m="$work/r/firmware/main"
fresh() { rm -rf "$work/r"; mkdir -p "$work/r/firmware"; cp -r "$root/firmware/main" "$m"; }
bench() { "$here/run.sh" "$work/r" >/dev/null 2>&1; }
mutate() {   # fichier, motif, remplacement, ce que le defaut casse
  fresh
  python3 - "$m/$1" "$2" "$3" <<'PY'
import sys
p, old, new = sys.argv[1:4]
s = open(p, encoding="utf-8").read()
if s.count(old) != 1:
    sys.exit(f"motif trouve {s.count(old)} fois dans {p} : temoin a mettre a jour\n  {old}")
open(p, "w", encoding="utf-8").write(s.replace(old, new))
PY
  if bench; then echo "FAIL temoin : $4, passe inapercu"; fail=1; else echo "ok   temoin : $4, vu"; fi
}
fresh
if ! bench; then echo "FAIL : le banc echoue deja sur la copie non mutee"; exit 1; fi
mutate bubendorff.c "uint16_t c = 0;" "uint16_t c = 0xFFFF;" "depart de la somme de controle"
mutate bubendorff.c "for (uint32_t i = 3; i < steps; i++)" "for (uint32_t i = 2; i < steps; i++)" "code tournant decale d'un pas"
mutate bubendorff.c "< CMD_EARLY_PRESSES" "<= CMD_EARLY_PRESSES" "drapeau des premiers appuis"
mutate bubendorff.c "return n == 0 ? 2 :" "return n == 0 ? 1 :" "compteur 1 emis deux fois"
mutate bubendorff.c "if (b == BUB_FRAME_BLOCKS - 1 &&" "if (b == BUB_FRAME_BLOCKS &&" "presentation sans premier code"
mutate bubendorff.c "add(t, bit, 1); add(t, !bit, 1);" "add(t, !bit, 1); add(t, bit, 1);" "polarite des bits"
mutate bubendorff.h "#define BUB_FREQ_KHZ        868950" "#define BUB_FREQ_KHZ        868350" "porteuse differente du catalogue"
mutate shutters.c "return bub_emit_cmd(v, v->virt_counter, bub_tx_cmd_from_button(button));" "return false;" "ordres non branches"
mutate shutters.c "bub ? bub_emit_cmd(v, 0, BUB_CMD_UP) :" "bub ? bub_emit_cmd(v, v->virt_counter, BUB_CMD_UP) :" "enrolement sans presentation"
mutate shutters.c '"TX BUBENDORFF source=0x%06X cmd=0x%02X compteur=%u",' '"TX BUBENDORFF source=0x%06X cmd=0x%02X compteur=%u seed",' "graine dans le journal"
mutate shutters.c "if (!v->virt_seed) {" "if (0) {" "emission sans graine"
mutate shutters.c "if (v->proto == VOLET_PROTO_BUBENDORFF) continue;" "" "suivi io coupe"
exit "$fail"
