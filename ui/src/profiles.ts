// Lecture du catalogue (profiles.json), la source unique des protocoles, types et profils. Les ecrans ne codent en
// dur aucun type ni aucune marque : ils demandent ici. Les profils sont resolus (heritage) par la meme fonction que la
// detection et le generateur (pyramid-detect.js), puis mis a plat dans une vue que les ecrans lisent.
import type { Device } from './api/types';
import type { AddMethod, Band, Catalog, Command as ButtonCommand, DeviceType, Encoder, Modulation, Profile, Protocol, Radio } from './api/catalog.generated';
import {
  BAND, BRAND, COMMAND, DEVICE_TYPE, ENCODER, FIELD_KIND, FLOW, MECHANISM, MOVE_COMMANDS, PROTOCOL, SECTION, TAB, TX_FIELD, isCommand, isMoveCommand,
  type Command, type FieldKind, type Flow, type Mechanism, type MoveCommand, type TxFieldName,
} from './domain';
import { resolveProfiles } from './lib/detection';
import { resolveProcedure, type ProcedureStep } from './lib/procedure';
import { TEST_STATUS } from './lib/user-profile';
import { ICON, type IconName } from './icons';
import { state } from './store';

/* Methodes d'ajout du catalogue (profils « add »). */
export const ADD = { copy: 'copy', enrol: 'enrol' } as const satisfies Record<string, AddMethod>;
/* Codage d'un protocole (« code ») : un code fixe se rejoue tel quel. */
const CODE_FIXED = 'fixed';
/* Commande d'un bouton pas a pas (types[].buttons[].command). */
export const STEP = COMMAND.step satisfies ButtonCommand;

/** Un profil resolu, a plat : ce que les ecrans lisent. */
export interface ProfileView {
  id: string;
  name: string;
  description?: string;
  brand: string;              // la marque ; un profil sans marque se range sous son nom (jamais une chaine vide)
  type: string;               // le premier type du profil (cle de types)
  protocol: string;           // cle de protocols
  encoder: Encoder;
  add: AddMethod;
  mechanism: Mechanism;
  flow: Flow;
  band: Band;
  freq_khz: number;
  modulation: Modulation;     // celle que son protocole impose (natif), ou celle de son profil (copie)
  modulationFree: boolean;    // le profil choisit sa modulation : son protocole n'en impose pas (rejeu)
  deviation_khz?: number;     // en FSK
  rx?: Radio['rx'];
  tx: NonNullable<Profile['tx']>;
  models: string[];
  instructions: NonNullable<Profile['instructions']>;
  procedure: ProcedureStep[];   // la procedure du protocole pour cette methode, avec les textes du profil
  user: boolean;                // ecrit par l'utilisateur (derive), pas livre
  tested: boolean;              // son statut de test, le sien : il ne s'herite pas (docs/PROFILES.md, section 7)
}

export const catalog = (): Catalog | null => state.profiles;
export const types = (): Record<string, DeviceType> => state.profiles?.types ?? {};
const protocols = (): Record<string, Protocol> => state.profiles?.protocols ?? {};

/* Mecanisme d'un profil, d'apres sa methode et le codage de son protocole : un enrolement, un rejeu (code fixe
   copie), ou un clone (code tournant copie : le boitier apprend l'identite). */
const mechanismOf = (add: AddMethod, protocol: Protocol | undefined): Mechanism =>
  add === ADD.enrol ? MECHANISM.enrolment : protocol?.code === CODE_FIXED ? MECHANISM.replay : MECHANISM.clone;
/* Ce qui fait les etapes propres a une methode (identifier, capturer, emettre), par encodeur : le pilote de l'ecran
   d'ajout (views/devices/add). Les etapes elles-memes viennent du protocole. */
const ENROL_FLOW: Partial<Record<Encoder, Flow>> = { [ENCODER.keeloq]: FLOW.enrolPfx, [ENCODER.somfyRts]: FLOW.createSomfy };
const COPY_FLOW: Record<Mechanism, Flow> = { [MECHANISM.replay]: FLOW.replay, [MECHANISM.clone]: FLOW.learn, [MECHANISM.enrolment]: FLOW.learn };

