// Les essais du pave d'un profil (src/lib/pad.ts) : la place suit le rang, un id donne ne bouge plus, le nom se
// mesure comme le firmware le mesure.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { PAD_COLUMNS, labelTooLong, nextButtonId, padButtonsOf, padSource } from '../src/lib/pad.ts';
import { PAD_LIMITS, type Button } from '../src/api/catalog.generated.ts';
import { COMMAND } from '../src/domain.ts';

const press = (id: string): Button => ({ id, command: COMMAND.press, label: id, position: { row: 9, col: 9 } });

test('pave : la place de chaque bouton suit son rang, PAD_COLUMNS par rangee', () => {
  const list = padButtonsOf(Array.from({ length: 10 }, (_, i) => press(`b${i + 1}`)));
  assert.deepEqual(list[0]?.position, { row: 0, col: 0 });
  assert.deepEqual(list[PAD_COLUMNS]?.position, { row: 1, col: 0 });
  assert.deepEqual(list[9]?.position, { row: Math.floor(9 / PAD_COLUMNS), col: 9 % PAD_COLUMNS });
});

test("pave : un id libre ne reprend pas celui d'un bouton present, meme apres un retrait", () => {
  assert.equal(nextButtonId([]), 'b1');
  assert.equal(nextButtonId([press('b1'), press('b3')]), 'b2');
  assert.equal(nextButtonId([press('b1'), press('b2')]), 'b3');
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
  assert.deepEqual(padSource('telecommande', typeButtons), typeButtons);
});
