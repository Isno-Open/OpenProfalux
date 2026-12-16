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
import { COMMAND, COMPONENT, MODULATION, MODULATIONS_WITH_DEVIATION, MOVE_COMMANDS, PROTOCOL_BUTTONS } from '../src/domain.ts';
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
const MODULATION_H = join(here, '../../firmware/main/modulation.h');   // les modulations qu'une copie rejoue
const FIXED_CODE_H = join(here, '../../firmware/main/fixed_code.h');   // la forme d'une trame a code fixe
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
const BUTTONS = PROTOCOL_BUTTONS;
const STEP_COMMAND = COMMAND.step;
const PULSE_COMMAND = COMMAND.pulse;
/* La famille d'entites d'un type sans entite a lui : chacun de ses boutons pulse en est une (catalog.h). */
const COMPONENT_BUTTON = COMPONENT.button;
const STEP_INSTRUCTION = 'instruction';
/* Ce qu'un protocole a boutons libres (capture) sait emettre : une trame par bouton, rangee sous sa cle de capture, que
   le bouton porte une commande, un cycle pas a pas ou un appui sans etat (pulse). Pas la commande d'apprentissage. */
export const CAPTURED_COMMANDS: readonly string[] = [...MOVE_COMMANDS, STEP_COMMAND, PULSE_COMMAND];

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

/** Les bandes autorisees de toutes les cartes du depot. Aucune ne depasse ce que la puce sait emettre. */
export function boardBands(dir = BOARDS, chip = chipBands()): BandAllowed[] {
  return readdirSync(dir).filter(f => f.endsWith('.json')).flatMap(f => {
    const board = obj(JSON.parse(readFileSync(join(dir, f), 'utf8')));
    return list(board.bands_allowed_khz).map(b => {
      const band = obj(b);
      if (typeof band.radio !== 'string') throw new Error(`${f} : bands_allowed_khz {radio} attendu`);
      const limit = chip[band.radio];
      if (!limit) throw new Error(`${f} : radio ${band.radio} inconnue de la puce`);
      if (board.region === REGION_CHIP) return { radio: band.radio, low: limit.low, high: limit.high };
      if (typeof band.low !== 'number' || typeof band.high !== 'number') throw new Error(`${f} : bands_allowed_khz {radio, low, high} attendu`);
      if (band.low < limit.low || band.high > limit.high) throw new Error(`${f} : radio ${band.radio} declaree de ${band.low} a ${band.high} kHz, au-dela de la puce (${limit.low} a ${limit.high})`);
      return { radio: band.radio, low: band.low, high: band.high };
    });
  });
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
  /** les boutons : par pave, dans tout le catalogue, longueur d'un id et d'un libelle (zero final compris), et les cles
   *  du document de capture qu'un bouton ne peut pas porter */
  buttons: number; buttonPool: number; buttonIdMax: number; buttonLabelMax: number; replayKeys: string[];
  /** ce qu'un profil derive peut porter (catalog_load_user) : ses champs, ceux de radio, ceux de tx */
  derivedKeys: string[]; derivedRadioKeys: string[]; derivedTxKeys: string[];
  /** les modulations (modulation.h), celles qui ont une deviation et ses bornes, et les encodeurs ou le profil choisit */
  modulations: string[]; withDeviation: string[]; deviationMinKhz: number; deviationMaxKhz: number; profileModulationEncoders: string[];
  /** la forme d'une trame a code fixe (fixed_code.h) et les encodeurs qui la declarent */
  frameEncoders: string[]; teMinFrameUs: number; teMaxFrameUs: number; frameBitsMax: number; cellUnitsMax: number; frameOrders: string[];
}
export function firmwareLimits(path = CATALOG_H, tePath = TX_TE_H, modPath = MODULATION_H, framePath = FIXED_CODE_H): FirmwareLimits {
  const text = [path, tePath, modPath, framePath].map(f => readFileSync(f, 'utf8')).join('\n');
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
    buttons: value('CATALOG_BUTTONS_MAX'), buttonPool: value('CATALOG_BUTTON_POOL'), buttonIdMax: value('CATALOG_BUTTON_ID_MAX'),
    buttonLabelMax: value('CATALOG_BUTTON_LABEL_MAX'),
    replayKeys: ['CATALOG_REPLAY_KEY_FREQ', 'CATALOG_REPLAY_KEY_MOD', 'CATALOG_REPLAY_KEY_DEVIATION'].flatMap(names),
    teMinUs: value('TX_TE_MIN_US'), teMaxUs: value('TX_TE_MAX_US'),
    derivedKeys: names('CATALOG_DERIVED_KEYS'), derivedRadioKeys: names('CATALOG_DERIVED_RADIO_KEYS'), derivedTxKeys: names('CATALOG_DERIVED_TX_KEYS'),
    modulations: names('MODULATION_NAMES'), withDeviation: names('MODULATION_WITH_DEVIATION'),
    deviationMinKhz: value('MODULATION_DEVIATION_MIN_KHZ'), deviationMaxKhz: value('MODULATION_DEVIATION_MAX_KHZ'),
    profileModulationEncoders: names('CATALOG_PROFILE_MODULATION_ENCODERS'),
    frameEncoders: names('CATALOG_FRAME_ENCODERS'), teMinFrameUs: value('FIXED_CODE_TE_MIN_US'), teMaxFrameUs: value('FIXED_CODE_TE_MAX_US'),
    frameBitsMax: value('FIXED_CODE_BITS_MAX'), cellUnitsMax: value('FIXED_CODE_UNITS_MAX'), frameOrders: names('FIXED_CODE_ORDERS') };
}

