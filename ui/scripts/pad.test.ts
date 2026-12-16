// Les essais du pave d'un profil (src/lib/pad.ts) : la place suit le rang, un id donne ne bouge plus, le nom se
// mesure comme le firmware le mesure.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { PAD_COLUMNS, devicePad, labelTooLong, missingCommands, nextButtonId, profileCopyOf, padSource, samePlace, stepTemplate } from '../src/lib/pad.ts';
import { PAD_LIMITS, type Button } from '../src/api/catalog.generated.ts';
import { COMMAND } from '../src/domain.ts';

const press = (id: string): Button => ({ id, command: COMMAND.pulse, label: id, position: { row: 9, col: 9 } });

const at = (b: Button, row: number, col: number): Button => ({ ...b, position: { row, col } });

test('pave : deux boutons a la meme place sont signales, par le second', () => {
  assert.equal(samePlace([at(press('a'), 0, 0), at(press('b'), 0, 1)]), '');
  assert.equal(samePlace([at(press('a'), 1, 2), at(press('b'), 0, 1), at(press('c'), 1, 2)]), 'c');
});

test("pave : une commande exigee par le type et qu'aucun bouton ne porte est signalee", () => {
  const move = (c: 'up' | 'stop' | 'down'): Button => ({ id: c, command: c, position: { row: 0, col: 0 } });
  const required = [COMMAND.up, COMMAND.stop, COMMAND.down];
  assert.deepEqual(missingCommands([move('up'), move('down')], required), [COMMAND.stop]);
  const step: Button = { id: 'main', command: COMMAND.step, cycle: ['up', 'stop', 'down', 'stop'], press_gap_ms: 1, position: { row: 0, col: 0 } };
  assert.deepEqual(missingCommands([step], required), [], 'un pas a pas porte les commandes de son cycle');
  assert.deepEqual(missingCommands([press('a')], []), [], 'une telecommande n\'exige rien');
});

test('pave : le gabarit du pas a pas vient du catalogue, sinon pas de pas a pas', () => {
  assert.equal(stepTemplate([[press('a')]]), null);
  const step: Button = { id: 'main', command: COMMAND.step, cycle: ['up', 'down'], press_gap_ms: 1234, position: { row: 0, col: 0 } };
  assert.deepEqual(stepTemplate([[press('a')], [step]]), { cycle: ['up', 'down'], press_gap_ms: 1234 });
});

test("pave : un id neuf ne reprend jamais celui d'un bouton present, ni d'un retire", () => {
  const first = nextButtonId([], 1000);
  assert.match(first, /^b[a-z0-9]+$/);
  assert.notEqual(nextButtonId([press(first)], 1000), first, 'pris : le suivant');
  /* retirer b(1000) puis ajouter plus tard : l'instant a avance, l'id aussi */
  assert.notEqual(nextButtonId([], 2000), first);
  assert.ok(nextButtonId([], 36 ** 9).length <= 15, 'tient dans les 15 caracteres du firmware');
});

test("pave : recopier un pave de type garde la cle de capture comme id, sans `capture`", () => {
  const typePad: Button[] = [{ id: 'main', command: COMMAND.step, capture: COMMAND.up, cycle: ['up', 'down'], press_gap_ms: 1, position: { row: 0, col: 0 } }];
  const copy = profileCopyOf(typePad);
  assert.equal(copy[0]?.id, COMMAND.up, 'la trame captee sous up reste celle de ce bouton');
  assert.equal(copy[0]?.capture, undefined, 'un profil ne declare pas capture');
  assert.equal(profileCopyOf([press('a')])[0]?.id, 'a');
});

test('pave : un nom se mesure en octets, comme le lecteur du firmware', () => {
  assert.equal(labelTooLong('a'.repeat(PAD_LIMITS.labelBytes), PAD_LIMITS.labelBytes), false);
  assert.equal(labelTooLong('a'.repeat(PAD_LIMITS.labelBytes + 1), PAD_LIMITS.labelBytes), true);
  assert.equal(labelTooLong('é'.repeat(Math.floor(PAD_LIMITS.labelBytes / 2) + 1), PAD_LIMITS.labelBytes), true);
});

test("pave : celui du profil s'il en declare pour ce type, sinon celui du type", () => {
  const typeButtons = [press('up')], own = [press('a'), press('b')];
  assert.deepEqual(padSource('telecommande', typeButtons, { types: ['telecommande'], buttons: own }), own);
  assert.deepEqual(padSource('portail', typeButtons, { types: ['telecommande'], buttons: own }), typeButtons);
  assert.deepEqual(padSource('telecommande', typeButtons, { types: ['telecommande'] }), typeButtons);
  assert.deepEqual(padSource('telecommande', typeButtons, undefined), typeButtons);
});

test("pave d'un appareil : les boutons du profil, ranges par leur place, chacun avec sa cle de capture", () => {
  const typeButtons: Button[] = [{ id: 'main', command: COMMAND.step, position: { row: 0, col: 0 }, capture: COMMAND.up }];
  const own: Button[] = [{ ...press('b'), position: { row: 0, col: 1 } }, { ...press('a'), position: { row: 0, col: 0 } }];
  const fromType = devicePad('portail', typeButtons, undefined, () => 'Portail');
  assert.deepEqual(fromType, [{ id: 'main', cmd: COMMAND.step, label: 'Portail', key: COMMAND.up, row: 0, col: 0 }]);
  const fromProfile = devicePad('telecommande', typeButtons, { types: ['telecommande'], buttons: own }, () => '');
  assert.deepEqual(fromProfile.map(b => [b.id, b.key, b.row, b.col]), [['a', 'a', 0, 0], ['b', 'b', 0, 1]], 'chacun garde sa place declaree');
});