/* Le profil tel qu'il est ecrit (avant heritage) : son statut de test est le sien. */
const ownProfile = (id: string): Profile | undefined => state.profiles?.profiles.find(p => p.id === id);
function view(p: Profile): ProfileView | null {
  const protocol = protocols()[p.protocol ?? ''];
  const radio = p.radio ?? {};
  const modulation = protocol?.modulation ?? radio.modulation;
  if (!protocol || !p.add || !p.types?.[0] || !radio.band || !radio.freq_khz || !modulation) return null;   // le generateur l'a refuse
  const mechanism = mechanismOf(p.add, protocol);
  const flow = p.add === ADD.enrol ? ENROL_FLOW[protocol.encoder] : COPY_FLOW[mechanism];
  if (!flow) return null;
  return {
    id: p.id, name: p.name, description: p.description, brand: p.brand ?? p.name, type: p.types[0], protocol: p.protocol ?? '',
    encoder: protocol.encoder, add: p.add, mechanism, flow, band: radio.band, freq_khz: radio.freq_khz, rx: radio.rx,
    modulation, modulationFree: protocol.modulation === undefined, deviation_khz: radio.deviation_khz,
    tx: p.tx ?? {}, models: p.models ?? [], instructions: p.instructions ?? {},
    procedure: resolveProcedure(protocol.procedures[p.add], p.instructions ?? {}),
    user: state.userProfiles.some(u => u.id === p.id),
    tested: ownProfile(p.id)?.test?.status === TEST_STATUS.tested,
  };
}

/* Les profils resolus, recalcules seulement quand le catalogue change. */
let cache: { source: Catalog; list: ProfileView[] } | null = null;
export function profiles(): ProfileView[] {
  const doc = state.profiles;
  if (!doc) return [];
  if (cache?.source !== doc) cache = { source: doc, list: resolveProfiles(doc).flatMap(p => view(p) ?? []) };
  return cache.list;
}
export const profileById = (id: string): ProfileView | null => profiles().find(p => p.id === id) ?? null;
/* Le profil resolu tel que le catalogue l'ecrit (heritage applique), pour ce que la vue ne met pas a plat. */
let resolvedCache: { source: Catalog; list: Profile[] } | null = null;
function resolvedProfile(id: string): Profile | undefined {
  const doc = state.profiles;
  if (!doc) return undefined;
  if (resolvedCache?.source !== doc) resolvedCache = { source: doc, list: resolveProfiles(doc) };
  return resolvedCache.list.find(p => p.id === id);
}
/* Longueur maximale d'un nom (appareil, telecommande), en octets : name_max de profiles.json (SH_ID_LEN - 1 cote
   firmware). Le repli sert tant que profiles.json n'est pas lu, et contre un name_max a 0, qui refuserait tous les
   noms. */
const NAME_MAX_FALLBACK = 23;
export const nameMax = (): number => state.profiles?.name_max || NAME_MAX_FALLBACK;
/* Longueur d'un nom comme le firmware la compte : en octets UTF-8 (un accent en vaut deux). L'attribut maxlength d'un
   champ compte des caracteres, il ne suffit pas. */
const utf8 = new TextEncoder();
const byteLength = (name: string): number => utf8.encode(name).length;
/* Un nom d'appareil trop long : le firmware le tronquerait en silence a la creation (get_or_create), et l'appareil
   ne porterait plus le nom saisi. L'interface le refuse avant l'envoi, comme le firmware le fait au renommage. */
export const nameTooLong = (name: string): boolean => byteLength(name) > nameMax();
export const nameTooLongText = (): string => `Nom trop long : ${nameMax()} octets au plus (un accent en compte deux)`;
/* Un nom de telecommande tel que le firmware le garde : il le tronque en silence a nameMax() octets, au besoin au milieu
   d'un caractere. Coupe ici sur une frontiere de caractere (sans espace au bord, meme apres la coupe), il est enregistre
   tel quel, et l'ecran le retrouve. */
