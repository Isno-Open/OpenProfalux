// Les essais du profil derive (src/lib/user-profile.ts), sur le vrai catalogue : le profil enregistre ne porte que ce
// qui differe de sa base, et il se relit tel qu'il a ete ecrit.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { basename } from 'node:path';
import { CATALOG_PATH, CONTRIB_DIR } from './gen-catalog.ts';
import { PROFILE_ID, TEST_STATUS, baseValues, catalogWithUser, contributionText, contributionUrl, idFromName, isReplaced, toDraft, toProfile, type Draft } from '../src/lib/user-profile.ts';
import type { Catalog, Profile } from '../src/api/catalog.generated.ts';
import { CONTRIB_DIR as UI_CONTRIB_DIR, MODULATION, PROJECT_BRANCH, PROJECT_REPO } from '../src/domain.ts';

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

test('proposer : la page de GitHub cree <id>.json dans le dossier que le generateur assemble, avec le profil tel quel', () => {
  assert.ok(base);
  const b = baseValues(base);
  const p = toProfile({ ...toDraft(b, undefined, USER_ID), freq_khz: OTHER_FREQ }, b);
  const url = new URL(contributionUrl(p, { repo: PROJECT_REPO, branch: PROJECT_BRANCH, dir: UI_CONTRIB_DIR }));
  assert.ok(url.pathname.endsWith(`/${basename(CONTRIB_DIR)}`), url.pathname);
  assert.equal(url.searchParams.get('filename'), `${USER_ID}.json`);
  assert.equal(url.searchParams.get('value'), contributionText(p));
  assert.deepEqual(JSON.parse(url.searchParams.get('value') ?? ''), p);
});

/* Une copie (son protocole laisse le profil choisir sa modulation) : le rejeu CAME livre, en OOK. */
const copyBase = resolved.find(p => p.radio?.modulation !== undefined && !p.inherits);
const DEVIATION_KHZ = 20;

test('modulation : une copie passe en 2-FSK avec sa deviation, et se relit telle quelle', () => {
  assert.ok(copyBase);
  const b = baseValues(copyBase);
  assert.equal(b.modulation, MODULATION.ook);
  const p = toProfile({ ...toDraft(b, undefined, USER_ID), modulation: MODULATION.fsk2, deviation_khz: DEVIATION_KHZ }, b);
  assert.deepEqual(p.radio, { modulation: MODULATION.fsk2, deviation_khz: DEVIATION_KHZ });
  assert.deepEqual(toProfile(toDraft(b, p), b), p);
});

test('modulation : changer de modulation redit la deviation, meme egale a celle de la base', () => {
  assert.ok(copyBase);
  const fskBase = { ...baseValues(copyBase), modulation: MODULATION.fsk2, deviation_khz: DEVIATION_KHZ };
  const p = toProfile({ ...toDraft(fskBase, undefined, USER_ID), modulation: MODULATION.gfsk, deviation_khz: DEVIATION_KHZ }, fskBase);
  assert.deepEqual(p.radio, { modulation: MODULATION.gfsk, deviation_khz: DEVIATION_KHZ });
  const same = toProfile({ ...toDraft(fskBase, undefined, USER_ID), deviation_khz: DEVIATION_KHZ }, fskBase);
  assert.equal(same.radio, undefined);
});

test('profils sans base : ecartes du catalogue, avec ceux qui en derivent, dans l\'ordre comme le boitier', () => {
  const builtin = doc.profiles, root = builtin[0];
  assert.ok(root);
  const absent = `${root.id}-absent`;
  assert.ok(!builtin.some(p => p.id === absent));
  const mine = (id: string, inherits: string): Profile => ({ id, name: id, inherits });
  const ok = mine('mine-ok', root.id), child = mine('mine-child', 'mine-ok');
  const orphan = mine('mine-orphan', absent), orphanChild = mine('mine-orphan-child', 'mine-orphan');
  const early = mine('mine-early', 'mine-late'), late = mine('mine-late', root.id);   /* sa base vient apres lui */
  const r = catalogWithUser(doc, [ok, child, orphan, orphanChild, early, late]);
  assert.deepEqual(r.catalog.profiles.map(p => p.id), [...builtin.map(p => p.id), ok.id, child.id, late.id]);
  assert.deepEqual(r.orphans.map(p => p.id), [orphan.id, orphanChild.id, early.id]);
  /* Le catalogue rendu se resout : l'heritage ne leve plus rien. */
  assert.doesNotThrow(() => detect.resolveProfiles(r.catalog));
  assert.throws(() => detect.resolveProfiles({ ...doc, profiles: [...builtin, orphan] }));
});

/* Les boutons d'une telecommande copiee (docs/PROFILES.md, section 5.1) : remplaces en entier, ou herites. */
const REMOTE_BASE = 'remote-copy-433';
test('boutons : une telecommande derivee qui ne les touche pas les herite ; changes, ils partent en entier', () => {
  const remote = resolved.find(p => p.id === REMOTE_BASE);
  assert.ok(remote?.buttons);
  const b = baseValues(remote);
  assert.equal(toProfile(toDraft(b, undefined, USER_ID), b).buttons, undefined);
  const [first, ...rest] = remote.buttons;
  const renamed = { ...toDraft(b, undefined, USER_ID), buttons: [{ ...first, label: 'Lumière' }, ...rest] satisfies Draft['buttons'] };
  const p = toProfile(renamed, b);
  assert.equal(p.buttons?.length, remote.buttons.length);
  assert.equal(p.buttons?.[0]?.label, 'Lumière');
  assert.deepEqual(toDraft(b, p).buttons, p.buttons);
});
