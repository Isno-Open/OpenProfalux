// Programmations : la nature d'une cible, comme sched_target_kind (firmware/main/sched.c). L'onglet et les fausses
// donnees partagent cette seule regle cote interface.
import type { Device } from './api/types';
import { DEVICE_TYPE, TARGET_KIND, type TargetKind } from './domain';

/* Le type est la cle du catalogue (#134) ; une fiche sans type est un volet, comme cote firmware. */
const isShutter = (d: Device): boolean => (d.type ?? DEVICE_TYPE.shutter) === DEVICE_TYPE.shutter;
/* Meme decoupage que cfg_members_next (cfg_model.c) : virgules, espaces de tete. */
const memberIds = (csv: string | undefined): string[] => (csv ?? '').split(',').map(m => m.replace(/^ +/, '')).filter(Boolean);
const isZone = (d: Device): boolean => !d.central && !!d.members;

/* D'apres tout ce que l'ordre atteint : membres d'une centrale (comme shutters_cmd : ni elle-meme ni une centrale)
   et suiveurs d'une zone (comme zone_follow : ni elle-meme, ni une centrale, ni une autre zone), y compris ceux
   d'une zone membre d'une centrale. Le type passe d'abord : un portail a suiveurs reste un portail. */
export function targetKindOf(find: (id: string) => Device | undefined, id: string): TargetKind {
  const zoneMovesNonShutter = (z: Device): boolean => memberIds(z.members).some(mid => {
    const m = find(mid);
    return !!m && m !== z && !m.central && !isZone(m) && !isShutter(m);
  });
  const d = id ? find(id) : undefined;
  if (!d) return TARGET_KIND.none;
  if (d.central) {
    const reachesGate = memberIds(d.members).some(mid => {
      const m = find(mid);
      return !!m && m !== d && !m.central && (!isShutter(m) || (isZone(m) && zoneMovesNonShutter(m)));
    });
    return reachesGate ? TARGET_KIND.centralMixed : TARGET_KIND.central;
  }
  if (!isShutter(d)) return TARGET_KIND.notShutter;
  if (isZone(d)) return zoneMovesNonShutter(d) ? TARGET_KIND.zoneMixed : TARGET_KIND.zone;
  return TARGET_KIND.shutter;
}

/* Un entier dans les bornes, comme sched_int_in (sched.c) : rien n'est ramene en silence dans les bornes. */
export const isIntIn = (v: unknown, lo: number, hi: number): v is number =>
  typeof v === 'number' && Number.isInteger(v) && v >= lo && v <= hi;