export function fitName(name: string): string {
  const max = nameMax();
  let out = '';
  for (const ch of name.trim()) {
    if (byteLength(out + ch) > max) break;
    out += ch;
  }
  return out.trimEnd();
}

/* Icone d'un type ou d'un role : le dessin de la planche que profiles.json NOMME (le portail cloud lit la meme
   declaration : meme dessin des deux cotes). Un nom absent ou hors de la planche prend le dessin de repli. */
const ICON_NAMES: readonly string[] = Object.values(ICON);
const isIconName = (name: string | undefined): name is IconName => name !== undefined && ICON_NAMES.includes(name);
const declaredIcon = (name: string | undefined, fallback: IconName): IconName => (isIconName(name) ? name : fallback);
export const typeIcon = (key: string): IconName => declaredIcon(types()[key]?.icon, ICON.shutter);

/** Un bouton du pave d'un appareil, tel que les ecrans le lisent. */
export interface PadButton {
  id: string;        // son identifiant stable (profiles.json) : ce que l'appui press envoie
  cmd: Command;      // ce qu'il fait : une commande, un pas a pas (step) ou un appui (press)
  label: string;
  key: string;       // la cle de sa trame dans la capture d'un appareil copie (catalog_button_capture du firmware)
}
/** Un type d'appareil, avec le pave de son profil quand il en declare un. */
export interface TypeView {
  key: string;
  label: string;
  positional: boolean;
  travel_s?: DeviceType['travel_s'];
  dpad: Record<MoveCommand, string>;          // libelles des commandes de mouvement (centrale, zone)
  capture: PadButton[];                       // un creneau de capture par bouton (rejeu)
  stepLabel: string | null;                   // le bouton pas a pas du pave (portail), null s'il n'en a pas
  timed: boolean;                             // le boitier suit sa course (volet positionnel, portail pas a pas) : il s'etalonne
  remote: boolean;                            // famille button : des appuis, ni position ni mouvement
  buttons: PadButton[];                       // le pave, dans l'ordre de la place de ses boutons (rangee, puis colonne)
}
const DEFAULT_DPAD: Record<MoveCommand, string> = { [COMMAND.up]: 'Montée', [COMMAND.stop]: 'Stop', [COMMAND.down]: 'Descente' };
/* La famille d'entite d'une telecommande : des boutons, rien d'autre (schema, DeviceType.entity). */
export const COMPONENT_BUTTON = 'button' satisfies DeviceType['entity']['component'];
const fallbackPad = (): PadButton[] => MOVE_COMMANDS.map(cmd => ({ id: cmd, cmd, label: DEFAULT_DPAD[cmd], key: cmd }));

/* Le pave d'un type, ou celui du profil quand il en declare un pour ce type (docs/PROFILES.md, section 5.1). Meme
   regle que cfg_device_pad du firmware : un profil d'un autre type (fiche corrigee) ne prete pas ses boutons. */
export function typeView(key: string, profileId?: string): TypeView {
  const t = types()[key];
  if (!t) return { key, label: 'Volet', positional: true, dpad: DEFAULT_DPAD, capture: fallbackPad(), stepLabel: null, timed: true, remote: false, buttons: fallbackPad() };
  const dpad = {
    [COMMAND.up]: t.commands.up?.label ?? DEFAULT_DPAD.up,
    [COMMAND.stop]: t.commands.stop?.label ?? DEFAULT_DPAD.stop,
    [COMMAND.down]: t.commands.down?.label ?? DEFAULT_DPAD.down,
  };
  const profile = profileId ? resolvedProfile(profileId) : undefined;
  const declared = profile?.buttons && profile.types?.[0] === key ? profile.buttons : t.buttons;
  const buttons = [...declared].sort((a, b) => a.position.row - b.position.row || a.position.col - b.position.col)
    .flatMap(b => (isCommand(b.command) ? [{
      id: b.id, cmd: b.command,
      label: b.label ?? (isMoveCommand(b.command) ? dpad[b.command] : t.label),
      key: b.capture ?? b.id,
    }] : []));
  const step = buttons.find(b => b.cmd === STEP);
  return {
    key, label: t.label, positional: t.positional, travel_s: t.travel_s, dpad, capture: buttons,
    stepLabel: step ? step.label : null, timed: t.positional || !!step, remote: t.entity.component === COMPONENT_BUTTON, buttons,
  };
}

