// Lecture de profiles.json, la source unique des types, marques et methodes. Les ecrans ne codent en dur aucun
// type ni aucune marque : ils demandent ici. Meme logique que l'interface d'avant (profileFields,
// profileForDevice, deviceKind), rassemblee en un seul module.
import type { Device, Profile, TypeEntry } from './api/types';
import {
  BAND, BRAND, DEVICE_TYPE, FIELD_KIND, FLOW, MECHANISM, PROTOCOL, SECTION, TAB, TX_FIELD,
  type FieldKind, type Mechanism, type TxFieldName,
} from './domain';
import { ICON, type IconName } from './icons';
import { profilesDoc } from './store';
import { decimal, t } from './i18n/index';

export const profiles = (): Profile[] => profilesDoc.value?.profils ?? [];
/* Longueur maximale d'un nom (appareil, telecommande), en octets : name_max de profiles.json (SH_ID_LEN - 1 cote
   firmware). Le repli sert tant que profiles.json n'est pas lu, et contre un name_max a 0, qui refuserait tous les
   noms. */
const NAME_MAX_FALLBACK = 23;
export const nameMax = (): number => profilesDoc.value?.name_max || NAME_MAX_FALLBACK;
/* Longueur d'un nom comme le firmware la compte : en octets UTF-8 (un accent en vaut deux). L'attribut maxlength d'un
   champ compte des caracteres, il ne suffit pas. */
const utf8 = new TextEncoder();
const byteLength = (name: string): number => utf8.encode(name).length;
/* Un nom d'appareil trop long : le firmware le tronquerait en silence a la creation (get_or_create), et l'appareil
   ne porterait plus le nom saisi. L'interface le refuse avant l'envoi, comme le firmware le fait au renommage. */
export const nameTooLong = (name: string): boolean => byteLength(name) > nameMax();
export const nameTooLongText = (): string => t('Nom trop long : {0} octets au plus (un accent en compte deux)', nameMax());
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
export const types = (): Record<string, TypeEntry> => profilesDoc.value?.types ?? {};

/* Icone d'un type ou d'un role : le dessin de la planche que profiles.json NOMME (le portail cloud lit la meme
   declaration : meme dessin des deux cotes). Un nom absent ou hors de la planche prend le dessin de repli. */
const ICON_NAMES: readonly string[] = Object.values(ICON);
const isIconName = (name: string | undefined): name is IconName => name !== undefined && ICON_NAMES.includes(name);
const declaredIcon = (name: string | undefined, fallback: IconName): IconName => (isIconName(name) ? name : fallback);
export const typeIcon = (key: string): IconName => declaredIcon(types()[key]?.icon, ICON.shutter);

export function typeKey(device: Pick<Device, 'type'> | null | undefined): string {
  const t = types();
  const code = typeof device?.type === 'number' ? device.type : 0;
  return Object.keys(t).find(k => t[k]?.code === code) ?? DEVICE_TYPE.shutter;
}

export function deviceIcon(device: Device): IconName {
  if (device.central) return declaredIcon(profilesDoc.value?.roles?.central?.icon, ICON.central);
  if (device.zone) return declaredIcon(profilesDoc.value?.roles?.zone?.icon, ICON.zone);
  return typeIcon(typeKey(device));
}

/* Mecanisme d'un appareil : enrole (virtuel), rejeu brut, ou clone (KeeLoq capture). */
export const mechanism = (device: Device): Mechanism => (device.virt ? MECHANISM.enrolment : device.rejeu ? MECHANISM.replay : MECHANISM.clone);
export const isSomfy = (device: Pick<Device, 'proto'> | null | undefined): boolean => device?.proto === PROTOCOL.somfy;
export const isIo = (device: Pick<Device, 'proto'> | null | undefined): boolean => device?.proto === PROTOCOL.io;
export const isBubendorff = (device: Pick<Device, 'proto'> | null | undefined): boolean => device?.proto === PROTOCOL.bubendorff;
/* Volet cree sans capture (Somfy RTS, Bubendorff) : aucune telecommande Profalux a lui apprendre. */
export const isCreated = (device: Pick<Device, 'proto'> | null | undefined): boolean => isSomfy(device) || isBubendorff(device);
/* Parcours d'ajout propre a un protocole : une marque peut en porter plusieurs (Somfy : RTS 433 et io 868), le
   protocole grave dans la fiche leve l'ambiguite. */
