// Programmes horaires d'un boitier OpenProfalux, composes depuis le portail : l'editeur generique de listes
// d'OpenCloudApp (boxLists, family-contract.ts), dessine depuis le schema declare ici.
//
// Ce que publie le firmware (shutters.c publish_sched_list, sched_task.c sched_status_json) :
//   sched/list     RETENU, a chaque changement : le JSON de GET /api/sched
//                  {"presence":false,"ecart":20,"programmes":[{"actif":true,"jours":31,"heure":"07:30","cible":"Salon",
//                   "action":"up","position":0,"varier":false,"cible_type":0,...}],"limites":{...},...,"generation":N}
//   sched/refused  NON retenu : la raison d'un refus de sched/set, en clair, publiee AVANT la republication de
//                  sched/list (sinon le portail prendrait celle-ci pour l'accord du boitier)
// et ce qu'il accepte : sched/set, la liste ENTIERE, le JSON de POST /api/sched (presence, ecart, programmes et
// generation, tous obligatoires). Les bornes, les mots des ordres et les sujets sont lus dans le firmware (sched.generated.ts).
//
// Le contrat ne passe a writeList() que les elements de la liste. Le firmware exige aussi la simulation de
// presence et son ecart : le plugin garde donc, par boitier, ceux de la derniere liste publiee, et refuse
// d'ecrire tant qu'il ne les a pas lus. Il garde aussi les appareils du boitier (cover/<id>/attrs) : ce sont
// les options du choix « Appareil », que la liste publiee ne porte pas.
//
// GENERATION de la liste : le firmware la change a chaque changement accepte (et a chaque demarrage), et la
// publie dans sched/state ET dans sched/list. Une liste dont la generation n'est pas celle du dernier sched/state
// est PERIMEE : sa publication s'est perdue (mesure du 2026-12-03 sur l'ATOM, memoire epuisee : le broker gardait
// une liste de 0 programme alors que le boitier en avait 16). Composer sur elle et la renvoyer entiere aurait
// efface les programmes. writeList refuse donc d'ecrire sur une liste perimee, et le dit ; le firmware, lui,
// refuse un sched/set dont la generation n'est pas la sienne (changement arrive entre la lecture et l'envoi).
import { FACT, LIST_FIELD, WEEKDAY_PRESET, type BoxListDecl, type Fact, type FamilyCommand, type ListChoiceOption, type ListItem, type ListValue } from "../opencloudapp/server/src/family-contract.js";
import { FEATURE } from "./features.js";
import { DEVICES_MAX } from "./kinds.generated.js";
import { DEVICE_ROLE, SCHED_ACTION, SCHED_ACTION_TEXT, SCHED_GENERATION_FIELD, SCHED_JITTER, SCHED_LIST_PAYLOAD_MAX, SCHED_MAX, SCHED_POS_MAX, SCHED_TARGET_KIND, SCHED_TOPIC, SHUTTER_TYPE } from "./sched.generated.js";

/** Texte affiche : en francais, y compris dans le champ `en` que le contrat exige (comme schedules.ts). */
const fr = (text: string): { fr: string; en: string } => ({ fr: text, en: text });

export const SCHED_LIST_ID = "horaires";
/** Cles des champs d'un element de la liste (schema du portail). */
export const LIST_KEY = { enabled: "enabled", device: "device", order: "order", position: "position", time: "time", days: "days", vary: "vary" } as const;
/** Champs du JSON des horaires, tels que le firmware les ecrit et les lit (sched_task.c to_json, parse). */
export const FW_FIELD = {
  presence: "presence", jitter: "ecart", programs: "programmes",
  on: "actif", days: "jours", time: "heure", target: "cible", action: "action", position: "position", vary: "varier", targetKind: "cible_type",
  generation: SCHED_GENERATION_FIELD,
} as const;
/** Pourquoi writeList refuse d'ecrire : dit a l'utilisateur (le coeur rend le message d'une erreur levee). */
export const WRITE_REFUSAL = {
  stale: "liste périmée : le boîtier a changé ses programmes depuis cette liste, et sa nouvelle liste n'est pas encore arrivée. Rien n'a été envoyé ; réessayez dans un instant.",
  noState: "état des horaires du boîtier pas encore reçu : impossible de vérifier que cette liste est à jour. Rien n'a été envoyé.",
} as const;

