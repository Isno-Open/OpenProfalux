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
fresh; mutate "$m/web_ui.c" "        if (shutters_attach_remote(device, hex, learned, sizeof(learned), &why) == 0) {" "        if ((why = NULL, learned[0] = 0, 1)) {"
expect_fail "association annoncee sans shutters_attach_remote"
fresh; mutate "$m/web_ui.c" "    char name[SH_ID_LEN];
    strlcpy(name, jstr(j, \"id\") ?: \"\", sizeof(name));" "    const char *name = jstr(j, \"id\") ?: \"\";"
expect_fail "association visant le nom demande, pas l'identifiant cree"
fresh; mutate "$m/web_ui.c" "        eremote_open();
        pfx_enrol_forget();" "        pfx_enrol_forget();"
expect_fail "capture qui n'ouvre pas la session"
fresh; mutate "$m/web_ui.c" "        eremote_captured(rem);" ""
expect_fail "session qui ignore la telecommande captee"
fresh; mutate "$m/web_ui.c" "        eremote_captured(rem);" "        eremote_captured(rem); eremote_heard(rem, (uint8_t)bits_lsb(bits, 60, 4));"
expect_fail "trame de capture comptee comme entendue par le suivi"
fresh; mutate "$m/shutters.c" "    if (observer) observer(serial, button);" ""
expect_fail "ecoute qui ne transmet rien a l'observateur"
fresh; mutate "$m/shutters.c" "    radio_set_listening(s_log_frames || s_air_observer != NULL);" "    radio_set_listening(s_log_frames);"
expect_fail "ecoute eteinte pendant la session (option capture coupee)"
fresh; mutate "$m/web_ui.c" "    int listen_s = eremote_follow_up();" "    eremote_close(); int listen_s = 0;"
expect_fail "ecoute coupee des l'enregistrement (rien a completer)"
fresh; mutate "$m/web_ui.c" "    eremote_listen_for_locked(ER_SESSION_MS);" ""
expect_fail "ecoute forcee sans echeance"
fresh; mutate "$m/web_ui.c" "    bool due = s_eremote_until_ms && eremote_now_ms() >= s_eremote_until_ms;" "    bool due = true;"
expect_fail "echeance perimee qui coupe une session rouverte"
fresh; mutate "$m/web_ui.c" "    ESP_LOGE(TAG, \"enrolement : pas de minuterie, l'ecoute n'est pas forcee (option « capture » requise)\");" "    ESP_LOGE(TAG, \"enrolement : pas de minuterie\"); shutters_observe_air(eremote_heard);"
expect_fail "observateur pose sans echeance quand la minuterie manque"
fresh; mutate "$m/web_ui.c" "    er_close(&s_eremote);
    s_eremote_until_ms = 0;
    shutters_observe_air(NULL);" "    er_close(&s_eremote);
    s_eremote_until_ms = 0;"
expect_fail "echeance qui ne rend pas l'ecoute"

# La regle elle-meme.
fresh; mutate "$m/enrol_remote.c" "    if (kept > 1 || !captured || t->overflow) return ER_FOLLOW_CHOOSE;" "    if (kept > 1 || t->overflow) return ER_FOLLOW_CHOOSE;"
expect_fail "une seule restante, pas la captee, associee d'office"
fresh; mutate "$m/enrol_remote.c" "    if (kept > 1 || !captured || t->overflow) return ER_FOLLOW_CHOOSE;" "    if (!captured || t->overflow) return ER_FOLLOW_CHOOSE;"
expect_fail "plusieurs telecommandes : la captee associee sans choix"
fresh; mutate "$m/enrol_remote.c" "        if (excluded && excluded(t->remotes[i].serial, ctx)) continue;" ""
expect_fail "exclusion retiree (identite a nous, captee ignoree)"
fresh; mutate "$m/enrol_remote.c" "    if (!er_is_open(t, now_ms)) return ER_FOLLOW_NONE;
    int kept" "    int kept"
expect_fail "decision prise sur une session expiree"
fresh; mutate "$m/enrol_remote.c" "        if (!t->captured || serial != t->captured) return false;" "        return false;"
expect_fail "captee perdue quand la liste deborde"
fresh; mutate "$m/enrol_remote.c" "    if (!bit || !serial || !er_is_open(t, now_ms)) return false;" "    if (!serial) return false;"
expect_fail "trames retenues hors session, ou bouton sans commande retenu"
fresh; mutate "$m/enrol_remote.c" "    return t->open && now_ms - t->opened_ms <= ER_SESSION_MS;" "    return t->open;"
expect_fail "session laissee ouverte qui n'expire jamais"
fresh; mutate "$m/enrol_remote.c" "    case ER_FOLLOW_CHOOSE:   return ER_FOLLOW_NAME_CHOOSE;" "    case ER_FOLLOW_CHOOSE:   return ER_FOLLOW_NAME_ATTACHED;"
expect_fail "choix annonce comme une association"
fresh; mutate "$m/enrol_remote.c" "    memset(t, 0, sizeof(*t));
    t->open = true;" "    t->open = true;"
expect_fail "recapture qui garde la session d'avant"
fresh; mutate "$m/pfx_buttons.c" "if (!strcmp(PFX_MOVES[i].action, action)) return PFX_MOVES[i].button;" "if (!strcmp(PFX_MOVES[i].action, action)) return PFX_BTN_UP;"
expect_fail "commande lue par son nom vers le mauvais bouton"

exit $fail