const PROTOCOL_FLOW: Partial<Record<string, string>> = { [PROTOCOL.somfy]: FLOW.createSomfy, [PROTOCOL.bubendorff]: FLOW.createBubendorff, [PROTOCOL.io]: FLOW.pairIo };

/* Ce qu'est l'appareil, en mots, et s'il porte des reglages d'emission. */
export function kindOf(device: Device): { label: string; hasTx: boolean } {
  if (device.central) return { label: t('centrale'), hasTx: false };
  if (device.zone) return { label: t('zone'), hasTx: false };
  if (device.rejeu) return { label: t('rejeu (code fixe)'), hasTx: true };
  if (device.virt && isIo(device)) return { label: 'io-homecontrol 1W', hasTx: true };
  if (device.virt && isBubendorff(device)) return { label: BRAND.bubendorff, hasTx: true };
  if (device.virt) return { label: isSomfy(device) ? 'Somfy RTS' : t('télécommande virtuelle'), hasTx: true };
  return { label: t('télécommande clonée'), hasTx: true };
}

/* Marque d'un appareil : celle gravee dans sa fiche, sinon deduite du protocole. Ne depend pas de profiles.json. */
export const brandOf = (device: Device): string => device.marque || (isSomfy(device) ? BRAND.somfy : isBubendorff(device) ? BRAND.bubendorff : device.rejeu ? BRAND.came : BRAND.profalux);
/* Profil d'un appareil : celui de sa marque et de son protocole, sinon de son mecanisme. */
export function profileOf(device: Device): Profile | null {
  const brand = brandOf(device);
  const mech = mechanism(device);
  const flow = device.proto ? PROTOCOL_FLOW[device.proto] : undefined;
  const ofBrand = profiles().filter(p => p.marque === brand);
  return (flow ? ofBrand.find(p => p.flow === flow) : undefined) ?? ofBrand.find(p => p.mecanisme === mech) ?? ofBrand[0] ?? null;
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

/* Les champs reglables d'un profil, derives des cles de son bloc tx (jamais une liste en dur). */
export function txFields(profile: Profile | null | undefined): TxField[] {
  if (!profile) return [];
  const tx = profile.tx ?? {}, fields: TxField[] = [];
  if (profile.freq_khz) fields.push({ name: TX_FIELD.frequency, label: t('Fréquence porteuse (kHz)'), kind: FIELD_KIND.number, defaultValue: profile.freq_khz, fixed: profile.marque === BRAND.somfy });
  if (tx.te_us !== undefined) fields.push({ name: TX_FIELD.te, label: t('TE d\'émission (µs)'), kind: FIELD_KIND.number, defaultValue: tx.te_us });
  if (tx.repeat_bit !== undefined) fields.push({ name: TX_FIELD.repeat, label: t('Bit de répétition'), help: t('Émettre comme la télécommande d\'origine.'), kind: FIELD_KIND.toggle, defaultValue: tx.repeat_bit });
  if (tx.rmt !== undefined) fields.push({ name: TX_FIELD.rmt, label: t('Émission matérielle (RMT)'), kind: FIELD_KIND.toggle, defaultValue: tx.rmt });
  if (tx.frame_bits !== undefined) fields.push({ name: TX_FIELD.frameBits, label: t('Format de trame'), kind: FIELD_KIND.choice, defaultValue: tx.frame_bits, options: [{ value: 56, label: '56 bits (standard)' }, { value: 80, label: t('80 bits (étendu)') }] });
  return fields;
}

export const mhz = (khz: number): string => `${decimal((khz / 1000).toFixed(3))} MHz`;

export function defaultSummary(field: TxField): string {
  const yesNo = (v: number | boolean): string => (v ? t('oui') : t('non'));
  switch (field.name) {
    case TX_FIELD.frequency: return mhz(Number(field.defaultValue));
    case TX_FIELD.te: return `TE ${field.defaultValue} µs`;
    case TX_FIELD.repeat: return t('répétition {0}', yesNo(field.defaultValue));
    case TX_FIELD.rmt: return `RMT ${yesNo(field.defaultValue)}`;
    case TX_FIELD.frameBits: return `${field.defaultValue} bits`;
    default: return String(field.defaultValue);
  }
}

/* Ou mene une methode de la pyramide : les adresses d'aujourd'hui, avec l'index du profil pour qu'un F5 garde
   la marque choisie (l'enrolement la perdait). */
export function methodRoute(profile: Profile): string {
  const i = profiles().indexOf(profile);
  if (profile.flow === FLOW.learn || profile.flow === FLOW.replay) return `${TAB.remotes}/${SECTION.learn}/${i}`;
  if (profile.flow === FLOW.enrolPfx) return `${TAB.remotes}/${SECTION.enrol}/${i}`;
  if (profile.flow === FLOW.createSomfy) return `${TAB.remotes}/${SECTION.somfy}/${i}`;
  if (profile.flow === FLOW.createBubendorff) return `${TAB.remotes}/${SECTION.bubendorff}/${i}`;
  if (profile.flow === FLOW.pairIo) return `${TAB.remotes}/${SECTION.io}/${i}`;
  return `${TAB.remotes}/${SECTION.add}`;
}

/* Phrase de repli par methode, pour un profil sans champ description (les « note » de profiles.json sont des
   notes de developpeur, jamais montrees). */
const methodSentences = (): Record<string, string> => ({
  [FLOW.learn]: t('Tu as la télécommande d\'origine : le boîtier copie ses commandes, une capture par bouton.'),
  [FLOW.replay]: t('Le boîtier enregistre le signal de ta télécommande et le rejoue à l\'identique.'),
  [FLOW.enrolPfx]: t('Le boîtier devient une nouvelle télécommande, que le moteur apprend. La télécommande d\'origine sert au geste de validation.'),
  [FLOW.createSomfy]: t('Pas besoin de télécommande d\'origine : le boîtier choisit une adresse et le moteur l\'apprend en mode appairage.'),
  [FLOW.createBubendorff]: t('Le boîtier devient un émetteur supplémentaire. La télécommande principale sert à l\'enrôlement et continue de marcher.'),
  [FLOW.pairIo]: t('Ta télécommande io d\'origine autorise, le boîtier s\'ajoute comme une télécommande de plus. Elle continue de fonctionner.'),
});
export const methodSentence = (flow: string): string => methodSentences()[flow] ?? '';

/* Espace insecable entre le nombre et l'unite : « MHz » ne passe jamais seul a la ligne. */
const BAND_LABEL: Record<string, string> = { [BAND.mhz868]: '868\u00a0MHz', [BAND.mhz433]: '433\u00a0MHz' };
export const bandLabel = (band: string): string => BAND_LABEL[band] ?? `${band}\u00a0MHz`;
/* Couleur d'une bande (tuiles de marque) : une variable par bande, declaree dans styles/bands.css. */
const BAND_COLOR: Record<string, string> = { [BAND.mhz868]: 'var(--band-868)', [BAND.mhz433]: 'var(--band-433)' };
export const bandColor = (band: string): string => BAND_COLOR[band] ?? 'var(--muted)';
export const hasComma = (s: string): boolean => String(s).includes(',');   // un nom sert d'identifiant dans des listes a virgules