type SchedAction = (typeof SCHED_ACTION)[keyof typeof SCHED_ACTION];
type TargetKind = (typeof SCHED_TARGET_KIND)[keyof typeof SCHED_TARGET_KIND];
const ACTIONS: readonly string[] = Object.values(SCHED_ACTION);
const isAction = (v: unknown): v is SchedAction => typeof v === "string" && ACTIONS.includes(v);
const TARGET_KINDS: readonly number[] = Object.values(SCHED_TARGET_KIND);
const isTargetKind = (v: unknown): v is TargetKind => typeof v === "number" && TARGET_KINDS.includes(v);

/** Les ordres, dans l'ordre du firmware (sched_action_t), avec son verbe (« ouvrir ») en libelle. */
const ACTION_KEYS = Object.keys(SCHED_ACTION).filter((k): k is keyof typeof SCHED_ACTION & keyof typeof SCHED_ACTION_TEXT => Object.hasOwn(SCHED_ACTION_TEXT, k));
const capital = (s: string): string => s.charAt(0).toUpperCase() + s.slice(1);
const ORDER_OPTIONS: ListChoiceOption[] = ACTION_KEYS.map((k) => ({ value: SCHED_ACTION[k], label: fr(capital(SCHED_ACTION_TEXT[k])) }));

/** Intertitres du choix « Appareil », par nature de cible (sched_target_kind_t), dans l'ordre de l'interface du
 *  boitier (SchedulesView.vue) ; puis les cibles d'un programme existant que le boitier refuse ou ne trouve pas :
 *  elles restent choisies (la liste se lit en entier), le boitier dira pourquoi a l'envoi. */
const GROUP_OF: Readonly<Record<TargetKind, { order: number; label: { fr: string; en: string } }>> = {
  [SCHED_TARGET_KIND.shutter]: { order: 0, label: fr("Volets") },
  [SCHED_TARGET_KIND.central]: { order: 1, label: fr("Centrales") },
  [SCHED_TARGET_KIND.zone]: { order: 2, label: fr("Zones") },
  [SCHED_TARGET_KIND.notShutter]: { order: 3, label: fr("Non programmables") },
  [SCHED_TARGET_KIND.centralMixed]: { order: 3, label: fr("Non programmables") },
  [SCHED_TARGET_KIND.zoneMixed]: { order: 3, label: fr("Non programmables") },
  [SCHED_TARGET_KIND.none]: { order: 4, label: fr("Introuvables") },
};
const PROGRAMMABLE: readonly TargetKind[] = [SCHED_TARGET_KIND.shutter, SCHED_TARGET_KIND.central, SCHED_TARGET_KIND.zone];

/** La liste du boitier, telle que le portail la dessine. Bornes lues dans le firmware. Valeurs d'un nouveau
 *  programme : celles de l'interface du boitier (SchedulesView.vue, addProgram), sauf « heure variable », que
 *  le boitier coche quand sa simulation de presence est active et que le schema ne peut pas faire dependre. */
export const SCHED_LIST = {
  id: SCHED_LIST_ID, label: fr("Horaires"), addLabel: fr("Ajouter un programme"), max: SCHED_MAX, enabled: LIST_KEY.enabled,
  // un boitier d'avant les horaires garde l'onglet, qui dit la version requise au lieu d'un editeur vide
  requires: FEATURE.schedules,
  hint: fr("Les programmes horaires de ce boîtier. Ils tournent dans le boîtier, même sans internet. Un portail ne se programme pas."),
  fields: [
    { kind: LIST_FIELD.toggle, key: LIST_KEY.enabled, label: fr("Actif") },
    // options : les appareils du boitier, groupes par nature (deviceOptions)
    { kind: LIST_FIELD.choice, key: LIST_KEY.device, label: fr("Appareil") },
    { kind: LIST_FIELD.choice, key: LIST_KEY.order, label: fr("Ordre"), options: ORDER_OPTIONS },
    { kind: LIST_FIELD.number, key: LIST_KEY.position, label: fr("Fermeture"), min: 0, max: SCHED_POS_MAX, step: 1, unit: "%",
      hint: fr(`0 % ouvert, ${SCHED_POS_MAX} % fermé. Vers un volet seulement, pas une centrale ni une zone.`),
      visibleWhen: { field: LIST_KEY.order, equals: [SCHED_ACTION.pos] } },
    { kind: LIST_FIELD.time, key: LIST_KEY.time, label: fr("Heure") },
    { kind: LIST_FIELD.weekdays, key: LIST_KEY.days, label: fr("Jours") },
    { kind: LIST_FIELD.toggle, key: LIST_KEY.vary, label: fr("Heure variable"), short: fr("heure variable"),
      hint: fr("Avec la simulation de présence active, l'heure est décalée chaque jour d'un écart tiré au hasard.") },
  ],
  defaults: { [LIST_KEY.enabled]: true, [LIST_KEY.order]: SCHED_ACTION.up, [LIST_KEY.time]: "07:30", [LIST_KEY.days]: WEEKDAY_PRESET.week,
    [LIST_KEY.position]: Math.round(SCHED_POS_MAX / 2), [LIST_KEY.vary]: false },
} satisfies BoxListDecl;

