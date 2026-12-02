// Horaires d'un boitier OpenProfalux (programmes et simulation de presence), pilotes depuis la page du boitier,
// comme dans Home Assistant. Ce que publie le firmware (shutters.c publish_sched, sched_text.h) :
//   sched/state   {"presence":true,"ecart":20,"max":16,"programmes":[{"index":1,"actif":true,"libelle":"lun.-ven. 07:30 ouvrir Salon"}]}
//                 (retenu, republie a chaque changement : API, Home Assistant, portail, restauration)
// et ce qu'il accepte : sched/presence/set ON|OFF, sched/program/<n>/set ON|OFF (n = 1 pour le premier). La
// liste se compose sur le boitier (ou par sched/set, le JSON de POST /api/sched) : le portail active ou coupe.
import { SCHEDULE_ICON } from "./kinds.generated.js";
import { CONTROL, FACT, KIND_PLACE, type Fact, type FamilyCommand, type KindDecl, type ControlValue } from "../opencloudapp/server/src/family-contract.js";

/** Chemins et mots du firmware (sched_text.h : SCHED_TOPIC_*, SCHED_SWITCH_*), declares ici une fois. */
export const SCHED_PATH = {
  state: "sched/state",
  presenceSet: "sched/presence/set",
  programSet: (n: number): string => `sched/program/${n}/set`,
} as const;
export const SCHED_SWITCH = { on: "ON", off: "OFF" } as const;

export const SCHED_KIND = { presence: "sched-presence", program: "sched-program" } as const;
/** L'interrupteur de chaque carte d'horaire. */
export const SCHED_CONTROL = { on: "on" } as const;
/** Identifiants des cartes : un point, qu'un appareil du boitier n'a jamais (cover_slug : lettres, chiffres, _ et -),
 *  donc aucune confusion possible avec un volet ou une telecommande. */
export const SCHED_DEVICE = { presence: "sched.presence", programPrefix: "sched." } as const;
const programDevice = (n: number): string => `${SCHED_DEVICE.programPrefix}${n}`;

const GROUP = { fr: "Horaires", en: "Schedules" };

export const SCHED_KINDS = [
  { id: SCHED_KIND.presence, label: { fr: "Simulation de présence", en: "Presence simulation" }, icon: SCHEDULE_ICON,
    place: KIND_PLACE.box, group: GROUP,
    hint: {
      fr: "Les programmes horaires de ce boîtier. Ils tournent dans le boîtier, même sans internet : ici, on les active ou on les coupe. On les compose dans l'onglet Horaires du boîtier. La simulation de présence décale chaque jour l'heure des programmes qui le demandent.",
      en: "This box's schedules. They run in the box, even without internet: here you turn them on or off. They are written in the box's Schedules tab. Presence simulation shifts, each day, the time of the programs that ask for it.",
    },
    controls: [{ kind: CONTROL.toggle, id: SCHED_CONTROL.on, label: { fr: "Active", en: "On" } }] },
  { id: SCHED_KIND.program, label: { fr: "Programme horaire", en: "Schedule" }, icon: SCHEDULE_ICON,
    place: KIND_PLACE.box, group: GROUP,
    controls: [{ kind: CONTROL.toggle, id: SCHED_CONTROL.on, label: { fr: "Actif", en: "On" } }] },
] satisfies readonly KindDecl[];

const isObj = (v: unknown): v is Record<string, unknown> => !!v && typeof v === "object" && !Array.isArray(v);
const json = (s: string): Record<string, unknown> | null => {
  try { const v: unknown = JSON.parse(s); return isObj(v) ? v : null; } catch { return null; }
};
const posInt = (v: unknown): v is number => typeof v === "number" && Number.isInteger(v) && v >= 1;

/** sched/state -> faits : la carte de la presence, une carte par programme, et le retrait des places au-dela de la
 *  liste (un programme supprime sur le boitier disparait du portail). null si le chemin n'est pas celui-la ;
 *  [] si l'etat est illisible (rien n'est invente). */
export function readSchedule(path: string, payload: string): Fact[] | null {
  if (path !== SCHED_PATH.state) return null;
  const o = json(payload);
  if (!o || typeof o.presence !== "boolean" || !posInt(o.max) || !Array.isArray(o.programmes)) return [];
  const max = o.max;
  const facts: Fact[] = [
    { fact: FACT.device, device: SCHED_DEVICE.presence, kind: SCHED_KIND.presence, name: "Simulation de présence" },
    { fact: FACT.state, device: SCHED_DEVICE.presence, control: SCHED_CONTROL.on, value: o.presence },
  ];
  const seen = new Set<number>();
  for (const p of o.programmes) {
    if (!isObj(p) || !posInt(p.index) || p.index > max || typeof p.actif !== "boolean" || typeof p.libelle !== "string" || seen.has(p.index)) return [];
    seen.add(p.index);
    const device = programDevice(p.index);
    facts.push({ fact: FACT.device, device, kind: SCHED_KIND.program, name: `${p.index}. ${p.libelle}` },
               { fact: FACT.state, device, control: SCHED_CONTROL.on, value: p.actif });
  }
  for (let n = 1; n <= max; n++) if (!seen.has(n)) facts.push({ fact: FACT.gone, device: programDevice(n) });
  return facts;
}

/** Interrupteur d'une carte d'horaire -> commande ; null si ce n'en est pas un. */
export function scheduleCommand(device: string, control: string, value: ControlValue | null): FamilyCommand | null {
  if (control !== SCHED_CONTROL.on || typeof value !== "boolean") return null;
  const payload = value ? SCHED_SWITCH.on : SCHED_SWITCH.off;
  if (device === SCHED_DEVICE.presence) return { path: SCHED_PATH.presenceSet, payload };
  if (!device.startsWith(SCHED_DEVICE.programPrefix)) return null;
  const rest = device.slice(SCHED_DEVICE.programPrefix.length);
  if (!/^[1-9][0-9]*$/.test(rest)) return null;
  return { path: SCHED_PATH.programSet(Number(rest)), payload };
}