/* Le type d'un appareil : la cle que porte sa fiche (le firmware traduit l'ancien numero, mode legacy). Une cle que
   ce catalogue ne connait pas s'affiche comme un volet. */
export const typeKey = (device: Pick<Device, 'type'> | null | undefined): string =>
  (device?.type && types()[device.type] ? device.type : DEVICE_TYPE.shutter);
export const typeOf = (device: Pick<Device, 'type' | 'profile'> | null | undefined): TypeView => typeView(typeKey(device), device?.profile);

export function deviceIcon(device: Device): IconName {
  if (device.central) return declaredIcon(state.profiles?.roles?.central?.icon, ICON.central);
  if (device.zone) return declaredIcon(state.profiles?.roles?.zone?.icon, ICON.zone);
  return typeIcon(typeKey(device));
}

/* Mecanisme d'un appareil : enrole (virtuel), rejeu brut, ou clone (KeeLoq capture). */
export const mechanism = (device: Device): Mechanism => (device.virt ? MECHANISM.enrolment : device.rejeu ? MECHANISM.replay : MECHANISM.clone);
export const isSomfy = (device: Pick<Device, 'proto'> | null | undefined): boolean => device?.proto === PROTOCOL.somfy;

/* Ce qu'est l'appareil, en mots, et s'il porte des reglages d'emission. */
export function kindOf(device: Device): { label: string; hasTx: boolean } {
  if (device.central) return { label: 'centrale', hasTx: false };
  if (device.zone) return { label: 'zone', hasTx: false };
  if (device.rejeu) return { label: 'rejeu (code fixe)', hasTx: true };
  if (device.virt) return { label: isSomfy(device) ? 'Somfy RTS' : 'télécommande virtuelle', hasTx: true };
  return { label: 'télécommande clonée', hasTx: true };
}

/* Marque d'un appareil : celle gravee dans sa fiche, sinon deduite du protocole. Ne depend pas du catalogue. */
export const brandOf = (device: Device): string => device.marque || (isSomfy(device) ? BRAND.somfy : device.rejeu ? BRAND.came : BRAND.profalux);
/* Profil d'un appareil : celui que porte sa fiche ; pour un appareil inclassable, celui de sa marque et de son
   mecanisme. */
export function profileOf(device: Device): ProfileView | null {
  const own = device.profile ? profileById(device.profile) : null;
  if (own) return own;
  const brand = brandOf(device);
  const mech = mechanism(device);
  return profiles().find(p => p.brand === brand && p.mechanism === mech) ?? profiles().find(p => p.brand === brand) ?? null;
}

/* Un champ d'emission reglable d'un profil. */
export interface TxField {
  name: TxFieldName;
  label: string;
  kind: FieldKind;
  defaultValue: number | boolean;
  fixed?: boolean;
  help?: string;
  options?: { value: number; label: string }[];
}

/* Les champs reglables d'un profil, derives des cles de son bloc tx (jamais une liste en dur). La porteuse de Somfy
   RTS est celle de la norme : on la montre, on ne la regle pas. */
