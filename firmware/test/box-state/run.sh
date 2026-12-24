#!/bin/bash
# Le firmware note-t-il ce qui arrive (ordre, trame, niveau) ? Puis les temoins : chaque erreur doit se voir.
set -euo pipefail
cd "$(dirname "$0")"
main=../../main
work=$(mktemp -d); trap 'rm -r "$work"' EXIT
python3 -B check_wiring.py
count=0
mutate() {   # mutate <fichier> <expression sed> <ce que le controle aurait du voir>
  mkdir -p "$work/$count"; cp $main/*.c "$work/$count/"
  sed -i "$2" "$work/$count/$1"
  if cmp -s "$main/$1" "$work/$count/$1"; then echo "MUTATION NON APPLIQUEE : $3"; exit 1; fi
  if python3 -B check_wiring.py "$work/$count" > /dev/null; then echo "SURVIT : $3"; exit 1; fi
  count=$((count + 1))
}
mutate shutters.c 's/^    if (rc == 0) box_note_command(id, cmd, value);.*$/    (void)0;/' "l'ordre envoye jamais retenu"
mutate shutters.c 's/^    if (rc == 0) box_note_command(id, cmd, value);/    box_note_command(id, cmd, value);/' "un ordre refuse montre comme envoye"
mutate shutters.c 's/^    if (moved.id\[0\]) box_note_remote(moved.id, moved.action);$/    (void)0;/' "l'appui d'une telecommande associee jamais retenu"
mutate shutters.c '/^    if (moved.id\[0\]) box_note_remote/d; s/^    track_shutter_position(shex, button, 0, 0, 0, \&moved);.*$/&\n    if (moved.id[0]) box_note_remote(moved.id, moved.action);/' "le volet bouge montre sous le LOCK des volets"
mutate shutters.c 's/ note_moved(moved, v, BOX_ACTION_OPEN); }/ }/' "une montee par la telecommande qui ne retient pas le volet"
mutate shutters.c 's/ note_moved(moved, v, BOX_ACTION_CLOSE); }/ }/' "une descente par la telecommande qui ne retient pas le volet"
mutate shutters.c 's/^        strlcpy(f->name, v->id, sizeof f->name);$/        (void)0;/' "la trame d'une telecommande associee sans le nom de son volet"
mutate shutters.c 's/^    if (moved->id\[0\]) return;.*$/    (void)0;/' "une telecommande generale qui montre le dernier volet, pas le premier"
mutate shutters.c 's/^    box_note_frame(\&df);.*$/    (void)0;/' "une trame recue jamais retenue"
mutate shutters.c '/^    box_note_frame(\&df);/d; s/^    describe_frame(shex, button, rssi, BOX_PROTO_KEELOQ, \&df);$/&\n    box_note_frame(\&df);/' "une trame notee pour l'ecran sous le LOCK des volets"
mutate cc1101.c 's/^            if (!got) { level_track(\&peak); continue; }.*$/            if (!got) continue;/' "un niveau jamais releve pendant l'ecoute"
mutate cc1101.c '0,/^        if (!got) { level_track(\&peak); continue; }.*$/s//        level_track(\&peak); if (!got) continue;/' "le niveau lu avant de traiter l'evenement et de rearmer (relecture de la PR #201)"
mutate cc1101.c 's/^    level_track(\&peak); level_publish(peak);.*$/    (void)0;/' "un niveau releve mais jamais publie"
mutate cc1101.c 's/^    if (s_live) { level_track(\&peak); level_publish(peak); }.*$/    (void)0;/' "l'ecoute continue de la Super qui ne publie plus le niveau"
mutate cc1101.c '/^    level_track(\&peak); level_publish(peak);/d; s|^    gpio_set_direction(CC1101_PIN_GDO0, GPIO_MODE_INPUT_OUTPUT);   /\* restaure pour le TX bit-bang \*/$|\&\n    level_track(\&peak); level_publish(peak);|' "un niveau publie apres la sortie de RX"
mutate cc1101.c 's/^        level_track_all(peaks);.*$/        (void)0;/' "l'ecoute de toutes les radios qui ne releve plus le niveau"
mutate cc1101.c '/^        level_track_all(peaks);/d; s/^        xSemaphoreTake(s_rx_sig, pdMS_TO_TICKS(100));$/\&\n        level_track_all(peaks);/' "l'ecoute de toutes les radios qui lit le niveau avant de vider et de rearmer"
mutate cc1101.c 's/^    if (s_live) for (int k = 0; k < CC1101_COUNT; k++) level_publish_radio(k, peaks\[k\]);$/    (void)0;/' "l'ecoute de toutes les radios qui ne publie plus le niveau"
mutate cc1101.c 's/^    if (!s_level_on) return;$/    (void)0;/' "le RSSI lu meme sans ecran"
mutate radio.c 's/^            s_rx_radio = radio;$/            (void)0;/' "la radio d'une trame recue jamais retenue"
mutate shutters.c 's/^    box_note_frame(\&df);   \/\* hors du LOCK, comme shutters_on_rx \*\/$/    (void)0;/' "une trame 433 jamais retenue"
mutate shutters.c 's/describe_frame(shex, button, rssi, PROTO_OF\[decoder\], \&df);/describe_frame(shex, button, rssi, BOX_PROTO_KEELOQ, \&df);/' "une trame 433 montree comme une KeeLoq"
mutate shutters.c 's/^    if (moved.id\[0\]) box_note_remote(moved.id, moved.action);   \/\* le volet que la telecommande 433 bouge \*\/$/    (void)0;/' "un volet bouge par une telecommande 433 qui ne prend pas l'ecran"
mutate radio.c 's/^    s_tx_radio = idx;$/    (void)0;/' "la radio d'une emission 433 jamais retenue"
mutate shutters.c 's/^    resume_listen_after_cmd();.*$/    (void)0;/' "l'ecoute coupee pendant toute la course d'un ordre (trou dans les courbes)"
mutate shutters.c 's/w->own_move \&\& w->dir \&\& w->target > 0 \&\& w->target < 100/w->own_move \&\& w->dir/' "l'ecoute coupee aussi pour une pleine course"
mutate shutters.c 's/^    if (!timed_stop_pending()) radio_pause_rx(false);$/    (void)0;/' "une reprise de l'ecoute qui ne rend rien"
mutate shutters.c 's/? -1 : (int)(v->position + 0.5f);/? -1 : v->target;/' "une vue du volet qui part de la cible au lieu de la position suivie"
mutate box_state.c 's/note_shutter(id, a, value, radio_last_tx_radio(), BOX_ORIGIN_TX);/note_shutter(id, a, value, 0, BOX_ORIGIN_TX);/' "la bande d'un ordre devinee au lieu d'etre celle de l'emission"
mutate box_state.c 's/note_shutter(id, a, value, radio_last_tx_radio(), BOX_ORIGIN_TX);/note_shutter(id, a, value, radio_last_tx_radio(), BOX_ORIGIN_RX);/' "un ordre du boitier pris pour une reception"
mutate box_state.c 's/^    note_shutter(id, action, 0, radio_last_rx_radio(), BOX_ORIGIN_RX);.*$/    (void)0;/' "un volet bouge par sa telecommande, oublie"
mutate box_state.c 's/^    s_box.shutter.origin = origin;$/    (void)0;/' "l'origine du mouvement jamais retenue"
mutate box_state.c 's/^    s_box.frame = \*f;$/    (void)0;/' "une trame jamais gardee"
mutate box_state.c 's/^    if (s->has_cmd) read_motion(s);$/    (void)0;/' "un volet dont la position n'est jamais relue"
mutate click.c 's/^    cc1101_rx_level_enable(true);.*$/    (void)0;/' "un niveau jamais demande"
mutate click.c 's/^    cc1101_rx_level_enable(false);.*$/    (void)0;/' "un niveau releve pour personne"
mutate click.c 's/^\( *\)box_state(&state.box);/\1\/\/ box_state(\&state.box);/' "un ecran sans ordre, ni trame, ni reseau (appel en commentaire)"
mutate click.c 's/^\( *\)read_radios(&state, now);/\1\/\/ read_radios(\&state, now);/' "un ecran sans niveau radio (appel en commentaire)"
mutate click.c 's/entities_value(&state, entity, out)/false/' "des entites jamais lues"
mutate click.c 's/\.value = value,//' "des entites jamais donnees a la Click"
echo "activite : $count mutations"
