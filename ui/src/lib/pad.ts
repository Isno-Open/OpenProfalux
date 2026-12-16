// Le pave d'un profil, tel que l'editeur l'ecrit (docs/PROFILES.md, section 5.1). Module pur : essaye sous node
// (scripts/pad.test.ts).
import type { Button, Command } from '../api/catalog.generated';

/* Colonnes de la grille ou l'editeur place les boutons d'un pave (rangee, colonne : DevicePad les montre a cette place). */
export const PAD_COLUMNS = 3;
/* Prefixe des identifiants donnes par l'editeur : b1, b2... Aucune cle reservee du document de capture (f, m, dv,
   catalog.h) ne commence ainsi ; le schema et le boitier refusent de toute facon un id reserve. */
const ID_PREFIX = 'b';

/** Un bouton du pave d'un appareil, tel que les ecrans le lisent. */
export interface PadButton {
  row: number;       // sa place sur la grille du pave (profiles.json, position)
  col: number;
  id: string;        // son identifiant stable (profiles.json) : ce que l'appui pulse envoie
  cmd: Command;      // ce qu'il fait : une commande, un pas a pas (step) ou un appui (pulse)
  label: string;
  key: string;       // la cle de sa trame dans la capture d'un appareil copie (catalog_button_capture du firmware)
}
/* Ce qu'il faut d'un profil resolu pour choisir le pave. */
export interface PadProfile { types?: readonly string[]; buttons?: readonly Button[] }

/* Les boutons d'un appareil : ceux de son profil s'il en declare pour ce type, sinon ceux du type. Meme regle que
   cfg_device_pad du firmware : un profil d'un autre type (fiche dont le type a ete corrige) ne prete pas ses boutons. */
export const padSource = (typeKey: string, typeButtons: readonly Button[], profile: PadProfile | undefined): readonly Button[] =>
  (profile?.buttons && profile.types?.[0] === typeKey ? profile.buttons : typeButtons);

/* Le pave d'un appareil, dans l'ordre de la place de ses boutons (rangee, puis colonne). Le profil est un parametre
   EXIGE : l'oublier a l'appel est une erreur de compilation, pas un pave de type montre en silence. labelOf donne le
   libelle d'un bouton qui n'en declare pas (celui de sa commande dans le type). */
export function devicePad(typeKey: string, typeButtons: readonly Button[], profile: PadProfile | undefined,
  labelOf: (command: Command) => string): PadButton[] {
  return [...padSource(typeKey, typeButtons, profile)]
    .sort((a, b) => a.position.row - b.position.row || a.position.col - b.position.col)
    .map(b => ({ id: b.id, cmd: b.command, label: b.label ?? labelOf(b.command), key: b.capture ?? b.id, row: b.position.row, col: b.position.col }));
}

/* Deux boutons a la meme place : le pave dessine n'en montrerait qu'un. Rend l'id du second, '' sinon. */
export function samePlace(list: readonly Button[]): string {
  const seen = new Set<string>();
  for (const b of list) {
    const cell = `${b.position.row}:${b.position.col}`;
    if (seen.has(cell)) return b.id;
    seen.add(cell);
  }
  return '';
}
/* Les commandes qu'un pave ne porte pas, parmi celles que son type exige (ses commands) : celles d'un bouton, et
   celles qu'enchaine un bouton pas a pas. Meme regle que le firmware et le generateur, qui refusent un tel pave. */
export function missingCommands(list: readonly Button[], required: readonly string[]): string[] {
  const carried = new Set<string>(list.flatMap(b => [b.command, ...(b.cycle ?? [])]));
  return required.filter(c => !carried.has(c));
}

/* Le gabarit d'un bouton pas a pas : le cycle et le delai entre appuis du premier qu'un type du catalogue declare.
   L'editeur le reprend quand on donne ce comportement a un bouton ; sans aucun, il ne propose pas le pas a pas. */
export function stepTemplate(typeButtons: readonly (readonly Button[])[]): Pick<Button, 'cycle' | 'press_gap_ms'> | null {
  for (const list of typeButtons) {
    const b = list.find(x => x.cycle && x.press_gap_ms !== undefined);
    if (b?.cycle) return { cycle: [...b.cycle], press_gap_ms: b.press_gap_ms };
  }
  return null;
}

/* Un identifiant neuf, jamais celui d'un bouton retire : la trame captee sous un id reste dans le document de
   capture de chaque appareil, et Home Assistant garde son unique_id. Le reprendre ferait d'un bouton neuf un bouton
   deja « capte », qui emettrait la trame de l'ancien (revue de la PR #156). L'instant en base 36 suffit a le rendre
   neuf ; `now` en parametre pour l'essai. */
export function nextButtonId(list: readonly Button[], now: number): string {
  const used = new Set(list.map(b => b.id));
  for (let n = now; ; n++) {
    const id = `${ID_PREFIX}${n.toString(36)}`;
    if (!used.has(id)) return id;
  }
}

/* Les boutons d'un pave de TYPE recopies dans un profil. Un profil ne choisit pas sa cle de capture (le boitier
   refuse `capture` hors d'un type) : un bouton qui en declare une prend cette cle pour id, pour que la trame deja
   captee sous elle (le bouton du portail, rangee sous `up`) reste la sienne. */
export function profileCopyOf(list: readonly Button[]): Button[] {
  return list.map(({ capture, ...b }) => (capture && !list.some(o => o.id === capture) ? { ...b, id: capture } : { ...b }));
}

const utf8 = new TextEncoder();
/* Un nom trop long pour le lecteur du firmware : il compte des octets UTF-8 (max : PAD_LIMITS.labelBytes). */
export const labelTooLong = (label: string, max: number): boolean => utf8.encode(label).length > max;
