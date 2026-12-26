#!/bin/bash
# La brique (pos_share.c) sur PC, son branchement dans le firmware, puis les temoins : chaque erreur doit se voir.
set -euo pipefail
cd "$(dirname "$0")"
work=$(mktemp -d); trap 'rm -r "$work"' EXIT
main=../../main
check() {   # check <racine firmware/main>
  cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -g -I "$1" main/test_main.c "$1/pos_share.c" -o "$work/t" && "$work/t" && python3 -B check_wiring.py "$1"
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
mutate pos_share.c 's/^    if (l->unsent) return POS_SHARE_IGNORE;$//' "une position retenue qui efface un mouvement fait hors connexion"
mutate pos_share.c 's/l->own_move && l->just_sent/false/' "un vieil arret qui coupe l'ordre qu'on vient d'envoyer"
mutate pos_share.c 's/l->follows ? POS_SHARE_FIX : POS_SHARE_IGNORE/POS_SHARE_MOVE/' "deux boitiers qui se suivent l'un l'autre"
mutate pos_share.c 's/return dir == 0 \&\& l->dir == 0 ? POS_SHARE_STOP : POS_SHARE_IGNORE;/return POS_SHARE_IGNORE;/' "deux positions differentes apres un meme STOP"
mutate pos_share.c 's/ && m->closed <= POS_SHARE_CLOSED//' "une position hors bornes acceptee"
mutate shutters.c 's/^    share_motion(v, slug);$/    (void)0;/' "un mouvement jamais annonce"
mutate shutters.c 's/pub_defer(topic, text, 0, m.dir == 0)/pub_defer(topic, text, 0, 1)/' "un mouvement retenu par le broker, rejoue a la connexion suivante"
mutate shutters.c 's/^    if (v->follows) s_pub_cloud_only = true;$/    (void)0;/' "deux boitiers qui publient chacun leur position"
mutate shutters.c 's/^                if (v->follows) { rest(v); v->follows = false; }$/                if (0) rest(v);/' "un suiveur qui annonce sa butee estimee"
mutate shutters.c 's/^            v->follows = true; v->unshared = false;$/            v->follows = true;/' "une annonce recue qui repart aussitot"
mutate shutters.c 's/^static void freeze(volet_t \*v) { rest(v); note_led_here(v); }$/static void freeze(volet_t *v) { rest(v); }/' "l'arret par la telecommande jamais annonce"
mutate shutters.c 's/{ freeze(v); publish_volet_state(v); }/freeze(v);/' "un STOP de la telecommande qui laisse le volet en mouvement dans Home Assistant"
mutate shutters.c '/^    note_led_here(v);$/d' "un ordre d'ici jamais annonce"
mutate shutters.c 's/{ motion_received(topic + sizeof(MOTION_TOPIC) - 1, data, len); return; }/return;/' "une annonce recue et ignoree"
mutate pos_share.c 's/^    if (retained \&\& l->dir != 0) return POS_SHARE_IGNORE;.*$//' "un arret ancien, relu a la reconnexion, qui coupe un mouvement"
mutate shutters.c 's/mqtt_rx_retained(), m.dir/false, m.dir/' "une position retenue prise pour un arret"
mutate shutters.c 's/v->target = value; v->dir = 0; }/v->target = value; v->dir = 0; note_led_here(v); }/' "un arret annonce alors que rien n'est parti : l'autre perd son STOP"
mutate shutters.c 's/^        if (act == POS_SHARE_MOVE || act == POS_SHARE_STOP) resume_listen_after_cmd();$/        (void)0;/' "l'ecoute des telecommandes qui reste coupee"
mutate mqtt_bridge.c 's/^\( *\)s_rx_retained = .*$/\1(void)0;/' "le drapeau du broker jamais lu"
mutate mqtt_bridge.c 's/, "motion\/#"//' "des annonces auxquelles personne n'est abonne"
mutate mqtt_bridge.c '/position partagee inter-cartes/d' "une annonce arretee avant les volets"
mutate cloud_topic.c 's/"motion\/", //' "les annonces envoyees au cloud"
echo "position partagee : $count mutations"
