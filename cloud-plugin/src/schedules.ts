// Simulation de presence d'un boitier OpenProfalux, pilotee depuis la page du boitier, comme dans Home Assistant.
// Ce que publie le firmware (shutters.c publish_sched, sched_text.h) :
//   sched/state   {"presence":true,"ecart":20,"max":16,"programmes":[{"index":1,"actif":true,"libelle":"lun.-ven. 07:30 ouvrir Salon"}]}
//                 (retenu, republie a chaque changement : API, Home Assistant, portail, restauration)
// et ce qu'il accepte : sched/presence/set ON|OFF. Les programmes, eux, se lisent et se composent dans l'editeur de
// listes du portail (schedule-list.ts, sched/list et sched/set) : chacun y a son interrupteur, ils n'ont plus de carte.
import { SCHEDULE_ICON } from "./kinds.generated.js";
import { SCHED_MAX, SCHED_SWITCH, SCHED_TOPIC } from "./sched.generated.js";
import { CONTROL, FACT, KIND_PLACE, type Fact, type FamilyCommand, type KindDecl, type ControlValue } from "../opencloudapp/server/src/family-contract.js";

/** Chemins du firmware (sched_text.h : SCHED_TOPIC_*), lus dans le firmware (sched.generated.ts). */
export const SCHED_PATH = { state: SCHED_TOPIC.state, presenceSet: SCHED_TOPIC.presenceSet } as const;
export { SCHED_SWITCH };

export const SCHED_KIND = { presence: "sched-presence" } as const;
/** L'interrupteur de la carte. */
export const SCHED_CONTROL = { on: "on" } as const;
/** Identifiants des cartes : un point, qu'un appareil du boitier n'a jamais (cover_slug : lettres, chiffres, _ et -),
 *  donc aucune confusion possible avec un volet ou une telecommande. Les cartes de programme (« sched.<n> ») des
 *  versions precedentes du plugin sont retirees a chaque lecture de l'etat. */
export const SCHED_DEVICE = { presence: "sched.presence", programPrefix: "sched." } as const;
const programDevice = (n: number): string => `${SCHED_DEVICE.programPrefix}${n}`;

/** Texte affiche : en francais, y compris dans le champ `en` que le contrat exige (AGENTS.md : le texte affiche a
 *  l'utilisateur est en francais). Une seule chaine par libelle, donnee aux deux langues. */
const fr = (text: string): { fr: string; en: string } => ({ fr: text, en: text });

export const SCHED_KINDS = [
  { id: SCHED_KIND.presence, label: fr("Simulation de présence"), icon: SCHEDULE_ICON,
    place: KIND_PLACE.box, group: fr("Présence"),
    hint: fr("Active, la simulation de présence décale chaque jour, d'un écart tiré au hasard, l'heure des programmes marqués « heure variable ». Les programmes se composent dans l'onglet Horaires."),
    controls: [{ kind: CONTROL.toggle, id: SCHED_CONTROL.on, label: fr("Active") }] },
] satisfies readonly KindDecl[];

const isObj = (v: unknown): v is Record<string, unknown> => !!v && typeof v === "object" && !Array.isArray(v);
const json = (s: string): Record<string, unknown> | null => {
  try { const v: unknown = JSON.parse(s); return isObj(v) ? v : null; } catch { return null; }
};

/** sched/state -> la carte de la presence, et le retrait des cartes de programme d'avant. null si le chemin n'est
 *  pas celui-la ; [] si l'etat est illisible (rien n'est invente). */
export function readSchedule(path: string, payload: string): Fact[] | null {
  if (path !== SCHED_PATH.state) return null;
  const o = json(payload);
  if (!o || typeof o.presence !== "boolean") return [];
  const facts: Fact[] = [
    { fact: FACT.device, device: SCHED_DEVICE.presence, kind: SCHED_KIND.presence, name: "Simulation de présence" },
    { fact: FACT.state, device: SCHED_DEVICE.presence, control: SCHED_CONTROL.on, value: o.presence },
  ];
  for (let n = 1; n <= SCHED_MAX; n++) facts.push({ fact: FACT.gone, device: programDevice(n) });
  return facts;
}

/** Interrupteur de la presence -> commande ; null si ce n'en est pas un. */
export function scheduleCommand(device: string, control: string, value: ControlValue | null): FamilyCommand | null {
  if (device !== SCHED_DEVICE.presence || control !== SCHED_CONTROL.on || typeof value !== "boolean") return null;
  return { path: SCHED_PATH.presenceSet, payload: value ? SCHED_SWITCH.on : SCHED_SWITCH.off };
}
