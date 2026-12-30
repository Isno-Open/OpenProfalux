#!/bin/bash
# La brique (virt_counter.c) sur PC, son branchement dans le firmware, puis les temoins : chaque erreur doit se voir.
set -euo pipefail
cd "$(dirname "$0")"
work=$(mktemp -d); trap 'rm -r "$work"' EXIT
main=../../main
check() {   # check <racine firmware/main>
  cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I "$1" main/test_main.c "$1/virt_counter.c" -o "$work/t" && "$work/t" && python3 -B check_wiring.py "$1"
}
check $main
count=0
mutate() {   # mutate <fichier> <expression sed> <ce que le controle aurait du voir>
  local copy="$work/$count"; mkdir -p "$copy"; cp $main/*.c $main/*.h "$copy/"
  sed -i "$2" "$copy/$1"
  if cmp -s "$main/$1" "$copy/$1"; then echo "MUTATION NON APPLIQUEE : $3"; exit 1; fi
  if check "$copy" > /dev/null 2>&1; then echo "SURVIT : $3"; exit 1; fi
  rm -r "$copy"; count=$((count + 1))
}
mutate virt_counter.c 's/return d != 0 \&\& d < 0x8000u;/return a > b;/' "le retour a 0 apres 65535"
mutate virt_counter.c 's/? current : restored/? restored : current/' "la garde inversee"
mutate shutters.c '/^    counters_expect();$/d' "une connexion qui ne republie rien"
mutate shutters.c '/^        counters_share();/d' "une republication jamais appelee"
mutate shutters.c 's/counter_due = counter_shared(&s_volets\[i\]);/counter_due = false;/' "un compteur perdu par le broker"
mutate shutters.c 's/counter_due = vc_ahead(v->virt_counter, broker);/counter_due = false;/' "un broker en retard"
mutate shutters.c '/^                counter_heard(&s_volets\[i\], rx);$/d' "un compteur recu jamais compare"
mutate shutters.c '/^    if (v->counter_due \&\& !s_counters_at_us) /d' "un broker en retard vu apres le premier passage"
mutate shutters.c 's/^        left = true;$/        v->counter_due = false;/' "un message perdu en route, jamais retente"
mutate shutters.c 's/^        if (!v->counter_due) continue;$//' "un compteur deja connu, republie"
mutate shutters.c 's/ || esp_timer_get_time() < s_counters_at_us//' "une publication avant les retenus"
mutate shutters.c 's/pub_defer(t, p, 0, 1)/pub_defer(t, p, 0, 0)/' "un compteur que le broker ne garde pas"
mutate shutters.c 's/return v->virt \&\& v->proto != VOLET_PROTO_IO;/return v->virt;/' "le compteur io publie"
echo "compteur partage : $count mutations"
