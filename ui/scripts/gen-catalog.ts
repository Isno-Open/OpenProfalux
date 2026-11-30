// Controle le catalogue (firmware/main/web/profiles.json) et engendre ses types TypeScript
// (src/api/catalog.generated.ts, jamais commis). Lance par « npm run gen », donc avant chaque
// verification de types et chaque construction de l'interface.
//
//   node scripts/gen-catalog.ts [catalogue] [sortie]
//
// Deux controles, contre le MEME schema que celui que verra un profil utilisateur :
//   1. la forme : profiles.schema.json (ajv) ;
//   2. les regles qui relient les parties (docs/PROFILES.md, section 7) : checkCatalog.
// Une seule erreur suffit a refuser : rien n'est engendre, et le code de sortie vaut 1.
import { createRequire } from 'node:module';
import { COMMAND, MOVE_COMMANDS } from '../src/domain.ts';
import { existsSync, mkdtempSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { spawnSync } from 'node:child_process';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { Ajv2020 } from 'ajv/dist/2020.js';
import { compile, type JSONSchema } from 'json-schema-to-typescript';

const here = dirname(fileURLToPath(import.meta.url));
const WEB = join(here, '../../firmware/main/web');
const BOARDS = join(here, '../../boards');
const SPRITE = join(here, '../src/assets/icons.svg.txt');
const CATALOG_H = join(here, '../../firmware/main/catalog.h');
const TX_TE_H = join(here, '../../firmware/main/tx_te.h');   // la plage de TE que la radio emet
export const CATALOG_PATH = join(WEB, 'profiles.json');
export const SCHEMA_PATH = join(WEB, 'profiles.schema.json');
const OUT_PATH = join(here, '../src/api/catalog.generated.ts');
/* Les profils proposes, un par fichier (tools/assemble_profiles.py les ajoute au catalogue embarque). */
export const CONTRIB_DIR = join(here, '../../profiles');
const ASSEMBLE = join(here, '../../tools/assemble_profiles.py');

/* La seule resolution des heritages du projet : celle que l'interface et la detection utilisent. */
const require = createRequire(import.meta.url);
const detect: { resolveProfiles: (doc: unknown) => unknown[] } = require(join(WEB, 'pyramid-detect.js'));
const { resolveProfiles } = detect;

type Json = Record<string, unknown>;
const isObj = (x: unknown): x is Json => x !== null && typeof x === 'object' && !Array.isArray(x);
const obj = (x: unknown): Json => (isObj(x) ? x : {});
const list = (x: unknown): unknown[] => (Array.isArray(x) ? x : []);
const entries = (x: unknown): [string, Json][] => Object.entries(obj(x)).filter(([k]) => !k.startsWith('_')).map(([k, v]) => [k, obj(v)]);

/* Valeurs du catalogue que les regles nomment (les memes que le schema enumere). */
const BUTTONS = { fixed: 'fixed', free: 'free' } as const;
const STEP_COMMAND = COMMAND.step;
const STEP_INSTRUCTION = 'instruction';
/* Ce qu'une capture sait ranger pour un protocole a boutons libres (rejeu brut) : une trame par commande up, stop et
   down (rejeu_cmds du firmware), le bouton pas a pas sous up. Un autre bouton serait propose a la capture sans pouvoir
   y etre enregistre ni emis (revue de la PR #156). */
export const CAPTURED_COMMANDS: readonly string[] = [...MOVE_COMMANDS, STEP_COMMAND];

/** Bande autorisee d'une radio, telle qu'une carte la declare (boards/<carte>.json). */
export interface BandAllowed { radio: string; low: number; high: number }

/* Ce que la puce radio sait emettre, par radio de carte (boards/chips/cc1101.json, fiche du fabricant). */
const CHIP = join(BOARDS, 'chips', 'cc1101.json');
/* Une carte de cette region n'ecrit pas ses bornes : elle prend celles de la puce. OpenProfalux ne regle pas ce que
   la loi de chaque pays permet ; une carte qui a une conformite a tenir (la Super) declare sa propre plage. */
export const REGION_CHIP = 'chip';
export function chipBands(path = CHIP): Record<string, { low: number; high: number }> {
  const bands = obj(obj(JSON.parse(readFileSync(path, 'utf8'))).bands_khz);
  return Object.fromEntries(Object.entries(bands).map(([radio, b]) => {
    const r = obj(b);
    if (typeof r.low !== 'number' || typeof r.high !== 'number') throw new Error(`${path} : ${radio} {low, high} attendu`);
    return [radio, { low: r.low, high: r.high }];
  }));
}

/** Les bandes autorisees d'une carte (boards/<carte>.json). Aucune ne depasse ce que la puce sait emettre. */
export function bandsOfBoard(board: unknown, name: string, chip = chipBands()): BandAllowed[] {
  const b0 = obj(board);
  return list(b0.bands_allowed_khz).map(b => {
    const band = obj(b);
    if (typeof band.radio !== 'string') throw new Error(`${name} : bands_allowed_khz {radio} attendu`);
    const limit = chip[band.radio];
    if (!limit) throw new Error(`${name} : radio ${band.radio} inconnue de la puce`);
    if (b0.region === REGION_CHIP) return { radio: band.radio, low: limit.low, high: limit.high };
    if (typeof band.low !== 'number' || typeof band.high !== 'number') throw new Error(`${name} : bands_allowed_khz {radio, low, high} attendu`);
    if (band.low < limit.low || band.high > limit.high) throw new Error(`${name} : radio ${band.radio} declaree de ${band.low} a ${band.high} kHz, au-dela de la puce (${limit.low} a ${limit.high})`);
    return { radio: band.radio, low: band.low, high: band.high };
  });
}
const boardFiles = (dir: string): string[] => readdirSync(dir).filter(f => f.endsWith('.json')).sort();
const readBoard = (dir: string, f: string): unknown => JSON.parse(readFileSync(join(dir, f), 'utf8'));
/** Les bandes autorisees de toutes les cartes du depot. */
export function boardBands(dir = BOARDS, chip = chipBands()): BandAllowed[] {
  return boardFiles(dir).flatMap(f => bandsOfBoard(readBoard(dir, f), f, chip));
}

/** Les dessins de la planche du projet (symboles i-<nom>), que les types et les roles nomment. */
export function spriteIcons(path = SPRITE): string[] {
  return [...readFileSync(path, 'utf8').matchAll(/<symbol\b[^>]*\bid="i-([^"]+)"/g)].map(m => m[1] ?? '');
}

/** Les limites du lecteur du firmware (catalog.h) : un catalogue qui les depasse serait refuse EN ENTIER au
 *  demarrage, et le boitier n'emettrait plus rien. On les lit dans l'en-tete, leur seule definition. */
export interface FirmwareLimits {
  profiles: number; types: number; models: number; id: number; name: number; cycle: number; pressGapMs: number;
  /** les bornes des parametres d'un protocole (catalog.c, read_protocol) */
  code: number; frames: number; frameGapUs: number; burstGapMs: number;
  /** les types qu'un profil peut declarer : la fiche n'en retient que ce nombre */
  profileTypes: number;
  /** les encodeurs dont le protocole doit declarer press.gap_us */
  gapRequired: string[];
  /** la plage de TE d'un profil (tx_te.h) */
  teMinUs: number; teMaxUs: number;
  /** les familles d'entites Home Assistant que le firmware sait annoncer, et les classes d'un cover */
  components: string[]; coverClasses: string[];
  /** ce qu'un profil derive peut porter (catalog_load_user) : ses champs, ceux de radio, ceux de tx */
  derivedKeys: string[]; derivedRadioKeys: string[]; derivedTxKeys: string[];
}
export function firmwareLimits(path = CATALOG_H, tePath = TX_TE_H): FirmwareLimits {
  const text = readFileSync(path, 'utf8') + '\n' + readFileSync(tePath, 'utf8');
  const value = (name: string): number => {
    const m = new RegExp(`#define\\s+${name}\\s+(\\d+)`).exec(text);
    if (!m?.[1]) throw new Error(`${path} : ${name} introuvable`);
    return Number(m[1]);
  };
  const names = (name: string): string[] => {
    const m = new RegExp(`#define\\s+${name}\\s+(.+)`).exec(text);
    const found = m?.[1] ? [...m[1].matchAll(/"([^"]+)"/g)].map(x => x[1] ?? '') : [];
    if (!found.length) throw new Error(`${path} : ${name} introuvable`);
    return found;
  };
  return { components: names('CATALOG_COMPONENTS'), coverClasses: names('CATALOG_COVER_CLASSES'), profiles: value('CATALOG_PROFILES_MAX'), types: value('CATALOG_TYPES_MAX'), models: value('CATALOG_MODELS_MAX'),
    id: value('CATALOG_ID_MAX'), name: value('CATALOG_NAME_MAX'), cycle: value('CATALOG_CYCLE_MAX'), pressGapMs: value('CATALOG_PRESS_GAP_MAX_MS'),
    code: value('CATALOG_CODE_MAX'), frames: value('CATALOG_FRAMES_MAX'), frameGapUs: value('CATALOG_FRAME_GAP_MAX_US'), burstGapMs: value('CATALOG_BURST_GAP_MAX_MS'),
    profileTypes: value('CATALOG_PROFILE_TYPES_MAX'), gapRequired: names('CATALOG_GAP_REQUIRED_ENCODERS'),
    teMinUs: value('TX_TE_MIN_US'), teMaxUs: value('TX_TE_MAX_US'),
    derivedKeys: names('CATALOG_DERIVED_KEYS'), derivedRadioKeys: names('CATALOG_DERIVED_RADIO_KEYS'), derivedTxKeys: names('CATALOG_DERIVED_TX_KEYS') };
}

/** Les profils proposes (profiles/<id>.json), dans l'ordre de leur nom de fichier, avec ce nom. */
export function contributedProfiles(dir = CONTRIB_DIR): { file: string; profile: unknown }[] {
  if (!existsSync(dir)) return [];
  return readdirSync(dir).filter(f => f.endsWith('.json')).sort().map(file => ({ file, profile: JSON.parse(readFileSync(join(dir, file), 'utf8')) }));
}
/** Un profil propose est un profil DERIVE, comme celui qu'on ecrit sur le boitier : les memes regles que
 *  catalog_load_user, lues dans catalog.h. Le reste (base, bande, type, plafonds) se controle sur le catalogue assemble. */
function checkDerived(label: string, profile: unknown, limits: FirmwareLimits): string[] {
  const p = obj(profile);
  const outside = (o: Record<string, unknown>, allowed: string[]): string[] => Object.keys(o).filter(k => !allowed.includes(k));
  return [
    ...(typeof p.inherits !== 'string' ? [`${label} : un profil propose derive d'un profil existant (inherits)`] : []),
    ...outside(p, limits.derivedKeys).map(k => `${label} : champ non modifiable dans un profil derive (${k})`),
    ...outside(obj(p.radio), limits.derivedRadioKeys).map(k => `${label} : radio : seule la porteuse se change (${k})`),
    ...outside(obj(p.tx), limits.derivedTxKeys).map(k => `${label} : tx : champ inconnu (${k})`),
  ];
}
export function checkContributed(list: { file: string; profile: unknown }[], limits: FirmwareLimits): string[] {
  return list.flatMap(({ file, profile }) => [
    ...(`${String(obj(profile).id)}.json` !== file ? [`${file} : le nom du fichier doit etre l'identifiant du profil`] : []),
    ...checkDerived(file, profile, limits),
  ]);
}

/** Les cartes qui declarent leurs profils (champ profiles de boards/<carte>.json, ecrit par le fabricant de la carte).
 *  Ils ne vont que dans le firmware de cette carte (tools/assemble_profiles.py). */
export interface BoardProfiles { file: string; path: string; board: unknown; profiles: unknown[] }
export function boardProfiles(dir = BOARDS): BoardProfiles[] {
  return boardFiles(dir).map(file => ({ file, path: join(dir, file), board: readBoard(dir, file) }))
    .filter(b => obj(b.board).profiles !== undefined)
    .map(b => ({ ...b, profiles: list(obj(b.board).profiles) }));
}
/** Un profil de carte suit les regles d'un profil derive, et emet dans une bande que CETTE carte autorise : le
 *  controle du catalogue ne demande qu'une bande autorisee par une carte, n'importe laquelle. */
export function checkBoardProfiles(b: BoardProfiles, doc: unknown, limits: FirmwareLimits, chip = chipBands()): string[] {
  const own = b.profiles.flatMap((p, i) => checkDerived(`${b.file} : profiles[${i}]`, p, limits));
  if (own.length || !doc) return own;
  const bands = bandsOfBoard(b.board, b.file, chip);
  const ids = new Set(b.profiles.map(p => obj(p).id));
  return resolveProfiles(doc).map(obj).filter(p => ids.has(p.id)).flatMap(p => {
    const radio = obj(p.radio), f = Number(radio.freq_khz);
    return bands.some(x => x.radio === radio.band && x.low <= f && f <= x.high) ? []
      : [`${b.file} : profil ${String(p.id)} : ${f} kHz hors des bandes que la carte autorise`];
  });
}

/** Le catalogue que le firmware embarque, assemble par SON outil (tools/assemble_profiles.py) : on controle ce qui
 *  sera embarque, dans le meme ordre, et l'assemblage n'est ecrit qu'une fois. Un refus de l'outil est une erreur. */
export function assembled(catalogPath = CATALOG_PATH, dir = CONTRIB_DIR, board = ''): { doc: unknown; error: string } {
  const out = join(mkdtempSync(join(tmpdir(), 'catalog-')), 'profiles.json');
  const r = spawnSync('python3', [ASSEMBLE, catalogPath, dir, out, ...(board ? [board] : [])], { encoding: 'utf8' });
  if (r.status !== 0) return { doc: null, error: `assemblage : ${(r.stderr || r.stdout || String(r.error)).trim()}` };
  return { doc: JSON.parse(readFileSync(out, 'utf8')), error: '' };
}

/** Ce que le lecteur du firmware accepte (catalog.c) : tailles, et un protocole au plus par encodeur. */
/** Ce que le lecteur exige avec enrol.code (catalog.c, read_protocol) : la trame d'enrolement en salves. */
export const ENROL_BURST_FIELDS = ['frames_per_burst', 'bursts', 'burst_gap_ms'] as const;

export function checkFirmware(doc: unknown, limits: FirmwareLimits): string[] {
  const errors: string[] = [];
  const root = obj(doc);
  const profiles = list(root.profiles).map(obj);
  const types = entries(root.types);
  const models = profiles.flatMap(p => list(p.models).map(String));
  if (profiles.length > limits.profiles) errors.push(`firmware : ${profiles.length} profils, le lecteur en prend ${limits.profiles}`);
  if (types.length > limits.types) errors.push(`firmware : ${types.length} types, le lecteur en prend ${limits.types}`);
  if (models.length > limits.models) errors.push(`firmware : ${models.length} modeles, le lecteur en prend ${limits.models}`);
  const tooLong = (what: string, s: string, max: number): void => {
    if (new TextEncoder().encode(s).length >= max) errors.push(`firmware : ${what} « ${s} » trop long (moins de ${max} octets)`);
  };
  for (const p of profiles) {
    tooLong('identifiant de profil', String(p.id), limits.id);
    if (typeof p.brand === 'string') tooLong('marque', p.brand, limits.name);
    const te = obj(p.tx).te_us;
    if (typeof te === 'number' && (te < limits.teMinUs || te > limits.teMaxUs)) errors.push(`firmware : profil ${String(p.id)}, tx.te_us ${te}, la radio emet de ${limits.teMinUs} a ${limits.teMaxUs}`);
    if (list(p.types).length > limits.profileTypes) errors.push(`firmware : profil ${String(p.id)}, ${list(p.types).length} types, la fiche n'en retient que ${limits.profileTypes}`);
  }
  for (const [key] of types) tooLong('cle de type', key, limits.id);
  // un bouton pas a pas au plus par type, dont le cycle et le delai tiennent dans le lecteur (catalog.c, read_type)
  for (const [key, t] of types) {
    const steps = list(t.buttons).map(obj).filter(b => Array.isArray(b.cycle));
    if (steps.length > 1) errors.push(`firmware : type ${key}, ${steps.length} boutons pas a pas, le lecteur en prend 1`);
    for (const b of steps) {
      if (list(b.cycle).length > limits.cycle) errors.push(`firmware : type ${key}, cycle de ${list(b.cycle).length} appuis, le lecteur en prend ${limits.cycle}`);
      if (typeof b.press_gap_ms === 'number' && b.press_gap_ms > limits.pressGapMs) errors.push(`firmware : type ${key}, press_gap_ms ${b.press_gap_ms}, le lecteur en prend ${limits.pressGapMs} au plus`);
    }
  }
  for (const m of models) tooLong('modele', m, limits.name);
  // les parametres de chaque protocole tiennent dans le lecteur (catalog.c, read_protocol) : au-dela, il viderait le
  // catalogue entier au demarrage
  for (const [key, p] of entries(root.protocols)) {
    const over = (what: string, v: unknown, max: number): void => {
      if (typeof v === 'number' && v > max) errors.push(`firmware : protocole ${key}, ${what} ${v}, le lecteur en prend ${max} au plus`);
    };
    for (const [cmd, c] of entries(p.commands)) over(`commands.${cmd}.code`, obj(c).code, limits.code);
    const press = obj(p.press), enrol = obj(p.enrol);
    over('press.frames', press.frames, limits.frames);
    over('press.gap_us', press.gap_us, limits.frameGapUs);
    if (press.gap_us === undefined && limits.gapRequired.includes(String(p.encoder))) errors.push(`firmware : protocole ${key}, encodeur ${String(p.encoder)} sans press.gap_us, que le lecteur exige`);
    over('enrol.code', enrol.code, limits.code);
    // une commande d'enrolement (Somfy PROG) est l'une des commandes du protocole, avec son code
    if (enrol.command !== undefined && obj(p.commands)[String(enrol.command)] === undefined)
      errors.push(`firmware : protocole ${key}, enrol.command ${String(enrol.command)} sans code dans commands, que le lecteur exige`);
    // une trame d'enrolement en salves se decrit entiere : le lecteur exige les trois avec le code
    if (enrol.code !== undefined)
      for (const f of ENROL_BURST_FIELDS) if (enrol[f] === undefined) errors.push(`firmware : protocole ${key}, enrol.code sans enrol.${f}, que le lecteur exige avec lui`);
    over('enrol.frames_per_burst', enrol.frames_per_burst, limits.frames);
    over('enrol.bursts', enrol.bursts, limits.frames);
    over('enrol.burst_gap_ms', enrol.burst_gap_ms, limits.burstGapMs);
  }
  const encoders = entries(root.protocols).map(([, p]) => String(p.encoder));
  for (const e of new Set(encoders)) if (encoders.filter(x => x === e).length > 1) errors.push(`firmware : deux protocoles pour l'encodeur ${e}`);
  return errors;
}

/** Le schema enumere les entites que le firmware sait annoncer (catalog.h), ni plus ni moins : une classe que le
 *  schema accepterait et pas le lecteur ferait refuser tout le catalogue au demarrage ; l'inverse cacherait aux
 *  auteurs de types une classe que le boitier connait. */
export function checkSchemaFirmware(schema: unknown, limits: FirmwareLimits): string[] {
  const entity = obj(obj(obj(obj(obj(schema).$defs).DeviceType).properties).entity);
  const enumOf = (key: string): string[] => list(obj(obj(entity.properties)[key]).enum).map(String);
  const same = (a: readonly string[], b: readonly string[]): boolean => a.length === b.length && [...a].sort().every((x, i) => x === [...b].sort()[i]);
  const errors: string[] = [];
  if (!same(enumOf('component'), limits.components))
    errors.push(`schema : entity.component enumere ${enumOf('component').join(', ')}, le firmware annonce ${limits.components.join(', ')}`);
  if (!same(enumOf('device_class'), limits.coverClasses))
    errors.push(`schema : entity.device_class enumere ${enumOf('device_class').join(', ')}, le firmware connait ${limits.coverClasses.join(', ')}`);
  return errors;
}

/** La forme : le catalogue contre son schema. Rend les erreurs, vide si tout va bien. */
export function checkShape(doc: unknown, schema: object): string[] {
  const ajv = new Ajv2020({ allErrors: true, strict: true });
  const validate = ajv.compile(schema);
  if (validate(doc)) return [];
  return (validate.errors ?? []).map(e => `forme : ${e.instancePath || '/'} ${e.message ?? ''}`);
}

/** Les regles qui relient les parties du catalogue (docs/PROFILES.md, section 7). */
export function checkCatalog(doc: unknown, bands: readonly BandAllowed[], icons: readonly string[]): string[] {
  const errors: string[] = [];
  const fail = (msg: string): void => { errors.push(msg); };
  const root = obj(doc);
  const protocols = new Map(entries(root.protocols));
  const types = new Map(entries(root.types));

  // types : chaque commande exposee est portee par un bouton ; un bouton pas a pas a un cycle et un delai.
  // (secure et cycle ne citent que up, stop et down, que tout type expose : le schema suffit)
  const legacyCodes = new Map<number, string>();
  for (const [key, type] of types) {
    const commands = Object.keys(obj(type.commands));
    const carried = new Set<string>();
    const ids = new Set<string>();
    for (const b of list(type.buttons).map(obj)) {
      const id = String(b.id), command = String(b.command);
      if (ids.has(id)) fail(`type ${key} : bouton ${id} en double`);
      ids.add(id);
      if (command === STEP_COMMAND) {
        if (!Array.isArray(b.cycle) || typeof b.press_gap_ms !== 'number') fail(`type ${key} : le bouton pas a pas ${id} doit declarer cycle et press_gap_ms`);
        // le schema limite le cycle aux commandes que tout type expose (up, stop, down)
        for (const c of list(b.cycle)) carried.add(String(c));
      } else {
        if (b.cycle !== undefined || b.press_gap_ms !== undefined) fail(`type ${key} : cycle et press_gap_ms sont reserves a un bouton pas a pas (${id})`);
        if (!commands.includes(command) && b.label === undefined) fail(`type ${key} : le bouton ${id} emet ${command}, sans libelle ni commande du type qui en donne un`);
        carried.add(command);
      }
    }
    for (const c of commands) if (!carried.has(c)) fail(`type ${key} : la commande ${c} n'est portee par aucun bouton`);
    const travel = obj(type.travel_s);
    if (type.travel_s !== undefined && !(Number(travel.min) < Number(travel.max))) fail(`type ${key} : travel_s demande min < max`);
    const legacy = obj(type.legacy);
    if (typeof legacy.code === 'number') {
      const other = legacyCodes.get(legacy.code);
      if (other) fail(`types ${other} et ${key} : meme numero legacy ${legacy.code}`);
      legacyCodes.set(legacy.code, key);
    }
  }

  // icones : un dessin de la planche, pour chaque type et chaque role
  for (const [kind, set] of [['type', types], ['role', new Map(entries(root.roles))]] as const) {
    for (const [key, x] of set) if (!icons.includes(String(x.icon))) fail(`${kind} ${key} : l'icone ${String(x.icon)} n'est pas un dessin de la planche (ui/src/assets/icons.svg.txt)`);
  }

  // profils : resolus par la meme fonction que l'interface (une base absente ou une boucle leve ici)
  const raw = list(root.profiles).map(obj);
  const seen = new Set<string>();
  for (const p of raw) {
    const id = String(p.id);
    if (seen.has(id)) fail(`profil ${id} : identifiant en double`);
    seen.add(id);
  }
  let resolved: Json[];
  try { resolved = resolveProfiles(doc).map(obj); } catch (e) { fail(e instanceof Error ? e.message : String(e)); return errors; }
  const byId = new Map(resolved.map(p => [String(p.id), p]));

  const models = new Map<string, string>();
  for (const [i, p] of resolved.entries()) {
    const id = String(p.id), own = raw[i] ?? {};
    const radio = obj(p.radio);
    for (const field of ['types', 'protocol', 'add', 'test'] as const) if (p[field] === undefined) fail(`profil ${id} : ${field} manquant (ni declare ni herite)`);
    for (const field of ['band', 'freq_khz', 'modulation'] as const) if (radio[field] === undefined) fail(`profil ${id} : radio.${field} manquant (ni declare ni herite)`);

    // une base ne change ni l'encodeur (le protocole) ni la bande ; elle precede ce qui en herite (le firmware
    // lit les profils dans l'ordre, catalog.c)
    if (typeof own.inherits === 'string' && !raw.slice(0, i).some(q => q.id === own.inherits)) fail(`profil ${id} : sa base ${own.inherits} doit le preceder`);
    if (typeof own.inherits === 'string') {
      const base = byId.get(own.inherits);
      if (base && own.protocol !== undefined && own.protocol !== base.protocol) fail(`profil ${id} : change le protocole de sa base ${own.inherits}`);
      if (base && obj(own.radio).band !== undefined && obj(own.radio).band !== obj(base.radio).band) fail(`profil ${id} : change la bande de sa base ${own.inherits}`);
    }

    const protocol = protocols.get(String(p.protocol));
    if (!protocol) { fail(`profil ${id} : protocole ${String(p.protocol)} inconnu`); continue; }
    const procedure = obj(protocol.procedures)[String(p.add)];
    if (!Array.isArray(procedure)) fail(`profil ${id} : le protocole ${String(p.protocol)} n'a pas de procedure ${String(p.add)}`);
    for (const step of list(procedure).map(obj)) {
      if (step.step !== STEP_INSTRUCTION || typeof step.from !== 'string' || step.optional === true) continue;
      if (obj(p.instructions)[step.from] === undefined) fail(`profil ${id} : la procedure ${String(p.add)} montre instructions.${step.from}, que le profil n'a pas`);
    }

    // boutons des types : un protocole a codes ne sait emettre que ses commandes
    const codes = Object.keys(obj(protocol.commands));
    for (const t of list(p.types)) {
      const type = types.get(String(t));
      if (!type) { fail(`profil ${id} : type ${String(t)} inconnu`); continue; }
      for (const b of list(type.buttons).map(obj)) {
        const c = String(b.command);
        if (protocol.buttons === BUTTONS.fixed && !codes.includes(c)) fail(`profil ${id} : le protocole ${String(p.protocol)} n'a pas de code pour la commande ${c} du type ${String(t)}`);
        if (protocol.buttons === BUTTONS.free && !CAPTURED_COMMANDS.includes(c)) fail(`profil ${id} : la commande ${c} du type ${String(t)} ne se capture pas (boutons libres : ${CAPTURED_COMMANDS.join(', ')})`);
      }
    }
    if (protocol.buttons === BUTTONS.fixed && codes.length === 0) fail(`protocole ${String(p.protocol)} : boutons imposes sans commandes`);

    // la porteuse dans une bande qu'une carte autorise pour cette radio
    const f = Number(radio.freq_khz);
    if (radio.band !== undefined && !bands.some(b => b.radio === radio.band && b.low <= f && f <= b.high)) {
      fail(`profil ${id} : ${f} kHz hors de toute bande ${String(radio.band)} autorisee par une carte (boards/*.json)`);
    }

    // un modele reconnu designe un seul profil
    for (const m of list(p.models)) {
      const other = models.get(String(m));
      if (other) fail(`profils ${other} et ${id} : meme modele ${String(m)}`);
      models.set(String(m), id);
    }
  }
  return errors;
}

/* Le schema sans ses notes : une cle '_' est un commentaire pour qui lit le fichier, jamais une donnee que le
   code lit. La garder ferait de chaque objet un dictionnaire ouvert, et le compilateur ne verifierait plus rien.
   On retire la regle des notes d'une copie, en place : la copie garde le type du schema. */
const NOTE_KEYS = '^_';
function dropNotes(node: unknown): void {
  if (Array.isArray(node)) { node.forEach(dropNotes); return; }
  if (!isObj(node)) return;
  const pattern = node.patternProperties;
  if (isObj(pattern)) {
    delete pattern[NOTE_KEYS];
    if (Object.keys(pattern).length === 0) delete node.patternProperties;
  }
  Object.values(node).forEach(dropNotes);
}
function withoutNotes(schema: JSONSchema): JSONSchema {
  const copy = structuredClone(schema);
  dropNotes(copy);
  return copy;
}

/** Les types TypeScript du catalogue, engendres depuis son schema. */
export async function typesOf(schema: JSONSchema): Promise<string> {
  const banner = '// ENGENDRE par scripts/gen-catalog.ts depuis firmware/main/web/profiles.schema.json : ne pas editer.\n';
  return compile(withoutNotes(schema), 'Catalog', { bannerComment: banner, unreachableDefinitions: true, additionalProperties: false, style: { singleQuote: true } });
}

async function main(): Promise<void> {
  const [catalogPath = CATALOG_PATH, outPath = OUT_PATH, schemaPath = SCHEMA_PATH, contribDir = CONTRIB_DIR, boardsDir = BOARDS] = process.argv.slice(2);
  const doc: unknown = JSON.parse(readFileSync(catalogPath, 'utf8'));
  const schema: JSONSchema = JSON.parse(readFileSync(schemaPath, 'utf8'));
  const limits = firmwareLimits();
  const mirror = checkSchemaFirmware(schema, limits);
  const bands = boardBands(boardsDir), icons = spriteIcons();
  /* Le catalogue tel que chaque firmware l'embarque : celui du projet plus les profils proposes (un a un, regles
     d'un profil derive, puis assembles), et pour chaque carte qui en declare, ses propres profils en plus. */
  const contrib = contributedProfiles(contribDir);
  const own = checkContributed(contrib, limits);
  const check = (built: { doc: unknown; error: string }, extra: (d: unknown) => string[] = () => []): string[] => {
    if (built.error) return [built.error];
    const shape = checkShape(built.doc, schema);
    return shape.length ? shape : [...checkCatalog(built.doc, bands, icons), ...checkFirmware(built.doc, limits), ...extra(built.doc)];
  };
  const base = own.length ? own : check(assembled(catalogPath, contribDir));
  const boards = base.length ? [] : boardProfiles(boardsDir).flatMap(b => {
    const rules = checkBoardProfiles(b, null, limits);
    return rules.length ? rules : check(assembled(catalogPath, contribDir, b.path), d => checkBoardProfiles(b, d, limits)).map(e => `${b.file} : ${e}`);
  });
  const errors = mirror.length ? mirror : [...base, ...boards];
  if (errors.length) {
    for (const e of errors) console.error(`${catalogPath} : ${e}`);
    process.exit(1);
  }
  writeFileSync(outPath, await typesOf(schema));
  console.log(`${catalogPath} : conforme, types engendres dans ${outPath}`);
}

if (process.argv[1] === fileURLToPath(import.meta.url)) await main();