/** Les profils proposes (profiles/<id>.json), dans l'ordre de leur nom de fichier, avec ce nom. */
export function contributedProfiles(dir = CONTRIB_DIR): { file: string; profile: unknown }[] {
  if (!existsSync(dir)) return [];
  return readdirSync(dir).filter(f => f.endsWith('.json')).sort().map(file => ({ file, profile: JSON.parse(readFileSync(join(dir, file), 'utf8')) }));
}
/** Un profil propose est un profil DERIVE, comme celui qu'on ecrit sur le boitier : les memes regles que
 *  catalog_load_user, lues dans catalog.h. Le reste (base, bande, type, plafonds) se controle sur le catalogue assemble. */
export function checkContributed(list: { file: string; profile: unknown }[], limits: FirmwareLimits): string[] {
  const errors: string[] = [];
  for (const { file, profile } of list) {
    const p = obj(profile);
    const outside = (o: Record<string, unknown>, allowed: string[]): string[] => Object.keys(o).filter(k => !allowed.includes(k));
    if (`${String(p.id)}.json` !== file) errors.push(`${file} : le nom du fichier doit etre l'identifiant du profil`);
    if (typeof p.inherits !== 'string') errors.push(`${file} : un profil propose derive d'un profil existant (inherits)`);
    for (const k of outside(p, limits.derivedKeys)) errors.push(`${file} : champ non modifiable dans un profil derive (${k})`);
    for (const k of outside(obj(p.radio), limits.derivedRadioKeys)) errors.push(`${file} : radio : seules la porteuse et la modulation d'une copie se changent (${k})`);
    for (const k of outside(obj(p.tx), limits.derivedTxKeys)) errors.push(`${file} : tx : champ inconnu (${k})`);
  }
  return errors;
}
/** Le catalogue que le firmware embarque, assemble par SON outil (tools/assemble_profiles.py) : on controle ce qui
 *  sera embarque, dans le meme ordre, et l'assemblage n'est ecrit qu'une fois. Un refus de l'outil est une erreur. */
