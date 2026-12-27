#!/usr/bin/env bash
# Temoins de mutation des essais du dessin de la position des volets (barre ou fenetre) : chaque defaut est injecte
# dans une COPIE de ui/src, et les essais (vitest) ou le controle de cablage doivent ECHOUER dessus. Rend 1 si une
# mutation passe inapercue, ou si un motif n'est plus trouve.
#
#   ui/test/position-layout/mutations.sh       (apres npm ci dans ui/)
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
# La copie de src/ vit a cote de l'original, pour garder les memes imports (node_modules, ui/shared). Son nom lui est
# propre : les temoins de l'enrolement ont la leur.
copy="$ui/.mutation-position-src"
trap 'rm -rf "$copy"' EXIT
fresh() { rm -rf "$copy"; cp -r "$ui/src" "$copy"; }
# Les seuls essais du dessin : un defaut vu par un autre (traduction) ne prouverait rien ici.
bench() {
  (cd "$ui" && npx vitest run --dir .mutation-position-src lib/positionLayout display >/dev/null 2>&1) && python3 "$here/check_wiring.py" "$copy" >/dev/null 2>&1
}
expect_fail() {
  if bench; then echo "FAIL temoin : $1, passe inapercu"; fail=1; else echo "ok   temoin : $1, vu"; fi
}

fresh
if ! bench; then echo "FAIL : les essais echouent deja sur la copie non mutee"; exit 1; fi

lib="$copy/lib/positionLayout.ts"
fresh; mutate "$lib" "const clamp = (position: number): number => Math.max(0, Math.min(100, position));" "const clamp = (position: number): number => position;"
expect_fail "position hors de 0 a 100 (poignee qui deborde, cadre de la fenetre)"
fresh; mutate "$lib" "  if (!(length > 0) || !Number.isFinite(offset)) return null;" ""
expect_fail "jauge sans taille : NaN envoye au boitier"
fresh; mutate "$lib" "[[STEP_KEY.down, STEP], [STEP_KEY.up, -STEP]]" "[[STEP_KEY.down, -STEP], [STEP_KEY.up, STEP]]"
expect_fail "fleches de la fenetre inversees"
fresh; mutate "$lib" "POSITION_LAYOUTS.find(l => l === saved) ?? POSITION_LAYOUT.bar;" "POSITION_LAYOUTS.find(l => l === saved) ?? POSITION_LAYOUT.window;"
expect_fail "fenetre par defaut"
fresh; mutate "$copy/display.ts" "  try { localStorage.setItem(POSITION_LAYOUT_STORAGE_KEY, next); } catch { /* navigation privee */ }" ""
expect_fail "choix qui n'est pas garde dans le navigateur"
fresh; mutate "$copy/display.ts" "ref<PositionLayout>(layoutOf(stored()))" "ref<PositionLayout>(layoutOf(null))"
expect_fail "choix garde qui n'est pas relu au chargement"

bar="$copy/components/domain/PositionBar.vue"
fresh; mutate "$bar" "positionAt(e.clientY - r.top - el.clientTop, el.clientHeight)" "positionAt(e.clientY - r.top, r.height)"
expect_fail "clic compte sur le cadre de la fenetre, pas sur sa vitre"
fresh; mutate "$bar" "  if (chosen !== null) emit('choose', chosen);" "  emit('choose', chosen ?? 0);"
expect_fail "position envoyee sans la garde de positionAt"
fresh; mutate "$bar" "stepped(props.position, e.key, props.layout)" "stepped(props.position, e.key, POSITION_LAYOUT.bar)"
expect_fail "fleches de la barre sur la fenetre"

tile="$copy/components/domain/ShutterTile.vue"
fresh; mutate "$tile" "computed(() => positional.value && !isGate.value && positionLayout.value" "computed(() => !isGate.value && positionLayout.value"
expect_fail "fenetre sur une tuile sans position (centrale, zone, sans ecoute)"
fresh; mutate "$tile" "computed(() => positional.value && !isGate.value && positionLayout.value" "computed(() => positional.value && positionLayout.value"
expect_fail "fenetre sur un portail"
fresh; mutate "$tile" "<PositionBar v-if=\"positional && !vertical\"" "<PositionBar v-if=\"positional && vertical\""
expect_fail "barre perdue hors fenetre"

fresh; mutate "$copy/views/system/DeviceSection.vue" "  if (next) setPositionLayout(next);" ""
expect_fail "carte « Affichage » qui ne garde pas le choix"

exit $fail
