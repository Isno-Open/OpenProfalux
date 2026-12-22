#!/bin/bash
# Les annonces Home Assistant de la carte Click, sur PC, puis leurs temoins : chaque erreur mise expres doit se voir.
set -uo pipefail
cd "$(dirname "$0")" || exit 1
work="$(mktemp -d)"; trap 'rm -r "$work"' EXIT
fail=0 count=0
run() { cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I ../../main main/test_main.c "$1" ../../main/json_out.c ../../main/cover_attrs.c -lm -o "$work/t" || return 99; "$work/t"; }
run ../../main/click_text.c || exit 1
mutate() {  # <description> <texte> <remplacement>
  python3 - ../../main/click_text.c "$work/m.c" "$2" "$3" <<'P' || { echo "TEMOIN NON APPLIQUE : $1"; fail=1; return; }
import sys
src, dst, a, b = sys.argv[1:]
s = open(src, encoding="utf-8").read()
if s.count(a) != 1: sys.exit(1)
open(dst, "w", encoding="utf-8").write(s.replace(a, b))
P
  local code=0; run "$work/m.c" >/dev/null 2>&1 || code=$?
  case "$code" in 0) echo "SURVIT : $1"; fail=1 ;; 99) echo "NE COMPILE PAS : $1"; fail=1 ;; *) count=$((count + 1)) ;; esac
}
mutate "unite vide annoncee" 'if (m->unit[0]) ' ''
mutate "classe vide annoncee" 'if (m->device_class[0]) ' ''
mutate "disponible sans la Click" '    availability(&j, status);
' ''
mutate "le boitier absent du topic" '"openprofalux/%s/click/%s", device,' '"openprofalux/click/%.0s%s", device,'
mutate "prefixe garde" '? entity_name + n : entity_name' '? entity_name : entity_name'
mutate "recherche par le debut" 'strcspn(at, ",") == n && ' ''
mutate "liste sans separateur" 'used ? "," : ""' '""'
echo "$count temoin(s)"
exit "$fail"