export function assembled(catalogPath = CATALOG_PATH, dir = CONTRIB_DIR): { doc: unknown; error: string } {
  const out = join(mkdtempSync(join(tmpdir(), 'catalog-')), 'profiles.json');
  const r = spawnSync('python3', [ASSEMBLE, catalogPath, dir, out], { encoding: 'utf8' });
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
  // les boutons : par pave, leurs libelles, et la reserve du lecteur (types, puis profils qui declarent les leurs)
  const pads: [string, unknown[]][] = [...types.map(([k, t]): [string, unknown[]] => [`type ${k}`, list(t.buttons)]),
    ...profiles.filter(p => Array.isArray(p.buttons)).map((p): [string, unknown[]] => [`profil ${String(p.id)}`, list(p.buttons)])];
  for (const [where, pad] of pads) {
    if (pad.length > limits.buttons) errors.push(`firmware : ${where}, ${pad.length} boutons, le lecteur en prend ${limits.buttons}`);
    for (const b of pad.map(obj)) if (typeof b.label === 'string') tooLong(`libelle de bouton (${where})`, b.label, limits.buttonLabelMax);
  }
  const pool = pads.reduce((n, [, pad]) => n + pad.length, 0);
  if (pool > limits.buttonPool) errors.push(`firmware : ${pool} boutons dans le catalogue, le lecteur en range ${limits.buttonPool}`);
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
  // la modulation (catalog.c) : un protocole natif l'impose, un profil de copie la choisit, avec sa deviation en FSK
  const protocols = new Map(entries(root.protocols));
  const choosesModulation = (p: Json): boolean => limits.profileModulationEncoders.includes(String(p.encoder));
  for (const [key, p] of protocols) {
    if (choosesModulation(p) && p.modulation !== undefined) errors.push(`firmware : protocole ${key}, modulation declaree alors que c'est le profil qui la choisit`);
    if (!choosesModulation(p) && p.modulation === undefined) errors.push(`firmware : protocole ${key}, protocole natif sans modulation`);
  }
  let resolved: Json[] = [];
  try { resolved = resolveProfiles(doc).map(obj); } catch { /* checkCatalog le dit deja */ }
  for (const [i, p] of resolved.entries()) {
    const id = String(p.id), own = obj((profiles[i] ?? {}).radio), radio = obj(p.radio);
    const protocol = protocols.get(String(p.protocol));
    if (!protocol) continue;
    if (!choosesModulation(protocol)) {
      if (own.modulation !== undefined || own.deviation_khz !== undefined) errors.push(`firmware : profil ${id}, modulation imposee par le protocole ${String(p.protocol)}`);
      continue;
    }
    if (radio.modulation === undefined) { errors.push(`firmware : profil ${id}, profil de copie sans modulation`); continue; }
    /* une autre modulation n'herite pas la deviation de sa base (catalog.c) */
    const deviation = own.modulation !== undefined ? own.deviation_khz : radio.deviation_khz;
    if (limits.withDeviation.includes(String(radio.modulation)) !== (deviation !== undefined))
      errors.push(`firmware : profil ${id}, deviation exigee en FSK, interdite en OOK (${String(radio.modulation)})`);
  }
  // la forme de trame (catalog.c, read_frame) : exigee par un encodeur a code fixe, un 0 et un 1 d'impulsions distinctes
  for (const [key, p] of protocols) {
    const needs = limits.frameEncoders.includes(String(p.encoder));
    if (needs && p.frame === undefined) errors.push(`firmware : protocole ${key}, encodeur ${String(p.encoder)} sans frame, que le lecteur exige`);
    if (!needs && p.frame !== undefined) errors.push(`firmware : protocole ${key}, frame declaree pour un encodeur qui ne la lit pas`);
    const f = obj(p.frame);
    /* le decodage lit la largeur de l'impulsion haute (fixed_code_decode) : elle doit differer d'un 0 a un 1 */
    const high = (c: unknown): unknown => (Array.isArray(c) ? c[0] : undefined);
    if (needs && high(f.zero) === high(f.one)) errors.push(`firmware : protocole ${key}, frame : un 0 et un 1 de meme impulsion haute (le decodage lit sa largeur)`);
  }
  const encoders = entries(root.protocols).map(([, p]) => String(p.encoder));
  for (const e of new Set(encoders)) if (encoders.filter(x => x === e).length > 1) errors.push(`firmware : deux protocoles pour l'encodeur ${e}`);
  return errors;
}

/** Le schema enumere les entites que le firmware sait annoncer (catalog.h), ni plus ni moins : une classe que le
 *  schema accepterait et pas le lecteur ferait refuser tout le catalogue au demarrage ; l'inverse cacherait aux
 *  auteurs de types une classe que le boitier connait. */
