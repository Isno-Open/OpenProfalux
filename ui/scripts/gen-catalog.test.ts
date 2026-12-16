// Banc du generateur du catalogue (scripts/gen-catalog.ts). Chaque regle de docs/PROFILES.md
// (section 7) a son temoin : on casse le VRAI catalogue d'une seule facon, et la regle doit le
// refuser avec son message. Puis les deux appels : le generateur lance sur un catalogue casse doit
// sortir en erreur, sans rien engendrer, que la faute soit de forme ou de regle.
//
//   node --test scripts/*.test.ts
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, readFileSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { CAPTURED_COMMANDS, CATALOG_PATH, ENROL_BURST_FIELDS, SCHEMA_PATH, REGION_CHIP, assembled, boardBands, checkCatalog, checkContributed, chipBands, contributedProfiles, checkFirmware, checkSchemaFirmware, checkShape, checkUiFirmware, firmwareLimits, spriteIcons } from './gen-catalog.ts';

/* Les profils du vrai catalogue que ce banc casse, par leur identifiant. */
const PROFILE = { cameReplay: 'came-replay', eveno: 'eveno-enrol', neosol: 'neosol-enrol', profaluxEnrol: 'profalux-enrol', somfy: 'somfy-rts-enrol' } as const;
type Json = Record<string, any>;   // un catalogue qu'on casse expres : sa forme n'est plus garantie
const real = (): Json => JSON.parse(readFileSync(CATALOG_PATH, 'utf8'));
const schema: object = JSON.parse(readFileSync(SCHEMA_PATH, 'utf8'));
const bands = boardBands();
/* Une porteuse au-dessus de toute bande 868 qu'une carte du depot autorise : refusee partout. */
const BAND_868 = '868';
const OUT_OF_BAND_KHZ = Math.max(...bands.filter(b => b.radio === BAND_868).map(b => b.high)) + 1;
const icons = spriteIcons();
const limits = firmwareLimits();
const schemaCommands = (): string[] => JSON.parse(readFileSync(SCHEMA_PATH, 'utf8')).$defs.Command.enum;
const profile = (doc: Json, id: string): Json => doc.profiles.find((p: Json) => p.id === id);

/* La regle refuse ce catalogue, et son message le dit. */
function refuses(doc: Json, pattern: RegExp): void {
  const errors = [...checkShape(doc, schema), ...checkCatalog(doc, bands, icons), ...checkFirmware(doc, limits)];
  assert.ok(errors.some(e => pattern.test(e)), `attendu ${pattern}, obtenu :\n${errors.join('\n') || '(rien)'}`);
}

test('le vrai catalogue passe la forme et les regles', () => {
  assert.deepEqual(checkShape(real(), schema), []);
  assert.deepEqual(checkCatalog(real(), bands, icons), []);
  assert.deepEqual(checkFirmware(real(), limits), []);
});

test('forme : une cle inconnue est refusee', () => {
  const doc = real(); profile(doc, PROFILE.cameReplay).colour = 'bleu';
  refuses(doc, /forme : .*must NOT have additional properties/);
});

test("forme : une cle de type hors de l'alphabet publie est refusee", () => {
  for (const key of ['garage door', 'Volet', '9volet']) {
    const doc = real(); doc.types[key] = doc.types.volet;
    refuses(doc, /forme : \/types property name must be valid/);
  }
});

test('forme : une commande inconnue est refusee', () => {
  const doc = real(); doc.types.volet.buttons[0].command = 'ouvrir';
  refuses(doc, /forme : \/types\/volet\/buttons\/0\/command/);
});

