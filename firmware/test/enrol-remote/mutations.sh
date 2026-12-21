#!/usr/bin/env bash
# Temoins de mutation du banc enrol_remote : chaque defaut est injecte dans une COPIE de firmware/main, et
# run.sh doit ECHOUER dessus. Rend 1 si une mutation passe inapercue, ou si un motif n'est plus trouve (le
# temoin serait vide : a mettre a jour avec le code).
#
#   firmware/test/enrol-remote/mutations.sh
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
m="$work/main"
fresh() { rm -rf "$m"; cp -r "$root/firmware/main" "$m"; }
bench() { "$here/run.sh" "$m" >/dev/null 2>&1; }
expect_fail() {
  if bench; then echo "FAIL temoin : $1, passe inapercu"; fail=1; else echo "ok   temoin : $1, vu"; fi
}

fresh
if ! bench; then echo "FAIL : le banc echoue deja sur la copie non mutee"; exit 1; fi

# L'APPEL : l'enregistrement du volet enrole doit associer la telecommande.
fresh; mutate "$m/web_ui.c" "        follow_original_remote(name, &id, o);" ""
expect_fail "enregistrement du volet enrole sans association"
fresh; mutate "$m/web_ui.c" "        if (shutters_attach_remote(name, hex, learned, sizeof(learned), &why) == 0) {" "        if ((why = NULL, learned[0] = 0, 1)) {"
expect_fail "association annoncee sans shutters_attach_remote"
fresh; mutate "$m/web_ui.c" "        eremote_open();
        pfx_enrol_forget();" "        pfx_enrol_forget();"
expect_fail "capture qui n'ouvre pas la session"
fresh; mutate "$m/web_ui.c" "    shutters_observe_air(eremote_heard);" ""
expect_fail "session sans observateur de l'ecoute (gestes jamais entendus)"
fresh; mutate "$m/web_ui.c" "        eremote_heard(rem, btn);" ""
expect_fail "trame de la capture hors session"
fresh; mutate "$m/web_ui.c" "        shutters_on_rx(bits, rem, btn, cc1101_get_rssi(), bits_lsb(bits, 0, 32));" ""
expect_fail "trame de la capture hors du journal RF"
fresh; mutate "$m/shutters.c" "    if (observer) observer(serial, button);" ""
expect_fail "ecoute qui ne transmet rien a l'observateur"
fresh; mutate "$m/shutters.c" "    radio_set_listening(s_log_frames || s_air_observer != NULL);" "    radio_set_listening(s_log_frames);"
expect_fail "ecoute eteinte pendant la session (option capture coupee)"

fresh; mutate "$m/web_ui.c" "    eremote_follow_up();
    uint32_t serial = 0;" "    eremote_close();
    uint32_t serial = 0;"
expect_fail "ecoute coupee des l'enregistrement (rien a completer)"
fresh; mutate "$m/web_ui.c" "    eremote_listen_for(ER_SESSION_MS);" ""
expect_fail "ecoute forcee sans echeance"
fresh; mutate "$m/web_ui.c" "    shutters_observe_air(NULL);
    ESP_LOGI" "    ESP_LOGI"
expect_fail "echeance qui ne rend pas l'ecoute"

# La regle elle-meme.
fresh; mutate "$m/enrol_remote.c" "    if (kept > 1 || (kept && t->overflow)) return ER_FOLLOW_CHOOSE;" "    if (kept > 1 && 0) return ER_FOLLOW_CHOOSE;"
expect_fail "plusieurs telecommandes : la derniere associee au hasard"
fresh; mutate "$m/enrol_remote.c" "        if (excluded && excluded(t->remotes[i].serial, ctx)) continue;" ""
expect_fail "notre identite virtuelle comptee comme une telecommande"
fresh; mutate "$m/enrol_remote.c" "    if (!bit || !serial || !er_is_open(t, now_ms)) return false;" "    if (!serial) return false;"
expect_fail "trames retenues hors session, ou bouton sans commande retenu"
fresh; mutate "$m/enrol_remote.c" "    return t->open && now_ms - t->opened_ms <= ER_SESSION_MS;" "    return t->open;"
expect_fail "session laissee ouverte qui n'expire jamais"
fresh; mutate "$m/enrol_remote.c" "    case ER_FOLLOW_CHOOSE:   return ER_FOLLOW_NAME_CHOOSE;" "    case ER_FOLLOW_CHOOSE:   return ER_FOLLOW_NAME_ATTACHED;"
expect_fail "choix annonce comme une association"
fresh; mutate "$m/enrol_remote.c" "    memset(t, 0, sizeof(*t));
    t->open = true;" "    t->open = true;"
expect_fail "recapture qui garde la session d'avant"

exit $fail
