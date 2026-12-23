#!/bin/bash
# La valeur des entites (entities.yaml), puis les temoins : chaque erreur doit se voir. Demande le sous-module click/ et PyYAML.
set -euo pipefail
cd "$(dirname "$0")"
root=../../.. main=../../main
out=$(mktemp -d); trap 'rm -r "$out"' EXIT
python3 -B $root/click/tools/gen_click.py c $root/entities.yaml $root/boards/isno-super.json "$out/oic.h"
run() {
  cc -std=gnu17 -Wall -Wextra -Werror -Wno-unused-const-variable -g -fsanitize=address,undefined -fno-sanitize-recover=all -I "$out" -I $main -I $root/click/plugin \
    test_main.c "$1" -lm -o "$out/t" || return 99
  "$out/t"
}
run $main/entities.c
count=0
mutate() {  # <ce que le banc doit voir> <expression sed>
  sed "$2" $main/entities.c > "$out/m.c"
  if cmp -s $main/entities.c "$out/m.c"; then echo "MUTATION NON APPLIQUEE : $1"; exit 1; fi
  code=0; run "$out/m.c" > /dev/null 2>&1 || code=$?
  case $code in 0) echo "SURVIT : $1"; exit 1 ;; 99) echo "NE COMPILE PAS : $1"; exit 1 ;; esac
  count=$((count + 1))
}
mutate "une fermeture donnee pour une ouverture" 's/FULLY - v->closed_pct/v->closed_pct/'
mutate "une centrale a 101 % d'ouverture" 's/v->closed_pct >= 0 && //'
mutate "le niveau d'une radio qui n'ecoute plus" 's/s->radios\[i\].heard && //'
mutate "la bande de l'ordre prise pour celle de la trame" 's/band(s, f->radio)/band(s, v_radio(s))/;s/^static bool frame_value/static int v_radio(const entities_state_t *s) { return s->box.shutter.radio; }\n&/'
mutate "une trame inventee" 's/    if (!f->has) return false;//'
mutate "un ordre invente" 's/    if (!s->box.has_cmd) return false;//'
mutate "une heure avant le reglage de l'horloge" 's/at >= DISPLAY_CLOCK_VALID_EPOCH && //'
mutate "un evenement qui ne change rien" 's/(float)uptime_s + 1/(float)(uptime_s > 0)/'
mutate "une entite oubliee" '/strcmp(name, "host")/d'
# L'appel, pas seulement la regle.
for call in 'entities_value(&state, entity, out)' '.value = value,' 'display_state(&state.box);' 'read_radios(&state, now);'; do
  grep -Fq -- "$call" $main/click.c || { echo "ECHEC : click.c n'appelle plus $call"; exit 1; }
done
echo "entites : $count mutations"
