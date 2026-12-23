#!/usr/bin/env bash
# Temoins de mutation des essais de l'ecran d'enrolement (telecommande d'origine) : chaque defaut est injecte
# dans une COPIE de ui/src, et les essais (vitest) ou le controle de cablage doivent ECHOUER dessus. Rend 1 si
# une mutation passe inapercue, ou si un motif n'est plus trouve.
#
#   ui/test/enrol-follow/mutations.sh       (apres npm ci dans ui/)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
ui="$(cd "$here/../.." && pwd)"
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
# La copie de src/ vit a cote de l'original, pour garder les memes imports (node_modules, ui/shared).
copy="$ui/.mutation-src"
trap 'rm -rf "$copy"' EXIT
fresh() { rm -rf "$copy"; cp -r "$ui/src" "$copy"; }
# Les seuls essais de cet ecran : un defaut vu par un autre (traduction) ne prouverait rien ici.
bench() {
  (cd "$ui" && npx vitest run --dir .mutation-src lib/enrolFollow >/dev/null 2>&1) && python3 "$here/check_wiring.py" "$copy" >/dev/null 2>&1
}
expect_fail() {
  if bench; then echo "FAIL temoin : $1, passe inapercu"; fail=1; else echo "ok   temoin : $1, vu"; fi
}

fresh
if ! bench; then echo "FAIL : les essais echouent deja sur la copie non mutee"; exit 1; fi

fresh; mutate "$copy/views/devices/EnrolFlow.vue" "    follow.value = followView(reply, followDevice.value, state.status?.listening);" ""
expect_fail "enregistrement qui ne dit rien de la telecommande d'origine"
fresh; mutate "$copy/views/devices/EnrolFlow.vue" "    follow.value = attachedView(serial, device, (await api.attachRemote(serial, device)).learned, state.status?.listening);" "    follow.value = attachedView(serial, device, '', state.status?.listening);"
expect_fail "completer ou choisir sans associer"
fresh; mutate "$copy/views/devices/EnrolFlow.vue" "    followDevice.value = reply.id || n;" "    followDevice.value = n;"
expect_fail "suite visant le nom demande, pas l'identifiant cree"
fresh; mutate "$copy/views/devices/EnrolFlow.vue" "<div v-if=\"completeSerial && completeOpen\" class=\"row\">" "<div v-if=\"completeSerial\" class=\"row\">"
expect_fail "« Completer le suivi » offert apres la fin de l'ecoute"
fresh; mutate "$copy/views/devices/EnrolFlow.vue" "  if (state.status && !state.status.volets.some(d => d.id === device)) { follow.value = goneView(device); return; }" ""
expect_fail "association vers un volet renomme ou supprime"
fresh; mutate "$copy/lib/enrolFollow.ts" "export const listeningOff = (listening: boolean | undefined): boolean => listening === false;" "export const listeningOff = (listening: boolean | undefined): boolean => !listening;"
expect_fail "ecoute dite coupee avant que l'etat soit lu"
fresh; mutate "$copy/lib/enrolFollow.ts" "  if (!only || only.captured !== FLAG.on) {" "  if (!only) {"
expect_fail "une autre que la captee annoncee comme associee"
fresh; mutate "$copy/views/devices/EnrolFlow.vue" "  if (saving) heardClock = setInterval(() => { if (!state.radioBusy) read(); }, HEARD_POLL_MS);" ""
expect_fail "etape d'enregistrement qui ne relit plus ce que le boitier entend"
fresh; mutate "$copy/lib/enrolFollow.ts" "  const off = listeningOff(listening);" "  const off = false;"
expect_fail "ecoute coupee passee sous silence"
fresh; mutate "$copy/lib/enrolFollow.ts" "      const choices = reply.candidates ?? [];" "      const choices: PfxHeardRemote[] = [];"
expect_fail "plusieurs telecommandes sans choix propose"
fresh; mutate "$copy/lib/enrolFollow.ts" "    complete: { serial, missing }," ""
expect_fail "commande manquante sans « Completer le suivi »"
fresh; mutate "$copy/lib/enrolFollow.ts" "  if (!missing.length) {
    return { tone: TONE.ok," "  if (missing.length >= 0) {
    return { tone: TONE.ok,"
expect_fail "commande manquante annoncee comme suivie"
fresh; mutate "$copy/lib/moves.ts" "found: MOVE_COMMANDS.filter(m => listed.includes(m))" "found: MOVE_COMMANDS.filter(m => !listed.includes(m))"
expect_fail "commandes trouvees et manquantes inversees"

exit $fail
