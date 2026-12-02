// Les essais de la procedure d'ajout (src/lib/procedure.ts) : sur le vrai catalogue, chaque profil propose a l'ajout
// deroule une procedure complete, avec les textes de son moteur. Puis les regles une par une.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { CATALOG_PATH } from './gen-catalog.ts';
import { INSTRUCTION_SOURCE, STEP_KIND, resolveProcedure, retryFrom, type ProcedureStep } from '../src/lib/procedure.ts';
import type { Catalog, Profile, Step } from '../src/api/catalog.generated.ts';

const doc: Catalog = JSON.parse(readFileSync(CATALOG_PATH, 'utf8'));
/* L'heritage des profils, par le meme fichier que le boitier et l'interface (firmware/main/web/pyramid-detect.js). */
const detect = createRequire(import.meta.url)(fileURLToPath(new URL('../../firmware/main/web/pyramid-detect.js', import.meta.url)));
const resolved: Profile[] = detect.resolveProfiles(doc);
const procedureOf = (p: Profile): Step[] | undefined => (p.add && p.protocol ? doc.protocols[p.protocol]?.procedures?.[p.add] : undefined);
const addable = resolved.filter(p => p.add && p.protocol);
const kinds = (steps: ProcedureStep[]): string[] => steps.map(s => s.kind);

test('chaque profil propose a l\'ajout deroule une procedure, terminee par un test', () => {
  assert.ok(addable.length > 0);
  for (const p of addable) {
    const steps = resolveProcedure(procedureOf(p), p.instructions ?? {});
    assert.ok(steps.length > 0, `${p.id} : aucune etape`);
    assert.equal(steps.at(-1)?.kind, STEP_KIND.test, `${p.id} : la procedure ne finit pas par un test`);
    for (const s of steps) if (s.kind === STEP_KIND.instruction) assert.ok(s.text || s.list.length, `${p.id} : consigne vide`);
  }
});

test('les gestes viennent du profil, pas du protocole', () => {
  const withGestures = addable.filter(p => p.instructions?.gestures);
  assert.ok(withGestures.length > 1, 'le catalogue devrait avoir plusieurs profils a gestes');
  for (const p of withGestures) {
    const g = resolveProcedure(procedureOf(p), p.instructions ?? {}).find(s => s.list.length);
    assert.deepEqual(g?.list, p.instructions?.gestures, `${p.id} : ce ne sont pas ses gestes`);
  }
});

const STEPS: Step[] = [
  { step: STEP_KIND.identify, text: 'Appuie.' },
  { step: STEP_KIND.instruction, from: INSTRUCTION_SOURCE.before, optional: true },
  { step: STEP_KIND.emitEnrol, retry: true },
  { step: STEP_KIND.instruction, from: INSTRUCTION_SOURCE.gestures },
  { step: STEP_KIND.confirm, wait_s: 10 },
  { step: STEP_KIND.test },
];

test('une consigne facultative sans texte dans le profil est sautee, presente elle est montree', () => {
  const gestures: [string, ...string[]] = ['Monte.', 'Descends.'];
  const without = resolveProcedure(STEPS, { gestures });
  assert.equal(without.length, STEPS.length - 1);
  assert.ok(!without.some(s => s.kind === STEP_KIND.instruction && s.text));
  const before = 'Avant : descends le volet.';
  const withBefore = resolveProcedure(STEPS, { before, gestures });
  assert.deepEqual(kinds(withBefore), STEPS.map(s => s.step));
  assert.equal(withBefore[1]?.text, before);
  assert.deepEqual(withBefore[3]?.list, gestures);
});

test('l\'attente et la reprise passent de la procedure a l\'etape', () => {
  const steps = resolveProcedure(STEPS, { gestures: ['Monte.'] });
  const confirm = steps.findIndex(s => s.kind === STEP_KIND.confirm);
  assert.equal(steps[confirm]?.waitS, STEPS.find(s => s.step === STEP_KIND.confirm)?.wait_s);
  /* depuis la confirmation, on recommence a l'emission */
  assert.equal(retryFrom(steps, confirm), steps.findIndex(s => s.kind === STEP_KIND.emitEnrol));
  /* sans etape recommencable avant, on reste sur place */
  assert.equal(retryFrom(steps, 0), 0);
});