test('type : une commande exposee sans bouton est refusee', () => {
  const doc = real(); doc.types.volet.buttons.pop();
  refuses(doc, /type volet : la commande down n'est portee par aucun bouton/);
});

test('type : un bouton pas a pas sans delai entre appuis est refuse', () => {
  const doc = real(); delete doc.types.portail.buttons[0].press_gap_ms;
  refuses(doc, /type portail : le bouton pas a pas main doit declarer cycle et press_gap_ms/);
});

test("forme : un cycle ne passe que par up, stop et down", () => {
  const doc = real(); doc.types.portail.buttons[0].cycle = ['up', 'prog'];
  refuses(doc, /forme : .*cycle/);
});

test('type : un ouvrant expose toujours up, stop et down', () => {
  const doc = real(); delete doc.types.portail.commands.down;
  refuses(doc, /type portail : un ouvrant exige la commande down/);
});

test('type : une commande exigee qu\'aucun bouton du pave ne porte est refusee', () => {
  const doc = real(); doc.types.volet.buttons = doc.types.volet.buttons.filter((b: Json) => b.command !== 'down');
  refuses(doc, /type volet : la commande down n'est portee par aucun bouton/);
});

test("type et role : une icone hors de la planche est refusee", () => {
  const doc = real(); doc.types.portail.icon = 'portique'; doc.roles.zone.icon = 'piece';
  refuses(doc, /type portail : l'icone portique n'est pas un dessin de la planche/);
  refuses(doc, /role zone : l'icone piece n'est pas un dessin de la planche/);
});

test('type : deux types avec le meme numero legacy sont refuses', () => {
  const doc = real(); doc.types.portail.legacy.code = 0;
  refuses(doc, /types volet et portail : meme numero legacy 0/);
});

test('profil : un protocole inconnu est refuse', () => {
  const doc = real(); profile(doc, PROFILE.cameReplay).protocol = 'nice';
  refuses(doc, /profil came-replay : protocole nice inconnu/);
});

test('profil : un type inconnu est refuse', () => {
  const doc = real(); profile(doc, PROFILE.cameReplay).types = ['garage'];
  refuses(doc, /profil came-replay : type garage inconnu/);
});

test("profil : une methode d'ajout sans procedure dans le protocole est refusee", () => {
  const doc = real(); profile(doc, PROFILE.cameReplay).add = 'enrol';
  refuses(doc, /profil came-replay : le protocole came n'a pas de procedure enrol/);
});

test('profil : un protocole a codes ne porte pas un bouton dont il ne connait pas la commande', () => {
  const doc = real(); profile(doc, PROFILE.somfy).types = ['portail'];
  refuses(doc, /profil somfy-rts-enrol : le protocole rts n'a pas de code pour le bouton main \(step\)/);
});

test('profil : un protocole a boutons libres ne porte pas un bouton que la capture ne sait pas ranger', () => {
  const doc = real();
  const commands: string[] = schemaCommands();
  const extra = commands.find(c => !CAPTURED_COMMANDS.includes(c));
  assert.ok(extra, 'le schema devrait connaitre une commande que la capture ne range pas');
  const type = doc.types[profile(doc, PROFILE.cameReplay).types[0]];
  type.buttons.push({ id: 'extra', command: extra, label: 'Extra', position: { row: 9, col: 0 } });
  refuses(doc, /ne se capture pas/);
});

test('profil : une instruction exigee par la procedure doit exister dans le profil', () => {
  const doc = real(); delete profile(doc, PROFILE.profaluxEnrol).instructions;
  refuses(doc, /profil profalux-enrol : la procedure enrol montre instructions\.gestures/);
});

test("profil : une porteuse hors de la bande qu'une carte autorise est refusee", () => {
  const doc = real(); profile(doc, PROFILE.eveno).radio.freq_khz = OUT_OF_BAND_KHZ;
  refuses(doc, new RegExp(`profil eveno-enrol : ${OUT_OF_BAND_KHZ} kHz hors de toute bande ${BAND_868} autorisee`));
});

test('carte : une carte de region chip prend la plage de la puce ; aucune ne la depasse', () => {
  const chip = chipBands(), limit = chip[BAND_868];
  assert.ok(limit);
  const dir = mkdtempSync(join(tmpdir(), 'boards-'));
  writeFileSync(join(dir, 'diy.json'), JSON.stringify({ region: REGION_CHIP, bands_allowed_khz: [{ radio: BAND_868, carrier_khz: limit.low }] }));
  assert.deepEqual(boardBands(dir, chip), [{ radio: BAND_868, low: limit.low, high: limit.high }]);
  writeFileSync(join(dir, 'diy.json'), JSON.stringify({ bands_allowed_khz: [{ radio: BAND_868, low: limit.low, high: limit.high + 1 }] }));
  assert.throws(() => boardBands(dir, chip), /au-dela de la puce/);
});

test('profil : un champ ni declare ni herite est refuse', () => {
  const doc = real(); delete profile(doc, PROFILE.somfy).radio.freq_khz;
  refuses(doc, /profil somfy-rts-enrol : radio\.freq_khz manquant/);
});

test('heritage : une base absente est refusee', () => {
  const doc = real(); profile(doc, PROFILE.eveno).inherits = 'nulle-part';
  refuses(doc, /profil eveno-enrol : base nulle-part introuvable/);
});

test('heritage : une boucle est refusee', () => {
  const doc = real(); profile(doc, PROFILE.profaluxEnrol).inherits = PROFILE.eveno;
  refuses(doc, /heritage en boucle/);
});

test('heritage : une base qui suit ce qui en herite est refusee (le firmware lit dans l\'ordre)', () => {
  const doc = real();
  const base = doc.profiles.findIndex((p: Json) => p.id === PROFILE.profaluxEnrol);
  const [moved] = doc.profiles.splice(base, 1);
  doc.profiles.push(moved);
  refuses(doc, /profil eveno-enrol : sa base profalux-enrol doit le preceder/);
});

test('heritage : changer la bande de sa base est refuse', () => {
  const doc = real(); profile(doc, PROFILE.eveno).radio.band = '433';
  refuses(doc, /profil eveno-enrol : change la bande de sa base profalux-enrol/);
});

test('heritage : changer le protocole de sa base est refuse', () => {
  const doc = real(); profile(doc, PROFILE.eveno).protocol = 'rts';
  refuses(doc, /profil eveno-enrol : change le protocole de sa base profalux-enrol/);
});

test('profils : un identifiant en double est refuse', () => {
  const doc = real(); profile(doc, PROFILE.eveno).id = PROFILE.neosol;
  refuses(doc, /profil neosol-enrol : identifiant en double/);
});

test('profils : un modele reconnu par deux profils est refuse', () => {
  const doc = real(); profile(doc, PROFILE.neosol).models = ['FranciaFlex M4G'];
  refuses(doc, /profils profalux-enrol et neosol-enrol : meme modele FranciaFlex M4G/);
});

test('firmware : un catalogue plus grand que son lecteur est refuse a la construction', () => {
  const doc = real();
  const base = profile(doc, PROFILE.somfy);
  for (let i = doc.profiles.length; i <= limits.profiles; i++) doc.profiles.push({ ...base, id: `copie-${i}` });
  refuses(doc, new RegExp(`firmware : ${limits.profiles + 1} profils, le lecteur en prend ${limits.profiles}`));
});

test('firmware : un identifiant de profil trop long pour le lecteur est refuse', () => {
  const doc = real(); profile(doc, PROFILE.somfy).id = 'p'.repeat(limits.id);
  refuses(doc, /firmware : identifiant de profil .* trop long/);
});

test('firmware : deux protocoles pour un meme encodeur sont refuses', () => {
  const doc = real(); doc.protocols.copie = { ...doc.protocols.rts };
  refuses(doc, /firmware : deux protocoles pour l'encodeur somfy-rts/);
});

/* L'ordre des modeles est un contrat : une identite d'enrolement garde en NVS le NUMERO de son modele
   (pfx_enrol.c), lu dans le catalogue (catalog.c) dans l'ordre des profils. Ces quatre-la etaient dans
   cet ordre avant le catalogue (v0.2.16) : on ajoute a la fin, on ne reordonne pas. */
test('modeles : les numeros gardes en NVS designent toujours le meme modele', () => {
  const catalog = real().profiles.flatMap((p: Json) => p.models ?? []);
  assert.deepEqual(catalog.slice(0, 4), ['Profalux MAI-EMPX / MUR / NOE', 'FranciaFlex M4G', 'Profalux NeoSol', 'Profalux MAI-RDPX / RDTELPX']);
});

/* Les appels : le generateur lui-meme refuse, sort en erreur et n'engendre rien. */
const script = fileURLToPath(new URL('./gen-catalog.ts', import.meta.url));
function run(doc: Json, schemaDoc?: Json): { code: number; out: string; generated: boolean } {
  const dir = mkdtempSync(join(tmpdir(), 'catalog-'));
  const input = join(dir, 'profiles.json'), output = join(dir, 'catalog.generated.ts'), schemaPath = join(dir, 'profiles.schema.json');
  writeFileSync(input, JSON.stringify(doc));
  writeFileSync(schemaPath, JSON.stringify(schemaDoc ?? schema));
  const r = spawnSync(process.execPath, [script, input, output, schemaPath], { encoding: 'utf8' });
  return { code: r.status ?? -1, out: r.stderr, generated: existsSync(output) };
}

test('appel : le generateur engendre les types du vrai catalogue', () => {
  const r = run(real());
  assert.equal(r.code, 0);
  assert.ok(r.generated);
});

test('appel : une faute de forme fait echouer le generateur, sans rien engendrer', () => {
  const doc = real(); doc.types.volet.positional = 'oui';
  const r = run(doc);
  assert.equal(r.code, 1);
  assert.match(r.out, /forme : \/types\/volet\/positional/);
  assert.equal(r.generated, false);
});

test('appel : une faute de regle fait echouer le generateur, sans rien engendrer', () => {
  const doc = real(); profile(doc, PROFILE.eveno).radio.freq_khz = OUT_OF_BAND_KHZ;
  const r = run(doc);
  assert.equal(r.code, 1);
  assert.match(r.out, /hors de toute bande/);
  assert.equal(r.generated, false);
});

test('appel : un catalogue que le firmware refuserait fait echouer le generateur, sans rien engendrer', () => {
  const doc = real(); doc.protocols.copie = { ...doc.protocols.rts };
  const r = run(doc);
  assert.equal(r.code, 1);
  assert.match(r.out, /deux protocoles pour l'encodeur/);
  assert.equal(r.generated, false);
});

test('firmware : un cycle plus long que le lecteur est refuse a la construction', () => {
  const doc = real(); const b = doc.types.portail.buttons[0];
  b.cycle = Array.from({ length: limits.cycle + 1 }, (_, i) => (i % 2 ? 'stop' : 'up'));
  refuses(doc, new RegExp(`firmware : type portail, cycle de ${limits.cycle + 1} appuis, le lecteur en prend ${limits.cycle}`));
});

test('firmware : un delai entre appuis plus long que le lecteur est refuse', () => {
  const doc = real(); doc.types.portail.buttons[0].press_gap_ms = limits.pressGapMs + 1;
  refuses(doc, /firmware : type portail, press_gap_ms .* au plus/);
});

/* Les parametres d'un protocole au-dela du lecteur (catalog.c, read_protocol) : il viderait le catalogue entier au
   demarrage. Le protocole essaye est le premier qui a une trame d'enrolement en salves, pris dans le vrai catalogue. */
const enrolProtocol = (doc: Json): [string, Json] => {
  const protocols: Json = doc.protocols;
  const found = Object.entries(protocols).find(([k, p]) => !k.startsWith('_') && typeof p?.enrol?.bursts === 'number');
  assert.ok(found, 'le catalogue a un protocole a enrolement en salves');
  return [found[0], found[1]];
};
const PROTOCOL_LIMITS: [string, (p: Json, over: (max: number) => number) => void, () => number][] = [
  ['press.frames', (p, over) => { p.press.frames = over(limits.frames); }, () => limits.frames],
  ['press.gap_us', (p, over) => { p.press.gap_us = over(limits.frameGapUs); }, () => limits.frameGapUs],
  ['enrol.frames_per_burst', (p, over) => { p.enrol.frames_per_burst = over(limits.frames); }, () => limits.frames],
  ['enrol.bursts', (p, over) => { p.enrol.bursts = over(limits.frames); }, () => limits.frames],
  ['enrol.burst_gap_ms', (p, over) => { p.enrol.burst_gap_ms = over(limits.burstGapMs); }, () => limits.burstGapMs],
];
for (const [what, te] of [['au-dessus', () => limits.teMaxUs + 1], ['au-dessous', () => limits.teMinUs - 1]] as const) {
  test(`firmware : un TE de profil ${what} de la plage de la radio est refuse a la construction`, () => {
    const doc = real(); const p = profile(doc, PROFILE.profaluxEnrol);
    p.tx = { ...p.tx, te_us: te() };
    refuses(doc, new RegExp(`firmware : profil ${PROFILE.profaluxEnrol}, tx\\.te_us ${te()}, la radio emet de ${limits.teMinUs} a ${limits.teMaxUs}`));
  });
}

test('firmware : une commande d\'enrolement sans code dans commands est refusee a la construction', () => {
  const doc = real();
  const protocols: Json = doc.protocols;
  const found = Object.entries(protocols).find(([k, p]) => !k.startsWith('_') && typeof p?.enrol?.command === 'string');
  assert.ok(found, 'le catalogue a un protocole a commande d\'enrolement');
  const [key, p] = found;
  delete p.commands[p.enrol.command];
  refuses(doc, new RegExp(`firmware : protocole ${key}, enrol\\.command ${p.enrol.command} sans code dans commands, que le lecteur exige`));
});

test('firmware : un protocole de rejeu sans ecart entre trames est refuse a la construction', () => {
  const doc = real();
  const protocols: Json = doc.protocols;
  const found = Object.entries(protocols).find(([k, p]) => !k.startsWith('_') && limits.gapRequired.includes(p?.encoder));
  assert.ok(found, 'le catalogue a un protocole dont l\'encodeur exige press.gap_us');
  const [key, p] = found;
  delete p.press.gap_us;
  refuses(doc, new RegExp(`firmware : protocole ${key}, encodeur ${p.encoder} sans press\\.gap_us, que le lecteur exige`));
});

for (const field of ENROL_BURST_FIELDS) {
  test(`firmware : enrol.code sans enrol.${field} est refuse a la construction`, () => {
    const doc = real(); const [key, p] = enrolProtocol(doc);
    delete p.enrol[field];
    refuses(doc, new RegExp(`firmware : protocole ${key}, enrol\\.code sans enrol\\.${field}, que le lecteur exige avec lui`));
  });
}
for (const [field, set, max] of PROTOCOL_LIMITS) {
  test(`firmware : ${field} au-dela du lecteur est refuse a la construction`, () => {
    const doc = real(); const [key, p] = enrolProtocol(doc);
    set(p, m => m + 1);
    refuses(doc, new RegExp(`firmware : protocole ${key}, ${field.replace('.', '\\.')} ${max() + 1}, le lecteur en prend ${max()} au plus`));
  });
}
test('firmware : un profil qui declare plus de types que la fiche n\'en retient est refuse', () => {
  const doc = real(); const p = profile(doc, PROFILE.cameReplay);
  p.types = [...p.types, ...Object.keys(doc.types).filter(k => !k.startsWith('_') && !p.types.includes(k))];
  refuses(doc, new RegExp(`firmware : profil ${PROFILE.cameReplay}, ${p.types.length} types, la fiche n'en retient que ${limits.profileTypes}`));
});

test('firmware : deux boutons pas a pas sur un type sont refuses', () => {
  const doc = real(); const b = doc.types.portail.buttons[0];
  doc.types.portail.buttons.push({ ...b, id: 'second', position: { row: 1, col: 0 } });
  refuses(doc, /firmware : type portail, 2 boutons pas a pas, le lecteur en prend 1/);
});

/* Les entites que les essais nomment : la famille et la classe du portail, une classe que le firmware connait
 * hors du catalogue, et des valeurs qu'aucun lecteur ne connait. */
const ENTITY = { cover: 'cover', gate: 'gate', garage: 'garage', unknownClass: 'lumiere', unknownComponent: 'light' } as const;
/* Le schema tel qu'on le lit, a modifier dans un essai. */
const schemaCopy = (): Json => JSON.parse(readFileSync(SCHEMA_PATH, 'utf8'));
/* Les variantes de l'entite (oneOf) : celle d'un cover, qui porte les classes, puis celle de la famille button. */
const variantsOf = (sc: Json): Json[] => sc.$defs.DeviceType.properties.entity.oneOf;
const entityOf = (sc: Json): Json => variantsOf(sc)[0]?.properties;

test("entite : le schema enumere exactement les familles et les classes que le firmware connait", () => {
  assert.deepEqual(checkSchemaFirmware(schemaCopy(), limits), []);
  assert.ok(limits.coverClasses.includes(ENTITY.gate) && limits.components.includes(ENTITY.cover));
});

test("entite : une classe que le schema accepte et pas le firmware est refusee", () => {
  const sc = schemaCopy(); entityOf(sc).device_class.enum.push(ENTITY.unknownClass);
  assert.match(checkSchemaFirmware(sc, limits).join('\n'), new RegExp(`entity\\.device_class enumere .*${ENTITY.unknownClass}`));
});

test("entite : une classe que le firmware connait et que le schema oublie est refusee", () => {
  const sc = schemaCopy(); entityOf(sc).device_class.enum = entityOf(sc).device_class.enum.filter((c: string) => c !== ENTITY.garage);
  assert.match(checkSchemaFirmware(sc, limits).join('\n'), /entity\.device_class/);
});

test("entite : une famille que le firmware n'annonce pas est refusee", () => {
  const sc = schemaCopy(); variantsOf(sc).push({ type: 'object', properties: { component: { const: ENTITY.unknownComponent } } });
  assert.match(checkSchemaFirmware(sc, limits).join('\n'), /entity\.component/);
});

test("appel : un schema qui diverge du firmware fait echouer le generateur, sans rien engendrer", () => {
  const sc = schemaCopy(); entityOf(sc).device_class.enum.push(ENTITY.unknownClass);
  const r = run(real(), sc);
  assert.equal(r.code, 1);
  assert.match(r.out, /entity\.device_class/);
  assert.equal(r.generated, false);
});

test("forme : une classe d'entite inconnue est refusee", () => {
  const doc = real(); doc.types.portail.entity.device_class = ENTITY.unknownClass;
  refuses(doc, /forme : \/types\/portail\/entity\/device_class/);
});

/* Les profils proposes (profiles/<id>.json) : des profils derives, controles comme sur le boitier, puis assembles. */
const CONTRIB = { base: 'essai-base', child: 'a-essai-enfant' } as const;   // l'enfant se range AVANT sa base
function contribDir(files: Json[]): string {
  const dir = mkdtempSync(join(tmpdir(), 'profiles-'));
  for (const p of files) writeFileSync(join(dir, `${String(p.id)}.json`), JSON.stringify(p));
  return dir;
}
const derived = (id: string, base: string): Json => ({ id, inherits: base, name: id });

test('propose : les regles d\'un profil derive, lues dans catalog.h', () => {
  const bad = (p: Json, file = `${String(p.id)}.json`): string[] => checkContributed([{ file, profile: p }], limits);
  assert.deepEqual(bad(derived(CONTRIB.base, PROFILE.profaluxEnrol)), []);
  assert.match(bad({ ...derived(CONTRIB.base, PROFILE.profaluxEnrol), protocol: 'rts' }).join(), /champ non modifiable dans un profil derive \(protocol\)/);
  assert.match(bad({ ...derived(CONTRIB.base, PROFILE.profaluxEnrol), models: ['m'] }).join(), /\(models\)/);
  assert.match(bad({ ...derived(CONTRIB.base, PROFILE.profaluxEnrol), radio: { band: '433' } }).join(), /seules la porteuse/);
  assert.match(bad({ id: CONTRIB.base, name: 'n' }).join(), /inherits/);
  assert.match(bad(derived(CONTRIB.base, PROFILE.profaluxEnrol), 'autre.json').join(), /nom du fichier/);
});

test('propose : l\'assemblage met une base avant ce qui en derive, et refuse une base absente', () => {
  const dir = contribDir([derived(CONTRIB.base, PROFILE.profaluxEnrol), derived(CONTRIB.child, CONTRIB.base)]);
  assert.deepEqual(contributedProfiles(dir).map(c => c.file), [`${CONTRIB.child}.json`, `${CONTRIB.base}.json`]);
  const { doc, error } = assembled(CATALOG_PATH, dir);
  assert.equal(error, '');
  const profiles: unknown = doc && typeof doc === 'object' && 'profiles' in doc ? doc.profiles : null;
  assert.ok(Array.isArray(profiles));
  const ids: string[] = profiles.map((p: Json) => p.id);
  assert.ok(ids.indexOf(CONTRIB.base) >= 0 && ids.indexOf(CONTRIB.base) < ids.indexOf(CONTRIB.child));
  assert.match(assembled(CATALOG_PATH, contribDir([derived(CONTRIB.base, 'absent')])).error, /sans base connue/);
});

test('appel : un profil propose fautif fait echouer le generateur, sans rien engendrer', () => {
  const dir = mkdtempSync(join(tmpdir(), 'catalog-'));
  const input = join(dir, 'profiles.json'), output = join(dir, 'catalog.generated.ts'), schemaPath = join(dir, 'profiles.schema.json');
  writeFileSync(input, JSON.stringify(real()));
  writeFileSync(schemaPath, JSON.stringify(schema));
  const bad = contribDir([{ ...derived(CONTRIB.base, PROFILE.profaluxEnrol), radio: { freq_khz: OUT_OF_BAND_KHZ } }]);
  const r = spawnSync(process.execPath, [script, input, output, schemaPath, bad], { encoding: 'utf8' });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /hors de toute bande/);
  assert.equal(existsSync(output), false);
});

test('appel : un profil propose qui change son protocole fait echouer le generateur', () => {
  const dir = mkdtempSync(join(tmpdir(), 'catalog-'));
  const input = join(dir, 'profiles.json'), output = join(dir, 'catalog.generated.ts'), schemaPath = join(dir, 'profiles.schema.json');
  writeFileSync(input, JSON.stringify(real()));
  writeFileSync(schemaPath, JSON.stringify(schema));
  const bad = contribDir([{ ...derived(CONTRIB.base, PROFILE.profaluxEnrol), protocol: 'rts' }]);
  const r = spawnSync(process.execPath, [script, input, output, schemaPath, bad], { encoding: 'utf8' });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /champ non modifiable/);
  assert.equal(existsSync(output), false);
});

/* La modulation (modulation.h, catalog.c) : un protocole natif l'impose, un profil de copie la choisit. */
const MOD = { ook: 'OOK', fsk: '2-FSK', unknown: '4-FSK' } as const;
const PROTO = { profalux: 'profalux', came: 'came' } as const;
const firmwareRefuses = (doc: Json, pattern: RegExp): void => {
  const errors = checkFirmware(doc, limits);
  assert.ok(errors.some(e => pattern.test(e)), `attendu ${pattern}, obtenu :\n${errors.join('\n') || '(rien)'}`);
};

test('modulation : le vrai catalogue, natif par son protocole, copie par son profil', () => {
  assert.deepEqual(checkFirmware(real(), limits), []);
  assert.ok(limits.modulations.includes(MOD.ook) && limits.modulations.includes(MOD.fsk) && !limits.modulations.includes(MOD.unknown));
});

test('modulation : un protocole natif sans modulation, ou un protocole de copie qui en impose une, est refuse', () => {
  const a = real(); delete a.protocols[PROTO.profalux].modulation;
  firmwareRefuses(a, /protocole profalux, protocole natif sans modulation/);
  const b = real(); b.protocols[PROTO.came].modulation = MOD.ook;
  firmwareRefuses(b, /protocole came, modulation declaree alors que c'est le profil/);
});

test('modulation : un profil natif ne la porte pas, un profil de copie la porte, avec sa deviation en FSK seulement', () => {
  const a = real(); profile(a, PROFILE.profaluxEnrol).radio.modulation = MOD.ook;
  firmwareRefuses(a, /profil profalux-enrol, modulation imposee par le protocole/);
  const b = real(); delete profile(b, PROFILE.cameReplay).radio.modulation;
  firmwareRefuses(b, /profil came-replay, profil de copie sans modulation/);
  const c = real(); profile(c, PROFILE.cameReplay).radio.modulation = MOD.fsk;
  firmwareRefuses(c, /profil came-replay, deviation exigee en FSK/);
  const d = real(); profile(d, PROFILE.cameReplay).radio.deviation_khz = limits.deviationMinKhz;
  firmwareRefuses(d, /profil came-replay, deviation exigee en FSK, interdite en OOK/);
  const e = real(); Object.assign(profile(e, PROFILE.cameReplay).radio, { modulation: MOD.fsk, deviation_khz: limits.deviationMinKhz });
  assert.deepEqual(checkFirmware(e, limits), []);
});

test('modulation : un derive qui change de modulation n\'herite pas la deviation de sa base', () => {
  const doc = real();
  Object.assign(profile(doc, PROFILE.cameReplay).radio, { modulation: MOD.fsk, deviation_khz: limits.deviationMinKhz });
  doc.profiles.push({ ...derived(CONTRIB.child, PROFILE.cameReplay), radio: { modulation: MOD.ook } });
  assert.deepEqual(checkFirmware(doc, limits), []);
  doc.profiles.push({ ...derived(CONTRIB.base, PROFILE.cameReplay), radio: { modulation: MOD.fsk } });
  firmwareRefuses(doc, new RegExp(`profil ${CONTRIB.base}, deviation exigee en FSK`));
});

test('modulation : le schema enumere exactement celles du firmware, et ses bornes de deviation', () => {
  const sc = schemaCopy(); sc.$defs.Modulation.enum.push(MOD.unknown);
  assert.match(checkSchemaFirmware(sc, limits).join('\n'), /Modulation enumere .*4-FSK/);
  const sd = schemaCopy(); sd.$defs.Radio.properties.deviation_khz.maximum = limits.deviationMaxKhz + 1;
  assert.match(checkSchemaFirmware(sd, limits).join('\n'), /radio\.deviation_khz/);
});

test("modulation : l'interface nomme exactement celles du firmware", () => {
  assert.deepEqual(checkUiFirmware(limits), []);
  assert.match(checkUiFirmware(limits, { modulations: [...limits.modulations, MOD.unknown], withDeviation: limits.withDeviation }).join(), /MODULATION nomme/);
  assert.match(checkUiFirmware(limits, { modulations: limits.modulations, withDeviation: [] }).join(), /MODULATIONS_WITH_DEVIATION/);
});

/* L'encodeur a code fixe (fixed_code.h, catalog.c) : son protocole declare la forme de sa trame. */
const FIXED = { protocol: 'came-top432' } as const;

test('code fixe : le vrai catalogue declare la trame CAME, que le firmware lit', () => {
  assert.ok(real().protocols[FIXED.protocol].frame);
  assert.ok(limits.frameEncoders.includes(real().protocols[FIXED.protocol].encoder));
  assert.deepEqual(checkFirmware(real(), limits), []);
});

test('code fixe : sans trame, avec un 0 et un 1 de meme impulsion haute, ou une trame sur un autre encodeur, refuse', () => {
  const a = real(); delete a.protocols[FIXED.protocol].frame;
  firmwareRefuses(a, /protocole came-top432, encodeur fixed-code sans frame/);
  /* meme impulsion haute, creux different : s'emettrait, mais ne se decoderait pas */
  const b = real(), zero = b.protocols[FIXED.protocol].frame.zero;
  b.protocols[FIXED.protocol].frame.one = [zero[0], zero[1] + 1];
  firmwareRefuses(b, /protocole came-top432, frame : un 0 et un 1 de meme impulsion haute/);
  const c = real(); c.protocols[PROTO.came].frame = real().protocols[FIXED.protocol].frame;
  firmwareRefuses(c, /protocole came, frame declaree pour un encodeur qui ne la lit pas/);
});

test('code fixe : une cellule ou un nombre de bits au-dela du lecteur est refuse par la forme', () => {
  const a = real(); a.protocols[FIXED.protocol].frame.zero = [limits.cellUnitsMax + 1, 1];
  refuses(a, /zero/);
  const b = real(); b.protocols[FIXED.protocol].frame.bits = limits.frameBitsMax + 1;
  refuses(b, /bits/);
});

test('code fixe : le schema borne la trame comme le firmware', () => {
  const sc = schemaCopy(); sc.$defs.Frame.properties.bits.maximum = limits.frameBitsMax + 1;
  assert.match(checkSchemaFirmware(sc, limits).join('\n'), /Frame\.bits\.maximum/);
  const so = schemaCopy(); so.$defs.Frame.properties.order.enum.push('milieu');
  assert.match(checkSchemaFirmware(so, limits).join('\n'), /Frame\.order/);
});

/* Le pave d'un profil (docs/PROFILES.md, section 5.1) : controle comme celui d'un type, sur le profil lui-meme. */
const REMOTE = 'remote-copy-433';
test("profil : un bouton press sans libelle est refuse", () => {
  const doc = real(); delete profile(doc, REMOTE).buttons[0].label;
  refuses(doc, /profil remote-copy-433 : le bouton press a n'a pas de libelle/);
});

test("profil : un bouton de profil ne choisit pas sa cle de capture", () => {
  const doc = real(); profile(doc, REMOTE).buttons[1].capture = 'up';
  refuses(doc, /profil remote-copy-433 : capture est reserve aux boutons par defaut d'un type/);
});

test("profil : un pave de portail qui ne porte pas toutes les commandes du type est refuse", () => {
  const doc = real();
  profile(doc, PROFILE.cameReplay).buttons = [{ id: 'up', command: 'up', position: { row: 0, col: 0 } }];
  refuses(doc, /profil came-replay : la commande stop n'est portee par aucun bouton/);
});
