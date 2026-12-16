// Le pave d'un profil, tel que l'editeur l'ecrit (docs/PROFILES.md, section 5.1). Module pur : essaye sous node
// (scripts/pad.test.ts).
import type { Button } from '../api/catalog.generated';

/* Colonnes du pave : les boutons s'y rangent dans l'ordre, une rangee apres l'autre (DevicePad les montre ainsi). */
export const PAD_COLUMNS = 3;
/* Prefixe des identifiants donnes par l'editeur : b1, b2... Aucune cle reservee du document de capture (f, m, dv,
   catalog.h) ne commence ainsi ; le schema et le boitier refusent de toute facon un id reserve. */
const ID_PREFIX = 'b';

/* Les boutons d'un appareil : ceux de son profil s'il en declare pour ce type, sinon ceux du type. Meme regle que
   cfg_device_pad du firmware : un profil d'un autre type (fiche dont le type a ete corrige) ne prete pas ses boutons. */
export const padSource = (typeKey: string, typeButtons: readonly Button[], profile?: { types?: readonly string[]; buttons?: readonly Button[] }): readonly Button[] =>
  (profile?.buttons && profile.types?.[0] === typeKey ? profile.buttons : typeButtons);

/* La place de chaque bouton suit son rang dans la liste. */
export const padButtonsOf = (list: readonly Button[]): Button[] =>
  list.map((b, i) => ({ ...b, position: { row: Math.floor(i / PAD_COLUMNS), col: i % PAD_COLUMNS } }));

/* Un identifiant libre : b1, b2... Il ne suit pas le nom, qui peut changer ; Home Assistant et la capture gardent l'id. */
export function nextButtonId(list: readonly Button[]): string {
  const used = new Set(list.map(b => b.id));
  for (let n = 1; ; n++) {
    const id = `${ID_PREFIX}${n}`;
    if (!used.has(id)) return id;
  }
}

const utf8 = new TextEncoder();
/* Un nom trop long pour le lecteur du firmware : il compte des octets UTF-8 (max : PAD_LIMITS.labelBytes). */
export const labelTooLong = (label: string, max: number): boolean => utf8.encode(label).length > max;