/** Un appareil du boitier, vu par les horaires : ce que sa description publie (cover/<id>/attrs). */
export type ScheduleDevice = { name: string; type: string; role: string | null };
type BoxSchedule = {
  devices: Map<string, ScheduleDevice>;
  /** cibles des programmes de la derniere liste, avec la nature que le BOITIER leur donne (cible_type) */
  targets: Map<string, TargetKind>;
  /** simulation de presence, ecart et generation de la derniere liste : sched/set les exige */
  doc: { presence: boolean; jitter: number; generation: number } | null;
  /** generation du dernier sched/state ; null tant qu'il n'est pas lu (ou illisible) */
  stateGeneration: number | null;
  /** par programme publie (meme rang), sa position de reserve hors ordre position, et ce qui l'identifie */
  kept: readonly KeptPosition[];
};
/** Position qu'un programme hors ordre position garde sur le boitier (l'interface du boitier en met une a chaque
 *  programme) : invisible dans l'editeur, elle est pourtant comparee par sched_same_program. La perdre a l'envoi
 *  ferait passer le programme pour modifie, et sched_carry_last le rearmerait : enregistre pendant la minute ou il
 *  vient de partir, il repartirait (revue Codex de #173, reproduit sur sched.c). */
type KeptPosition = { key: string; position: number };
/** Ce qui identifie un programme pour sched_same_program, position mise a part. */
const programKey = (on: boolean, days: number, time: string, target: string, action: string, vary: boolean): string =>
  JSON.stringify([on, days, time, target, action, vary]);
/** La position de reserve d'un programme identique a un publie : au meme rang d'abord, puis au premier libre, chaque
 *  publie ne servant qu'une fois (l'appariement de sched_carry_last). undefined : programme nouveau ou modifie. */
function keptPosition(kept: readonly KeptPosition[], used: boolean[], index: number, key: string): number | undefined {
  const at = kept[index]?.key === key && !used[index] ? index : kept.findIndex((k, i) => !used[i] && k.key === key);
  if (at < 0) return undefined;
  used[at] = true;
  return kept[at]!.position;
}
const boxes = new Map<string, BoxSchedule>();
const boxOf = (box: string): BoxSchedule => {
  let b = boxes.get(box);
  if (!b) { b = { devices: new Map(), targets: new Map(), doc: null, stateGeneration: null, kept: [] }; boxes.set(box, b); }
  return b;
};
/** Oublie tout ce que le plugin garde des boitiers (essais). */
export function clearScheduleBoxes(): void { boxes.clear(); }

/** Nature d'un appareil d'apres sa description, quand le boitier ne l'a pas encore donnee : la centrale d'abord,
 *  puis le type (un portail ne se programme pas), puis la zone, comme sched_target_kind (sched.c). Une centrale
 *  ou une zone qui ferait bouger un portail n'est pas reconnue ici : le boitier la refuse a l'envoi, en disant
 *  pourquoi. */
function kindFromAttrs(d: ScheduleDevice): TargetKind {
  if (d.role === DEVICE_ROLE.central) return SCHED_TARGET_KIND.central;
  if (d.type !== SHUTTER_TYPE) return SCHED_TARGET_KIND.notShutter;
  return d.role === DEVICE_ROLE.zone ? SCHED_TARGET_KIND.zone : SCHED_TARGET_KIND.shutter;
}

/** Options du choix « Appareil » : les appareils programmables du boitier, et chaque cible d'un programme existant
 *  (sans elle, le portail refuserait la liste entiere), rangees par nature puis par nom. */