export function checkSchemaFirmware(schema: unknown, limits: FirmwareLimits): string[] {
  // l'entite : une variante par famille (oneOf), chacune la designe par sa constante ; la classe est celle d'un cover
  const variants = list(obj(obj(obj(obj(obj(schema).$defs).DeviceType).properties).entity).oneOf).map(v => obj(obj(v).properties));
  const components = variants.map(v => String(obj(v.component).const));
  const classes = variants.flatMap(v => list(obj(v.device_class).enum).map(String));
  const same = (a: readonly string[], b: readonly string[]): boolean => a.length === b.length && [...a].sort().every((x, i) => x === [...b].sort()[i]);
  const errors: string[] = [];
  if (!same(components, limits.components))
    errors.push(`schema : entity.component enumere ${components.join(', ')}, le firmware annonce ${limits.components.join(', ')}`);
  if (!same(classes, limits.coverClasses))
    errors.push(`schema : entity.device_class enumere ${classes.join(', ')}, le firmware connait ${limits.coverClasses.join(', ')}`);
  const defs = obj(obj(schema).$defs);
  // un bouton : son id tient dans le lecteur et ne prend pas une cle du document de capture ; un pave, son nombre
  const buttonId = obj(obj(obj(defs.Button).properties).id);
  if (buttonId.maxLength !== limits.buttonIdMax - 1)
    errors.push(`schema : Button.id.maxLength ${String(buttonId.maxLength)}, le lecteur prend ${limits.buttonIdMax - 1} caracteres`);
  const reserved = list(obj(buttonId.not).enum).map(String);
  if (!same(reserved, limits.replayKeys))
    errors.push(`schema : Button.id refuse ${reserved.join(', ')}, les cles du document de capture sont ${limits.replayKeys.join(', ')}`);
  const profileButtons = obj(obj(obj(defs.Profile).properties).buttons);
  if (profileButtons.maxItems !== limits.buttons)
    errors.push(`schema : Profile.buttons.maxItems ${String(profileButtons.maxItems)}, le lecteur prend ${limits.buttons} boutons`);
  const modulations = list(obj(defs.Modulation).enum).map(String);
  if (!same(modulations, limits.modulations))
    errors.push(`schema : Modulation enumere ${modulations.join(', ')}, le firmware connait ${limits.modulations.join(', ')}`);
  const frame = obj(obj(defs.Frame).properties), cell = obj(obj(defs.Cell).items);
  const bound = (what: string, got: unknown, want: number): void => { if (got !== want) errors.push(`schema : ${what} vaut ${String(got)}, le firmware ${want}`); };
  bound('Frame.te_us.minimum', obj(frame.te_us).minimum, limits.teMinFrameUs);
  bound('Frame.te_us.maximum', obj(frame.te_us).maximum, limits.teMaxFrameUs);
  bound('Frame.bits.maximum', obj(frame.bits).maximum, limits.frameBitsMax);
  bound('Cell.items.maximum', cell.maximum, limits.cellUnitsMax);
  const orders = list(obj(frame.order).enum).map(String);
  if (!same(orders, limits.frameOrders)) errors.push(`schema : Frame.order enumere ${orders.join(', ')}, le firmware ${limits.frameOrders.join(', ')}`);
  const dev = obj(obj(obj(defs.Radio).properties).deviation_khz);
  if (dev.minimum !== limits.deviationMinKhz || dev.maximum !== limits.deviationMaxKhz)
    errors.push(`schema : radio.deviation_khz de ${String(dev.minimum)} a ${String(dev.maximum)}, le firmware pose de ${limits.deviationMinKhz} a ${limits.deviationMaxKhz}`);
  return errors;
}

/** L'interface nomme les modulations (src/domain.ts) pour l'editeur : les memes que le firmware, ni plus ni moins, et
 *  la meme liste de celles qui ont une deviation. Sinon l'editeur proposerait ce que le boitier refuse, ou cacherait ce
 *  qu'il sait rejouer. */
