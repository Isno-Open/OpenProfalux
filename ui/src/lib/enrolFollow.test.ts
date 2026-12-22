// Essais de l'affichage de la telecommande d'origine a l'enrolement (enrolFollow.ts) et de la lecture des
// commandes d'un pave (moves.ts). Les reponses sont celles du firmware (web_ui.c, follow_original_remote).
import { beforeAll, describe, expect, it, vi } from 'vitest';
import { COMMAND, FLAG, FOLLOW, LANG, TONE } from '../domain';
import type { PfxHeardRemote, PfxSaveReply } from '../api/types';
import { setLang } from '../i18n/index';
import { attachedView, choiceLabel, deviceSettingsLabel, followView, goneView, heardView, listeningOff } from './enrolFollow';
import { movesOf, symbols } from './moves';

/* Les attendus sont en francais, quelle que soit la langue du poste. */
beforeAll(() => {
  vi.stubGlobal('document', { documentElement: { lang: '' } });
  setLang(LANG.fr);
});

const REMOTE = '0x054CA93', NEIGHBOUR = '0x0BEC235', DEVICE = 'Salon';
const ALL = [COMMAND.up, COMMAND.stop, COMMAND.down].join(',');
const UP_DOWN = [COMMAND.up, COMMAND.down].join(',');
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
    const v = followView({ ok: 1, follow: FOLLOW.attached, remote: REMOTE, learned: UP_DOWN }, DEVICE, true);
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
    expect(v?.text).not.toContain(deviceSettingsLabel());
  });
  it('une seule entendue, pas la captee : choix, et la porteuse mise en cause', () => {
    const v = followView({ ok: 1, follow: FOLLOW.choose, candidates: [heard(NEIGHBOUR, COMMAND.up, false)] }, DEVICE, true);
    expect(v?.choices?.length).toBe(1);
    expect(v?.text).toContain(deviceSettingsLabel());
  });
  it('aucune telecommande : dit ou l\'associer plus tard, et ou regler la radio', () => {
    const v = followView({ ok: 1, follow: FOLLOW.none }, DEVICE, true);
    expect(v?.text).toContain('Associer à un volet');
    expect(v?.text).toContain(deviceSettingsLabel());
    expect(v?.choices).toBeUndefined();
  });
  it('association refusee : la raison du boitier, et rien d\'invente sans elle', () => {
    expect(followView({ ok: 1, follow: FOLLOW.failed, remote: REMOTE, why: 'volet inconnu' }, DEVICE, true)?.text).toContain('(volet inconnu)');
    expect(followView({ ok: 1, follow: FOLLOW.failed, remote: REMOTE }, DEVICE, true)?.text).toContain('associée. ');
  });
  it('reponse sans decision : rien a afficher', () => {
    const reply: PfxSaveReply = { ok: 1 };
    expect(followView(reply, DEVICE, true)).toBeNull();
  });
});

describe('ecoute RF permanente', () => {
  it('coupee : associee ou a choisir, l\'ecran dit que la position ne suivra pas', () => {
    expect(followView({ ok: 1, follow: FOLLOW.attached, remote: REMOTE, learned: ALL }, DEVICE, false)?.listeningOff).toBe(true);
    expect(followView({ ok: 1, follow: FOLLOW.choose, candidates: [] }, DEVICE, false)?.listeningOff).toBe(true);
  });
  it('allumee, ou etat pas encore lu : rien d\'affirme', () => {
    expect(followView({ ok: 1, follow: FOLLOW.attached, remote: REMOTE, learned: ALL }, DEVICE, true)?.listeningOff).toBe(false);
    expect(followView({ ok: 1, follow: FOLLOW.attached, remote: REMOTE, learned: ALL }, DEVICE, undefined)?.listeningOff).toBe(false);
    expect(listeningOff(undefined)).toBe(false);
    expect(followView({ ok: 1, follow: FOLLOW.none }, DEVICE, false)?.listeningOff).toBeUndefined();
  });
});

describe('attachedView, apres « Completer le suivi » ou un choix', () => {
  it('toutes les commandes rangees : complet', () => {
    expect(attachedView(NEIGHBOUR, DEVICE, ALL, true).complete).toBeUndefined();
  });
  it('rien range : tout manque', () => {
    expect(attachedView(REMOTE, DEVICE, '', true).complete?.missing).toEqual([COMMAND.up, COMMAND.stop, COMMAND.down]);
  });
  it('volet renomme ou supprime : le dit', () => {
    expect(goneView(DEVICE).text).toContain(`« ${DEVICE} » n'existe plus`);
  });
});

describe('heardView, pendant la session', () => {
  it('rien entendu par le suivi : la porteuse mise en cause', () => {
    const v = heardView(undefined);
    expect(v.tone).toBe(TONE.neutral);
    expect(v.text).toContain(deviceSettingsLabel());
  });
  it('la captee, arret manquant : demande d\'appuyer sur ■', () => {
    const v = heardView([heard(REMOTE, UP_DOWN, true)]);
    expect(v.tone).toBe(TONE.warning);
    expect(v.text).toContain('elle sera associée');
    expect(v.text).toContain('Appuie aussi sur ■');
  });
  it('la captee complete', () => { expect(heardView([heard(REMOTE, ALL, true)]).tone).toBe(TONE.ok); });
  it('une seule entendue, pas la captee : pas d\'association annoncee', () => {
    const v = heardView([heard(NEIGHBOUR, ALL, false)]);
    expect(v.text).not.toContain('elle sera associée');
    expect(v.text).toContain('tu choisiras');
  });
  it('plusieurs : annonce le choix', () => {
    const v = heardView([heard(REMOTE, ALL, true), heard(NEIGHBOUR, COMMAND.up, false)]);
    expect(v.text).toContain(NEIGHBOUR);
    expect(v.text).toContain('tu choisiras');
  });
});

describe('choiceLabel', () => {
  it('serial, nom connu, capture, commandes vues', () => {
    expect(choiceLabel(heard(REMOTE, UP_DOWN, true), 'Salon')).toBe(`${REMOTE} « Salon » · captée · ▲ ▼`);
    expect(choiceLabel(heard(NEIGHBOUR, '', false), '')).toBe(NEIGHBOUR);
  });
});