export function deviceOptions(b: BoxSchedule): ListChoiceOption[] {
  const all = new Map<string, TargetKind>();
  for (const [id, d] of b.devices) all.set(id, kindFromAttrs(d));
  for (const [id, k] of b.targets) all.set(id, k);   // le boitier decide pour les cibles qu'il a jugees
  const nameOf = (id: string): string => b.devices.get(id)?.name ?? id;
  return [...all].filter(([id, k]) => PROGRAMMABLE.includes(k) || b.targets.has(id))
    .sort(([ia, ka], [ib, kb]) => GROUP_OF[ka].order - GROUP_OF[kb].order || nameOf(ia).localeCompare(nameOf(ib)))
    .map(([id, k]) => ({ value: id, label: fr(nameOf(id)), group: GROUP_OF[k].label }));
}
const optionsFact = (b: BoxSchedule): Fact => ({ fact: FACT.list, list: SCHED_LIST_ID, options: { [LIST_KEY.device]: deviceOptions(b) } });

/** Appareils admis par boitier : le double de ce que porte le firmware. Le broker peut retenir des appareils que le
 *  boitier n'a plus (supprimes cloud coupe, sauvegarde restauree sous d'autres noms) : comptes au plus juste, ils
 *  prendraient la place de vrais volets. Au-dela, le boitier n'est pas un des notres. */
export const BOX_DEVICES_MAX = 2 * DEVICES_MAX;
/** Description d'un appareil lue (null : appareil retire) -> les options du choix « Appareil » a jour. */
export function noteScheduleDevice(box: string, device: string, d: ScheduleDevice | null): Fact {
  const b = boxOf(box);
  if (!d) b.devices.delete(device);
  else if (b.devices.has(device) || b.devices.size < BOX_DEVICES_MAX) b.devices.set(device, d);
  return optionsFact(b);
}

const isObj = (v: unknown): v is Record<string, unknown> => !!v && typeof v === "object" && !Array.isArray(v);
const json = (s: string): Record<string, unknown> | null => {
  try { const v: unknown = JSON.parse(s); return isObj(v) ? v : null; } catch { return null; }
};
const intIn = (v: unknown, lo: number, hi: number): v is number => typeof v === "number" && Number.isInteger(v) && v >= lo && v <= hi;
/** Une generation : un entier positif ou nul (le firmware l'ecrit sur 32 bits), que le JSON garde exact. */
const isGeneration = (v: unknown): v is number => intIn(v, 0, Number.MAX_SAFE_INTEGER);

/** sched/state -> sa generation, gardee pour le boitier (le garde-fou de writeList) ; rien a rendre, readSchedule
 *  (schedules.ts) en fait la carte. Un etat illisible ou sans generation oublie la precedente : on n'ecrit plus. */
export function noteScheduleState(box: string, path: string, payload: string): void {
  if (path !== SCHED_TOPIC.state) return;
  const g = json(payload)?.[FW_FIELD.generation];
  boxOf(box).stateGeneration = isGeneration(g) ? g : null;
}
/** sched/list -> la liste ENTIERE et ses options ; null si le chemin n'est pas celui-la ; [] si elle est illisible
 *  (jamais une liste amputee, qui effacerait sur le boitier ce qu'on n'a pas su lire). */
export function readScheduleList(box: string, path: string, payload: string): Fact[] | null {
  if (path !== SCHED_TOPIC.list) return null;
  const o = json(payload);
  if (!o) return [];
  const presence = o[FW_FIELD.presence], jitter = o[FW_FIELD.jitter], programs = o[FW_FIELD.programs], generation = o[FW_FIELD.generation];
  if (typeof presence !== "boolean" || !intIn(jitter, SCHED_JITTER.min, SCHED_JITTER.max) || !Array.isArray(programs) || programs.length > SCHED_MAX
    || !isGeneration(generation)) return [];
  const items: ListItem[] = [];
  const targets = new Map<string, TargetKind>();
  const kept: KeptPosition[] = [];
  for (const p of programs) {
    if (!isObj(p)) return [];
    const on = p[FW_FIELD.on], days = p[FW_FIELD.days], time = p[FW_FIELD.time], target = p[FW_FIELD.target];
    const action = p[FW_FIELD.action], position = p[FW_FIELD.position], vary = p[FW_FIELD.vary], kind = p[FW_FIELD.targetKind];
    if (typeof on !== "boolean" || !intIn(days, 0, WEEKDAY_PRESET.all) || typeof time !== "string" || typeof target !== "string" || target === ""
      || !isAction(action) || typeof vary !== "boolean" || !isTargetKind(kind)) return [];
    // la position ne compte que pour l'ordre position (ailleurs le firmware l'ignore, et le portail aussi)
    const pos = action !== SCHED_ACTION.pos ? undefined : intIn(position, 0, SCHED_POS_MAX) ? position : null;
    if (pos === null) return [];
    targets.set(target, kind);
    // hors ordre position, le firmware ramene une valeur hors bornes a 0 (sched_task.c parse) : la meme ici
    kept.push({ key: programKey(on, days, time, target, action, vary), position: intIn(position, 0, SCHED_POS_MAX) ? position : 0 });
    items.push({ [LIST_KEY.enabled]: on, [LIST_KEY.device]: target, [LIST_KEY.order]: action,
      ...(pos !== undefined ? { [LIST_KEY.position]: pos } : {}), [LIST_KEY.time]: time, [LIST_KEY.days]: days, [LIST_KEY.vary]: vary });
  }
  const b = boxOf(box);
  b.doc = { presence, jitter, generation };
  b.targets = targets;
  b.kept = kept;
  return [{ fact: FACT.list, list: SCHED_LIST_ID, items, options: { [LIST_KEY.device]: deviceOptions(b) } }];
}

