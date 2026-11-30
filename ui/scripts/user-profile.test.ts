// Les essais du profil derive (src/lib/user-profile.ts), sur le vrai catalogue : le profil enregistre ne porte que ce
// qui differe de sa base, et il se relit tel qu'il a ete ecrit.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { CATALOG_PATH } from './gen-catalog.ts';
import { PROFILE_ID, TEST_STATUS, baseValues, idFromName, isReplaced, toDraft, toProfile, type Draft } from '../src/lib/user-profile.ts';
import type { Catalog, Profile } from '../src/api/catalog.generated.ts';

const doc: Catalog = JSON.parse(readFileSync(CATALOG_PATH, 'utf8'));
const detect = createRequire(import.meta.url)(fileURLToPath(new URL('../../firmware/main/web/pyramid-detect.js', import.meta.url)));
const resolved: Profile[] = detect.resolveProfiles(doc);
/* Une base qui a des reglages d'emission (TE) : un profil KeeLoq livre. */
const base = resolved.find(p => p.tx?.te_us !== undefined && !p.inherits);
const USER_ID = 'mon-volet';
const OTHER_FREQ = 868330;

test('un brouillon neuf herite de tout : le profil ne porte que son identite, son nom et son statut', () => {
  assert.ok(base);
  const b = baseValues(base);
  const p = toProfile(toDraft(b, undefined, USER_ID), b);
  assert.deepEqual(Object.keys(p).sort(), ['id', 'inherits', 'name', 'test']);
  assert.equal(p.inherits, base.id);
  assert.equal(p.test?.status, TEST_STATUS.untested);
});

test('une valeur egale a la base reste heritee ; une valeur differente est ecrite', () => {
  assert.ok(base);
  const b = baseValues(base);
  const draft = { ...toDraft(b, undefined, USER_ID), freq_khz: b.freq_khz, te_us: (b.te_us ?? 0) + 10 };
  assert.equal(isReplaced(draft, b, 'freq_khz'), false);
  assert.equal(isReplaced(draft, b, 'te_us'), true);
  const p = toProfile(draft, b);
  assert.equal(p.radio, undefined);
  assert.equal(p.tx?.te_us, (b.te_us ?? 0) + 10);
});

test('un profil enregistre se relit tel quel', () => {
  assert.ok(base);
  const b = baseValues(base);
  const draft: Draft = { ...toDraft(b, undefined, USER_ID), brand: 'Franciaflex', freq_khz: OTHER_FREQ, gestures: ['geste'], tested: true };
  const p = toProfile(draft, b);
  assert.deepEqual(toProfile(toDraft(b, p), b), p);
  assert.equal(p.test?.status, TEST_STATUS.tested);
});

test('un identifiant tire d\'un nom suit le motif du schema', () => {
  for (const name of ['Volet Franciaflex', '  Été 2026 !', 'a--b']) assert.match(idFromName(name), PROFILE_ID, name);
  const schema = JSON.parse(readFileSync(new URL('../../firmware/main/web/profiles.schema.json', import.meta.url), 'utf8'));
  assert.equal(PROFILE_ID.source, schema.$defs.Profile.properties.id.pattern);
});
