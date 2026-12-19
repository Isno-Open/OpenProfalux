// Un profil de l'utilisateur (docs/PROFILES.md, section 5) : il DERIVE d'un profil existant et ne porte que ce qu'il
// change. L'editeur tient un brouillon a plat ; ce module en tire le profil a enregistrer (sans les valeurs egales a la
// base, qui restent heritees) et dit, champ par champ, s'il est herite ou remplace. Module pur : essaye sous node
// (scripts/user-profile.test.ts).
import type { Catalog, Profile } from '../api/catalog.generated';
type Tx = NonNullable<Profile['tx']>;
type Radio = NonNullable<Profile['radio']>;
type Gestures = NonNullable<Profile['instructions']>['gestures'];
/* Le pave d'un profil : ses boutons, un au moins (docs/PROFILES.md, section 5.1). */
export type Buttons = NonNullable<Profile['buttons']>;

/* Statut de test d'un profil (catalogue, test.status). */
export const TEST_STATUS = { tested: 'tested', untested: 'untested' } as const satisfies Record<string, NonNullable<Profile['test']>['status']>;

/* Ce qu'un profil derive peut changer : le boitier refuse tout autre champ (catalog_load_user). */
export interface Draft {
  id: string;
  inherits: string;
  name: string;
  description?: string;
  brand?: string;
  type?: string;
  freq_khz?: number;
  modulation?: Radio['modulation'];
  deviation_khz?: number;
  te_us?: number;
  repeat_bit?: boolean;
  rmt?: boolean;
  frame_bits?: Tx['frame_bits'];
  before?: string;
  gestures?: Gestures;
  buttons?: Buttons;
  tested: boolean;
}
/* Les champs du brouillon qui s'heritent (tous sauf l'identite du profil et son statut). */
export type DraftField = Exclude<keyof Draft, 'id' | 'inherits' | 'name' | 'tested'>;

/* La base, resolue (heritage applique) : ce que le derive prend quand il ne dit rien. */
export interface BaseValues {
  id: string;
  name: string;
  description?: string;
  brand?: string;
  type: string;
  freq_khz: number;
  modulation?: Radio['modulation'];
  deviation_khz?: number;
  te_us?: number;
  repeat_bit?: boolean;
  rmt?: boolean;
  frame_bits?: Tx['frame_bits'];
  before?: string;
  gestures?: Gestures;
  buttons?: Buttons;
}
export const baseValues = (p: Profile): BaseValues => ({
  id: p.id, name: p.name, description: p.description, brand: p.brand, type: p.types?.[0] ?? '', freq_khz: p.radio?.freq_khz ?? 0,
  modulation: p.radio?.modulation, deviation_khz: p.radio?.deviation_khz,
  te_us: p.tx?.te_us, repeat_bit: p.tx?.repeat_bit, rmt: p.tx?.rmt, frame_bits: p.tx?.frame_bits,
  before: p.instructions?.before, gestures: p.instructions?.gestures, buttons: p.buttons,
});

const same = (a: unknown, b: unknown): boolean => JSON.stringify(a) === JSON.stringify(b);
/* Une valeur du brouillon est REMPLACEE si elle est dite et differe de la base ; sinon elle s'herite. */
export const isReplaced = (draft: Draft, base: BaseValues, field: DraftField): boolean =>
  draft[field] !== undefined && !same(draft[field], base[field]);

/* Le profil a enregistrer : son identite, son nom, et seulement ce qui differe de la base. */
export function toProfile(draft: Draft, base: BaseValues): Profile {
  const keep = <F extends DraftField>(f: F): Draft[F] | undefined => (isReplaced(draft, base, f) ? draft[f] : undefined);
  const profile: Profile = { id: draft.id, inherits: draft.inherits, name: draft.name };
  const description = keep('description'), brand = keep('brand'), type = keep('type'), freq = keep('freq_khz');
  if (description !== undefined) profile.description = description;
  if (brand !== undefined) profile.brand = brand;
  if (type !== undefined) profile.types = [type];
  /* Changer de modulation n'herite pas la deviation de la base (catalog.c) : elle se redit avec la modulation. */
  const modulation = keep('modulation');
  const deviation = modulation !== undefined ? draft.deviation_khz : keep('deviation_khz');
  const radio: Radio = {};
  if (freq !== undefined) radio.freq_khz = freq;
  if (modulation !== undefined) radio.modulation = modulation;
  if (deviation !== undefined) radio.deviation_khz = deviation;
  if (Object.keys(radio).length) profile.radio = radio;
  const tx: Tx = {};
  const te = keep('te_us'), repeat = keep('repeat_bit'), rmt = keep('rmt'), bits = keep('frame_bits');
  if (te !== undefined) tx.te_us = te;
  if (repeat !== undefined) tx.repeat_bit = repeat;
  if (rmt !== undefined) tx.rmt = rmt;
  if (bits !== undefined) tx.frame_bits = bits;
  if (Object.keys(tx).length) profile.tx = tx;
  const instructions: NonNullable<Profile['instructions']> = {};
  const before = keep('before'), gestures = keep('gestures');
  if (before !== undefined) instructions.before = before;
  if (gestures !== undefined) instructions.gestures = gestures;
  if (Object.keys(instructions).length) profile.instructions = instructions;
  const buttons = keep('buttons');
  if (buttons !== undefined) profile.buttons = buttons;
  profile.test = { status: draft.tested ? TEST_STATUS.tested : TEST_STATUS.untested };
  return profile;
}