/** sched/refused -> le refus de la derniere liste envoyee, avec la raison du boitier ; null si le chemin n'est pas
 *  celui-la. Le coeur le refuse s'il arrive retenu (il resterait sur le broker). */
export function readScheduleRefusal(path: string, payload: string): Fact[] | null {
  if (path !== SCHED_TOPIC.refused) return null;
  const why = payload.trim();
  return [{ fact: FACT.listRefused, list: SCHED_LIST_ID, reason: fr(why === "" ? "liste refusée par le boîtier, sans raison donnée" : why) }];
}

/** Le message entre-t-il dans ce que le boitier recoit (octets, pas caracteres : un nom accentue en prend deux) ? */
export const fitsBox = (payload: string): boolean => new TextEncoder().encode(payload).length <= SCHED_LIST_PAYLOAD_MAX;

/** Liste du portail (deja verifiee contre le schema par le coeur) -> sched/set, non retenu, avec la generation de
 *  la liste sur laquelle elle est composee. null : pas cette liste, presence et ecart du boitier pas encore lus,
 *  element mal forme, ou message trop long pour lui. Leve une erreur, que le coeur rend a l'utilisateur, si la
 *  liste est perimee (sa generation n'est pas celle du dernier sched/state) ou si l'etat n'est pas encore lu. */
export function writeScheduleList(target: { box: string }, list: string, items: readonly ListItem[]): FamilyCommand | null {
  if (list !== SCHED_LIST_ID) return null;
  const b = boxes.get(target.box);
  const doc = b?.doc;
  if (!b || !doc) return null;
  if (b.stateGeneration === null) throw new Error(WRITE_REFUSAL.noState);
  if (b.stateGeneration !== doc.generation) throw new Error(WRITE_REFUSAL.stale);
  const programs: Record<string, ListValue>[] = [];
  const used: boolean[] = [];
  for (const [index, it] of items.entries()) {
    const on = it[LIST_KEY.enabled], device = it[LIST_KEY.device], order = it[LIST_KEY.order], position = it[LIST_KEY.position];
    const time = it[LIST_KEY.time], days = it[LIST_KEY.days], vary = it[LIST_KEY.vary];
    if (typeof on !== "boolean" || typeof device !== "string" || !isAction(order) || typeof time !== "string" || typeof days !== "number" || typeof vary !== "boolean") return null;
    const isPos = order === SCHED_ACTION.pos;
    if (isPos && typeof position !== "number") return null;
    // hors ordre position, la position ne se saisit pas : celle que le programme inchange avait, sinon aucune
    const pos = isPos && typeof position === "number" ? position : isPos ? undefined : keptPosition(b.kept, used, index, programKey(on, days, time, device, order, vary));
    programs.push({ [FW_FIELD.on]: on, [FW_FIELD.days]: days, [FW_FIELD.time]: time, [FW_FIELD.target]: device, [FW_FIELD.action]: order,
      ...(pos !== undefined ? { [FW_FIELD.position]: pos } : {}), [FW_FIELD.vary]: vary });
  }
  const payload = JSON.stringify({ [FW_FIELD.presence]: doc.presence, [FW_FIELD.jitter]: doc.jitter, [FW_FIELD.programs]: programs,
    [FW_FIELD.generation]: doc.generation });
  return fitsBox(payload) ? { path: SCHED_TOPIC.set, payload } : null;
}