/* Les formats de trame Somfy RTS (catalogue, tx.frame_bits) : le schema les enumere, le compilateur verifie la liste. */
type FrameBits = NonNullable<NonNullable<Profile['tx']>['frame_bits']>;
export const FRAME_FORMATS = [{ value: 56, label: '56 bits (standard)' }, { value: 80, label: '80 bits (étendu)' }] as const satisfies readonly { value: FrameBits; label: string }[];
export const frameBitsOf = (v: unknown): FrameBits | undefined => FRAME_FORMATS.find(f => f.value === v)?.value;
export function txFields(profile: ProfileView | null | undefined): TxField[] {
  if (!profile) return [];
  const tx = profile.tx, fields: TxField[] = [];
  fields.push({ name: TX_FIELD.frequency, label: 'Fréquence porteuse (kHz)', kind: FIELD_KIND.number, defaultValue: profile.freq_khz, fixed: profile.encoder === ENCODER.somfyRts });
  if (tx.te_us !== undefined) fields.push({ name: TX_FIELD.te, label: "TE d'émission (µs)", kind: FIELD_KIND.number, defaultValue: tx.te_us });
  if (tx.repeat_bit !== undefined) fields.push({ name: TX_FIELD.repeat, label: 'Bit de répétition', help: 'Émettre comme la télécommande d\'origine.', kind: FIELD_KIND.toggle, defaultValue: tx.repeat_bit });
  if (tx.rmt !== undefined) fields.push({ name: TX_FIELD.rmt, label: 'Émission matérielle (RMT)', kind: FIELD_KIND.toggle, defaultValue: tx.rmt });
  if (tx.frame_bits !== undefined) fields.push({ name: TX_FIELD.frameBits, label: 'Format de trame', kind: FIELD_KIND.choice, defaultValue: tx.frame_bits, options: FRAME_FORMATS.map(f => ({ ...f })) });
  return fields;
}

export const mhz = (khz: number): string => `${(khz / 1000).toFixed(3).replace('.', ',')} MHz`;

export function defaultSummary(field: TxField): string {
  const yesNo = (v: number | boolean): string => (v ? 'oui' : 'non');
  switch (field.name) {
    case TX_FIELD.frequency: return mhz(Number(field.defaultValue));
    case TX_FIELD.te: return `TE ${field.defaultValue} µs`;
    case TX_FIELD.repeat: return `répétition ${yesNo(field.defaultValue)}`;
    case TX_FIELD.rmt: return `RMT ${yesNo(field.defaultValue)}`;
    case TX_FIELD.frameBits: return `${field.defaultValue} bits`;
    default: return String(field.defaultValue);
  }
}

/* Ou mene une methode de la pyramide, avec l'identifiant du profil pour qu'un F5 garde la marque choisie. */
/* Toutes les methodes menent au meme ecran, qui deroule la procedure du protocole (AddFlow, #134 etape 8). */
export const methodRoute = (profile: ProfileView): string => `${TAB.remotes}/${SECTION.procedure}/${encodeURIComponent(profile.id)}`;

/* Phrase de repli par methode, pour un profil sans champ description (les « note » du catalogue sont des notes de
   developpeur, jamais montrees). */
export const METHOD_SENTENCE: Record<Flow, string> = {
  [FLOW.learn]: 'Tu as la télécommande d\'origine : le boîtier copie ses commandes, une capture par bouton.',
  [FLOW.replay]: 'Le boîtier enregistre le signal de ta télécommande et le rejoue à l\'identique.',
  [FLOW.enrolPfx]: 'Le boîtier devient une nouvelle télécommande, que le moteur apprend. La télécommande d\'origine sert au geste de validation.',
  [FLOW.createSomfy]: 'Pas besoin de télécommande d\'origine : le boîtier choisit une adresse et le moteur l\'apprend en mode appairage.',
};

/* Espace insecable entre le nombre et l'unite : « MHz » ne passe jamais seul a la ligne. */
const BAND_LABEL: Record<string, string> = { [BAND.mhz868]: '868\u00a0MHz', [BAND.mhz433]: '433\u00a0MHz' };
export const bandLabel = (band: string): string => BAND_LABEL[band] ?? `${band}\u00a0MHz`;
/* Couleur d'une bande (tuiles de marque) : une variable par bande, declaree dans styles/bands.css. */
const BAND_COLOR: Record<string, string> = { [BAND.mhz868]: 'var(--band-868)', [BAND.mhz433]: 'var(--band-433)' };
export const bandColor = (band: string): string => BAND_COLOR[band] ?? 'var(--muted)';
export const hasComma = (s: string): boolean => String(s).includes(',');   // un nom sert d'identifiant dans des listes a virgules