interface UiModulations { modulations: readonly string[]; withDeviation: readonly string[] }
export function checkUiFirmware(limits: FirmwareLimits, ui: UiModulations = { modulations: Object.values(MODULATION), withDeviation: MODULATIONS_WITH_DEVIATION }): string[] {
  const same = (a: readonly string[], b: readonly string[]): boolean => a.length === b.length && [...a].sort().every((x, i) => x === [...b].sort()[i]);
  const errors: string[] = [];
  if (!same(ui.modulations, limits.modulations)) errors.push(`interface : MODULATION nomme ${ui.modulations.join(', ')}, le firmware connait ${limits.modulations.join(', ')}`);
  if (!same(ui.withDeviation, limits.withDeviation)) errors.push(`interface : MODULATIONS_WITH_DEVIATION nomme ${ui.withDeviation.join(', ')}, le firmware ${limits.withDeviation.join(', ')}`);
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

  // Un pave (les boutons d'un type, ou ceux qu'un profil declare a sa place) : ids et cles de capture uniques, un bouton
  // pas a pas au plus avec son cycle et son delai, un libelle pour chaque bouton pulse (le nom de son entite), chaque
  // commande que le type exige portee par un bouton ; la famille button n'a que des boutons pulse. `defaults` : le pave
  // d'un type, seul a pouvoir ranger une trame sous une autre cle que l'id (capture).
  const checkPad = (where: string, buttons: Json[], type: Json, defaults: boolean): void => {
    const commands = Object.keys(obj(type.commands));
    const carried = new Set<string>();
    const ids = new Set<string>(), captures = new Set<string>();
    const remote = obj(type.entity).component === COMPONENT_BUTTON;
    for (const b of buttons) {
      const id = String(b.id), command = String(b.command);
      const capture = typeof b.capture === 'string' ? b.capture : id;
      if (ids.has(id)) fail(`${where} : bouton ${id} en double`);
      ids.add(id);
      if (b.capture !== undefined && !defaults) fail(`${where} : capture est reserve aux boutons par defaut d'un type (${id})`);
      if (captures.has(capture)) fail(`${where} : deux boutons rangent leur trame sous ${capture}`);
      captures.add(capture);
      if (remote && command !== PULSE_COMMAND) fail(`${where} : un type de la famille button n'a que des boutons pulse (${id})`);
      if (command === STEP_COMMAND) {
        if (!Array.isArray(b.cycle) || typeof b.press_gap_ms !== 'number') fail(`${where} : le bouton pas a pas ${id} doit declarer cycle et press_gap_ms`);
        // le schema limite le cycle aux commandes que tout type expose (up, stop, down)
        for (const c of list(b.cycle)) carried.add(String(c));
        continue;
      }
      if (b.cycle !== undefined || b.press_gap_ms !== undefined) fail(`${where} : cycle et press_gap_ms sont reserves a un bouton pas a pas (${id})`);
      if (command === PULSE_COMMAND) {
        if (b.label === undefined) fail(`${where} : le bouton pulse ${id} n'a pas de libelle (le nom de son entite Home Assistant)`);
        continue;
      }
      if (!commands.includes(command) && b.label === undefined) fail(`${where} : le bouton ${id} emet ${command}, sans libelle ni commande du type qui en donne un`);
      carried.add(command);
    }
    if (buttons.filter(b => b.command === STEP_COMMAND).length > 1) fail(`${where} : deux boutons pas a pas`);
    for (const c of commands) if (!carried.has(c)) fail(`${where} : la commande ${c} n'est portee par aucun bouton`);
  };

  // types : leur pave par defaut ; la famille button n'exige aucune commande
  const legacyCodes = new Map<number, string>();
  for (const [key, type] of types) {
    if (obj(type.entity).component === COMPONENT_BUTTON && Object.keys(obj(type.commands)).length) fail(`type ${key} : la famille button n'exige pas de commande`);
    if (obj(type.entity).component === COMPONENT_BUTTON && type.positional === true) fail(`type ${key} : la famille button n'a pas de position`);
    // un ouvrant s'annonce a Home Assistant avec ouvrir, fermer et stop : il les exige toutes
    if (obj(type.entity).component !== COMPONENT_BUTTON)
      for (const c of MOVE_COMMANDS) if (obj(type.commands)[c] === undefined) fail(`type ${key} : un ouvrant exige la commande ${c}`);
    checkPad(`type ${key}`, list(type.buttons).map(obj), type, true);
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
    for (const field of ['band', 'freq_khz'] as const) if (radio[field] === undefined) fail(`profil ${id} : radio.${field} manquant (ni declare ni herite)`);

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

    // ses boutons : les siens (declares, ou herites d'une base qui les declare), sinon ceux de son type ; un protocole a
    // codes ne sait emettre que ses commandes, sans pas a pas ni pulse ; un protocole libre, chaque bouton par sa capture
    const codes = Object.keys(obj(protocol.commands));
    for (const t of list(p.types)) {
      const type = types.get(String(t));
      if (!type) { fail(`profil ${id} : type ${String(t)} inconnu`); continue; }
      const own = Array.isArray(p.buttons);
      const pad = (own ? list(p.buttons) : list(type.buttons)).map(obj);
      if (own) checkPad(`profil ${id}`, pad, type, false);
      else if (!pad.length) fail(`profil ${id} : son type ${String(t)} n'a pas de boutons par defaut, le profil doit declarer les siens`);
      for (const b of pad) {
        const c = String(b.command);
        if (protocol.buttons === BUTTONS.fixed && !codes.includes(c)) fail(`profil ${id} : le protocole ${String(p.protocol)} n'a pas de code pour le bouton ${String(b.id)} (${c})`);
        if (protocol.buttons === BUTTONS.free && !CAPTURED_COMMANDS.includes(c)) fail(`profil ${id} : le bouton ${String(b.id)} (${c}) ne se capture pas (boutons libres : ${CAPTURED_COMMANDS.join(', ')})`);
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
  return compile(withoutNotes(schema), 'Catalog', { bannerComment: banner, unreachableDefinitions: true, additionalProperties: false, maxItems: -1, style: { singleQuote: true } });
}

/** Les bornes d'un pave telles que le lecteur du firmware les prend (catalog.h) : l'editeur de profil les lit ici. */
export const padLimitsOf = (limits: FirmwareLimits): string =>
  `\n/** Bornes d'un pave, lues dans firmware/main/catalog.h : boutons par pave, octets d'un libelle (sans le zero final). */\n`
  + `export const PAD_LIMITS = { buttons: ${limits.buttons}, labelBytes: ${limits.buttonLabelMax - 1} } as const;\n`;

async function main(): Promise<void> {
  const [catalogPath = CATALOG_PATH, outPath = OUT_PATH, schemaPath = SCHEMA_PATH, contribDir = CONTRIB_DIR] = process.argv.slice(2);
  const doc: unknown = JSON.parse(readFileSync(catalogPath, 'utf8'));
  const schema: JSONSchema = JSON.parse(readFileSync(schemaPath, 'utf8'));
  const limits = firmwareLimits();
  const mirror = [...checkSchemaFirmware(schema, limits), ...checkUiFirmware(limits)];
  /* Les profils proposes se controlent avec le catalogue : un a un (regles d'un profil derive), puis assembles. */
  const contrib = contributedProfiles(contribDir);
  const own = checkContributed(contrib, limits);
  const built = own.length ? { doc, error: '' } : assembled(catalogPath, contribDir);
  const full = built.doc;
  const shape = mirror.length ? mirror : [...own, ...(built.error ? [built.error] : checkShape(full, schema))];
  const errors = shape.length ? shape : [...checkCatalog(full, boardBands(), spriteIcons()), ...checkFirmware(full, limits)];
  if (errors.length) {
    for (const e of errors) console.error(`${catalogPath} : ${e}`);
    process.exit(1);
  }
  writeFileSync(outPath, await typesOf(schema) + padLimitsOf(limits));
  console.log(`${catalogPath} : conforme, types engendres dans ${outPath}`);
}

if (process.argv[1] === fileURLToPath(import.meta.url)) await main();
