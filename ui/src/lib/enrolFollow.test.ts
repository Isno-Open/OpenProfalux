// Essais de l'affichage de la telecommande d'origine a l'enrolement (enrolFollow.ts) et de la lecture des
// commandes d'un pave (moves.ts). Les reponses sont celles du firmware (web_ui.c, follow_original_remote).
import { describe, expect, it } from 'vitest';
import { COMMAND, FLAG, FOLLOW, TONE } from '../domain';
import type { PfxHeardRemote, PfxSaveReply } from '../api/types';
import { attachedView, choiceLabel, followView, heardView } from './enrolFollow';
import { movesOf, symbols } from './moves';

const REMOTE = '0x054CA93', NEIGHBOUR = '0x0BEC235', DEVICE = 'Salon';
const ALL = [COMMAND.up, COMMAND.stop, COMMAND.down].join(',');
const heard = (serial: string, moves: string, captured: boolean): PfxHeardRemote =>
  ({ serial, moves, captured: captured ? FLAG.on : FLAG.off });

describe('movesOf', () => {
  it('rend les commandes dans l\'ordre du pave, et celles qui manquent', () => {
    expect(movesOf(`${COMMAND.down},${COMMAND.up}`)).toEqual({ found: [COMMAND.up, COMMAND.down], missing: [COMMAND.stop] });
    expect(movesOf(undefined).missing).toEqual([COMMAND.up, COMMAND.stop, COMMAND.down]);
    expect(symbols(movesOf(ALL).found)).toBe('▲ ■ ▼');
  });
});

describe('followView, apres l\'enregistrement', () => {
  it('telecommande associee avec ses trois commandes : rien a completer', () => {
    const v = followView({ ok: 1, follow: FOLLOW.attached, remote: REMOTE, learned: ALL }, DEVICE, true);
    expect(v?.tone).toBe(TONE.ok);
    expect(v?.text).toContain(REMOTE);
    expect(v?.text).toContain('▲ ■ ▼ suivis');
    expect(v?.complete).toBeUndefined();
  });
  it('arret jamais entendu : le dit, et propose de completer avec cette telecommande', () => {
    const v = followView({ ok: 1, follow: FOLLOW.attached, remote: REMOTE, learned: `${COMMAND.up},${COMMAND.down}` }, DEVICE, true);
    expect(v?.tone).toBe(TONE.warning);
    expect(v?.complete).toEqual({ serial: REMOTE, missing: [COMMAND.stop] });
    expect(v?.text).toContain('■ pas entendu');
    expect(v?.text).toContain('Compléter le suivi');
  });
  it('plusieurs telecommandes : le choix, sans rien deviner', () => {
    const candidates = [heard(REMOTE, ALL, true), heard(NEIGHBOUR, COMMAND.down, false)];
    const v = followView({ ok: 1, follow: FOLLOW.choose, candidates }, DEVICE, true);
    expect(v?.choices).toEqual(candidates);
    expect(v?.complete).toBeUndefined();
  });
  it('aucune telecommande : dit ou l\'associer plus tard', () => {
    const v = followView({ ok: 1, follow: FOLLOW.none }, DEVICE, true);
    expect(v?.text).toContain('Associer à un volet');
    expect(v?.text).toContain('Système › Appareil');
    expect(v?.choices).toBeUndefined();
  });
  it('association refusee : la raison du boitier', () => {
    const v = followView({ ok: 1, follow: FOLLOW.failed, remote: REMOTE, why: 'volet inconnu' }, DEVICE, true);
    expect(v?.tone).toBe(TONE.danger);
    expect(v?.text).toContain('volet inconnu');
  });
  it('reponse sans decision : rien a afficher', () => {
    const reply: PfxSaveReply = { ok: 1 };
    expect(followView(reply, DEVICE, true)).toBeNull();
  });
});

describe('ecoute RF permanente coupee', () => {
  it('telecommande associee ou a choisir : l\'ecran dit que la position ne suivra pas', () => {
    expect(followView({ ok: 1, follow: FOLLOW.attached, remote: REMOTE, learned: ALL }, DEVICE, false)?.listeningOff).toBe(true);
    expect(followView({ ok: 1, follow: FOLLOW.choose, candidates: [] }, DEVICE, false)?.listeningOff).toBe(true);
  });
  it('ecoute allumee, ou rien d\'associe : rien a dire', () => {
    expect(followView({ ok: 1, follow: FOLLOW.attached, remote: REMOTE, learned: ALL }, DEVICE, true)?.listeningOff).toBe(false);
    expect(followView({ ok: 1, follow: FOLLOW.none }, DEVICE, false)?.listeningOff).toBeUndefined();
  });
});

describe('attachedView, apres « Completer le suivi » ou un choix', () => {
  it('toutes les commandes rangees : complet', () => {
    expect(attachedView(NEIGHBOUR, DEVICE, ALL).complete).toBeUndefined();
  });
  it('rien range : tout manque', () => {
    expect(attachedView(REMOTE, DEVICE, '').complete?.missing).toEqual([COMMAND.up, COMMAND.stop, COMMAND.down]);
  });
});

describe('heardView, pendant la session', () => {
  it('rien entendu', () => { expect(heardView(undefined).tone).toBe(TONE.neutral); });
  it('une telecommande, arret manquant : demande d\'appuyer sur ■', () => {
    const v = heardView([heard(REMOTE, `${COMMAND.up},${COMMAND.down}`, true)]);
    expect(v.tone).toBe(TONE.warning);
    expect(v.text).toContain(REMOTE);
    expect(v.text).toContain('Appuie aussi sur ■');
  });
  it('une telecommande complete', () => { expect(heardView([heard(REMOTE, ALL, true)]).tone).toBe(TONE.ok); });
  it('plusieurs : annonce le choix', () => {
    const v = heardView([heard(REMOTE, ALL, true), heard(NEIGHBOUR, COMMAND.up, false)]);
    expect(v.text).toContain(NEIGHBOUR);
    expect(v.text).toContain('tu choisiras');
  });
});

describe('choiceLabel', () => {
  it('serial, nom connu, capture, commandes vues', () => {
    expect(choiceLabel(heard(REMOTE, `${COMMAND.up},${COMMAND.down}`, true), 'Salon')).toBe(`${REMOTE} « Salon » · captée · ▲ ▼`);
    expect(choiceLabel(heard(NEIGHBOUR, '', false), '')).toBe(NEIGHBOUR);
  });
});
