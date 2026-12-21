#!/usr/bin/env bash
# Temoins de mutation des decodeurs de l'ecoute : chaque defaut est injecte dans une COPIE de
# firmware/main, et run.sh doit ECHOUER dessus. Rend 1 si une mutation passe inapercue, ou si un
# motif n'est plus trouve (le temoin serait vide : a mettre a jour avec le code).
#
#   firmware/test/rx-decoders/mutations.sh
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
expect_fail() { if bench; then echo "FAIL temoin : $1, passe inapercu"; fail=1; else echo "ok   temoin : $1, vu"; fi; }
d="$work/r/firmware/main/rx_decoders.c"

fresh
if ! bench; then echo "FAIL : le banc echoue deja sur la copie non mutee"; exit 1; fi

fresh; mutate "$d" "        if (!somfy_rts_unpack(bytes, &fr)) { if (best < 1) best = 1; continue; }   /* somme fausse */" "        (void)somfy_rts_unpack(bytes, &fr);"
expect_fail "Somfy : somme de controle non verifiee"
fresh; mutate "$d" "#define TOL_PCT      35" "#define TOL_PCT      5"
expect_fail "tolerance de duree trop etroite (derive des telecommandes refusee)"
fresh; mutate "$d" "                if (hs ? !near(dl, L) : !near(dl, S)) { broken = true; break; }   /* bas complementaire */" ""
expect_fail "CAME : bas d'une cellule non verifie (un autre protocole lu comme CAME)"
fresh; mutate "$d" "        if (keep_from) *keep_from = last_src < n ? last_src : n;" "        if (keep_from) *keep_from = n;"
expect_fail "CAME : trame rendue qui consomme l'ancre de la suivante"
fresh; mutate "$d" "            if (!final) { if (keep_from) *keep_from = sync_src; return best; }" "            if (!final) return best;"
expect_fail "Somfy : trame en cours non gardee pour la suite"
fresh; mutate "$d" "            if (!final) { if (keep_from) *keep_from = first_src; return best; }" "            if (!final) return best;"
expect_fail "CAME : trame en cours non gardee pour la suite"
fresh; mutate "$d" "        if (!e->final || e->synth || !e->last_high) return false;" "        return false;"
expect_fail "fin de reception sans silence final (derniere trame perdue, mesure sur carte)"
# Pas de temoin pour la verification Manchester ni pour l'ancre CAME sur un silence : ce sont des
# defenses redondantes (la somme de controle Somfy refuse 15 erreurs sur 16 ; seules les vraies
# trames CAME s'alignent sur 13 cellules valides), qu'aucun signal du banc ne separe.
exit "$fail"
