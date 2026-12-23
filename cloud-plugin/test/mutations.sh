#!/usr/bin/env bash
# Temoins de mutation des horaires du portail : chaque controle est retire A L'APPEL (pas dans sa regle), et les
# essais doivent alors echouer. Un controle que personne n'appelle ne protege rien ; un essai qui reste vert sans
# lui ne le mesure pas. Lance par la CI (banc-cloud-plugin) depuis cloud-plugin/, apres un npm test vert.
#   bash test/mutations.sh
set -u
cd "$(dirname "$0")/.."

failed=0
# mutate <fichier> <texte exact> <remplacement> <ce que la mutation retire>
mutate() {
  local file="$1" from="$2" to="$3" what="$4"
  cp "$file" "$file.orig"
  if ! python3 - "$file" "$from" "$to" <<'EOF'
import sys
path, old, new = sys.argv[1:4]
s = open(path, encoding="utf-8").read()
if s.count(old) != 1:
    sys.exit(f"motif trouve {s.count(old)} fois au lieu d'une : a mettre a jour")
open(path, "w", encoding="utf-8").write(s.replace(old, new))
EOF
  then
    echo "MUTATION NON APPLIQUEE : $what ($file)"; failed=1
  elif ! npm run build >/dev/null 2>&1; then
    # un temoin qui ne compile plus ne mesure rien : c'est un essai qui doit voir le controle manquer
    echo "MUTATION QUI NE COMPILE PAS : $what ($file)"; failed=1
  elif npm test >/dev/null 2>&1; then
    echo "ESSAIS VERTS SANS : $what ($file)"; failed=1
  else
    echo "ok, les essais voient : $what"
  fi
  mv "$file.orig" "$file"
}

mutate src/index.ts "  devicesMax: DEVICES_MAX," "" "le nombre maximal d'appareils"
mutate src/schedule-list.ts "b.devices.has(device) || b.devices.size < SCHEDULE_DEVICES_CAP" "true" "la borne des appareils gardes pour les horaires"
mutate src/index.ts "  if (list) return list;" "  if (list) void 0;" "la lecture de sched/list"
mutate src/index.ts "  if (refusal) return refusal;" "  if (refusal) void 0;" "la lecture du refus (sched/refused)"
mutate src/index.ts "noteScheduleDevice(box, device, { name, type, role })" "...[]" "les appareils du boitier comme options"
mutate src/index.ts "noteScheduleDevice(box, device, null)" "...[]" "le retrait d'un appareil des options"
mutate src/index.ts "  writeList: writeScheduleList," "  writeList: () => null," "l'envoi de la liste"
mutate src/schedule-list.ts "return fitsBox(payload) ? { path: SCHED_TOPIC.set, payload } : null;" "return { path: SCHED_TOPIC.set, payload };" "la limite de taille du boitier"
mutate src/schedule-list.ts ".filter(([id, k]) => PROGRAMMABLE.includes(k) || b.targets.has(id))" "" "l'exclusion des portails"
mutate src/schedule-list.ts "  const doc = b?.doc;" "  const doc = b?.doc ?? { presence: false, jitter: SCHED_JITTER.min, generation: 0 };" "le refus d'ecrire sans presence ni ecart lus"
mutate src/schedule-list.ts "  b.doc = { presence, jitter, generation };" "" "la presence et l'ecart gardes pour sched/set"
mutate src/schedule-list.ts "|| !isAction(action) ||" "|| typeof action !== \"string\" ||" "le controle de l'ordre lu"
mutate src/schedule-list.ts "!intIn(jitter, SCHED_JITTER.min, SCHED_JITTER.max)" "typeof jitter !== \"number\"" "les bornes de l'ecart lu"
mutate src/schedule-list.ts ": keptPosition(b.kept, used, index, programKey(on, days, time, device, order, vary));" ": undefined;" "la position de reserve d'un programme inchange"
mutate src/index.ts "  noteScheduleState(box, path, payload);" "" "la generation de sched/state gardee pour le boitier"
mutate src/schedule-list.ts "  if (b.stateGeneration !== doc.generation) throw new Error(WRITE_REFUSAL.stale);" "" "le refus d'ecrire sur une liste perimee"
mutate src/schedule-list.ts "  if (b.stateGeneration === null) throw new Error(WRITE_REFUSAL.noState);" "" "le refus d'ecrire sans etat lu"
mutate src/schedule-list.ts ",
    [FW_FIELD.generation]: doc.generation });" " });" "la generation envoyee avec la liste (le boitier compare)"
mutate src/schedule-list.ts "|| !isGeneration(generation)) return [];" "|| typeof generation !== \"number\") return [];" "le controle de la generation lue (entier positif)"
mutate src/schedules.ts "  for (let n = 1; n <= SCHED_MAX; n++) facts.push({ fact: FACT.gone, device: programDevice(n) });" "" "le retrait des anciennes cartes de programme"
mutate scripts/gen-sched.ts "const w = words.get(n), t = texts.get(n);" "const w = words.get(n) ?? camel(n, C_NAME.actionPrefix), t = texts.get(n);" "le refus d'un ordre sans mot dans le firmware (mot invente a la place)"
# Fonctions du firmware et leur version minimale (features.ts) : la liste des horaires est retenue sur un boitier
# trop ancien, et aucune fonction n'est declaree pour une version que le firmware n'a pas encore
mutate src/index.ts "firmware: s.fw, features: featuresOf(s.fw)," "firmware: s.fw," "les fonctions du boitier lues de sa version"
mutate src/features.ts "v !== null && since !== null && versionAtLeast(v, since)" "v !== null" "la version minimale d'une fonction"
mutate src/schedule-list.ts "  requires: FEATURE.schedules," "" "la liste des horaires qui exige sa fonction"
mutate src/index.ts "  features: FEATURES," "" "les fonctions declarees au portail"
mutate src/index.ts "en: \"Install the latest version\" }, update: true," "en: \"Install the latest version\" }," "l'action de mise a jour proposee a cote d'une fonction absente"
mutate ../firmware/CMakeLists.txt "(app descriptor).
set(PROJECT_VER \"" "(app descriptor).
set(PROJECT_VER \"0.0.1\")
set(UNUSED_VER \"" "la garde : une fonction declaree pour une version posterieure au firmware"

exit $failed