/* Le brouillon d'un profil derive : neuf (tout herite de la base), ou relu d'un profil deja enregistre. */
export function toDraft(base: BaseValues, saved?: Profile, id = ''): Draft {
  if (!saved) return { id, inherits: base.id, name: base.name, tested: false };
  return {
    id: saved.id, inherits: saved.inherits ?? base.id, name: saved.name,
    description: saved.description, brand: saved.brand, type: saved.types?.[0], freq_khz: saved.radio?.freq_khz,
    modulation: saved.radio?.modulation, deviation_khz: saved.radio?.deviation_khz,
    te_us: saved.tx?.te_us, repeat_bit: saved.tx?.repeat_bit, rmt: saved.tx?.rmt, frame_bits: saved.tx?.frame_bits,
    before: saved.instructions?.before, gestures: saved.instructions?.gestures, buttons: saved.buttons,
    tested: saved.test?.status === TEST_STATUS.tested,
  };
}

/* Le catalogue livre, plus les profils de l'utilisateur qu'il peut resoudre ; et les autres, a part. Comme le boitier (catalog_load_user), on
   les lit dans l'ordre : un profil entre si sa base est deja connue, livree ou entree avant lui. Les autres, dont la base
   manque a ce firmware (une sauvegarde restauree), le boitier les a sautes : ils restent hors du catalogue, ou
   l'heritage ne saurait pas les resoudre, et se montrent a part pour etre supprimes. */
export function catalogWithUser(builtin: Catalog, user: readonly Profile[]): { catalog: Catalog; orphans: Profile[] } {
  const known = new Set(builtin.profiles.map(p => p.id));
  const loadable: Profile[] = [], orphans: Profile[] = [];
  for (const p of user) {
    if (p.inherits !== undefined && known.has(p.inherits)) { known.add(p.id); loadable.push(p); }
    else orphans.push(p);
  }
  return { catalog: { ...builtin, profiles: [...builtin.profiles, ...loadable] }, orphans };
}

/* Identifiant d'un profil : le motif du schema (Profile.id), que le boitier controle aussi. */
export const PROFILE_ID = /^[a-z0-9]+(-[a-z0-9]+)*$/;
/* Un identifiant tire d'un nom : minuscules sans accents, tirets entre les mots. */
export const idFromName = (name: string): string =>
  name.normalize('NFD').replace(/[̀-ͯ]/g, '').toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-+|-+$/g, '');

/* Un JSON colle (mode expert, import) a-t-il la forme d'un profil ? Seulement ce qu'il faut pour l'envoyer : le boitier
   le controle en entier (catalog_load_user) et dit pourquoi il le refuse. */
export function isProfileShape(p: unknown): p is Profile {
  if (!p || typeof p !== 'object' || Array.isArray(p)) return false;
  const id: unknown = Reflect.get(p, 'id'), name: unknown = Reflect.get(p, 'name');
  return typeof id === 'string' && typeof name === 'string';
}

/* Le fichier d'un profil propose, tel qu'il part : le profil, en JSON lisible, termine par un saut de ligne. */
export const contributionText = (p: Profile): string => `${JSON.stringify(p, null, 2)}\n`;
/* « Ajouter a OpenProfalux » : la page de GitHub qui cree profiles/<id>.json, preremplie. Pour qui n'a pas les droits
   sur le depot, GitHub cree lui-meme le fork et la PR, depuis le compte de l'utilisateur ; aucun serveur du projet
   n'intervient (issue #134, section 9). */
export interface ContributionTarget { repo: string; branch: string; dir: string }
export const contributionUrl = (p: Profile, t: ContributionTarget): string =>
  `${t.repo}/new/${t.branch}/${t.dir}?filename=${encodeURIComponent(`${p.id}.json`)}&value=${encodeURIComponent(contributionText(p))}`;
