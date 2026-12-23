// Programmes horaires composes depuis le portail (schedule-list.ts) : la liste que publie le firmware, lue par le
// vrai registre d'OpenCloudApp, modifiee, renvoyee par sendBoxList (le seul chemin de la route du portail vers
// writeList), puis la reponse du boitier : sa liste republiee, ou son refus.
import { test, beforeEach } from "node:test";
import assert from "node:assert/strict";
import { family } from "../src/index.js";
import { DEVICES_MAX } from "../src/kinds.generated.js";
import { SCHED_LIST, SCHED_LIST_ID, LIST_KEY, FW_FIELD, WRITE_REFUSAL, clearScheduleBoxes, noteScheduleDevice, BOX_DEVICES_MAX, noteScheduleState, writeScheduleList, readScheduleList, fitsBox } from "../src/schedule-list.js";
import { SCHED_ACTION, SCHED_LIST_PAYLOAD_MAX, SCHED_MAX, SCHED_POS_MAX, SCHED_TOPIC } from "../src/sched.generated.js";
import { schedOf, readSchedSources, SCHED_SOURCES, type SchedSources } from "../scripts/gen-sched.js";
import { FACT, type ListItem } from "../opencloudapp/server/src/family-contract.js";
import { registerDeviceFamily, clearDeviceFamilies, applyMessage, boxState, sendBoxList, familyById, LIST_SEND } from "../opencloudapp/server/src/device-families.js";
import { fileURLToPath } from "node:url";
import { dirname, join } from "node:path";

const ROOT = "openprofalux";
const BOX = "opf-2d5efba03f";
const here = dirname(fileURLToPath(import.meta.url));
const FW_MAIN = join(here, "../../../firmware/main");

// Textes REELS du firmware (sched_task.c et sched_text.c compiles tels quels sur PC avec les bouchons du banc
// firmware/test/sched-list, le 2026-12-03), apres un POST de trois programmes : ce que le boitier publie sur sched/list
// et sur sched/state. Generation : le tirage du bouchon (2^32 - 2), avancee d'un pas par le POST.
const GENERATION = 4294967295;
const LIST = '{"presence":true,"ecart":20,"programmes":[{"actif":true,"jours":31,"heure":"07:30","cible":"Chambre_Parents","action":"up","position":50,"varier":true,"cible_type":0,"aujourdhui":"07:28","fait":true},{"actif":false,"jours":127,"heure":"21:00","cible":"Salon","action":"pos","position":30,"varier":false,"cible_type":0,"aujourdhui":"21:00","fait":true},{"actif":true,"jours":96,"heure":"22:15","cible":"Tout","action":"down","position":0,"varier":false,"cible_type":1}],"synchro":true,"limites":{"programmes":16,"ecart_min":5,"ecart_max":60,"position_max":100},"maintenant":"jeu. 22:24","prochain":{"programme":1,"dans_jours":1,"jour":"ven.","heure":"07:28"},"generation":4294967295}';
const STATE = '{"presence":true,"ecart":20,"max":16,"programmes":[{"index":1,"actif":true,"libelle":"lun.-ven. 07:30 ouvrir Chambre_Parents"},{"index":2,"actif":false,"libelle":"tous les jours 21:00 position 30 % Salon"},{"index":3,"actif":true,"libelle":"sam., dim. 22:15 fermer Tout"}],"generation":4294967295}';
/** Le meme texte, a une autre generation (le boitier a change entre-temps, ou une publication s'est perdue). */
const atGeneration = (text: string, g: number): string => { const d: Record<string, unknown> = JSON.parse(text); d[FW_FIELD.generation] = g; return JSON.stringify(d); };
// Descriptions des appareils, au format de cover_attrs.c (releves du M5 dans plugin.test.ts)
const ATTRS: readonly [string, string][] = [
  ["Chambre_Parents", '{"type":"volet","positional":true,"name":"Chambre Parents"}'],
  ["Salon", '{"type":"volet","positional":true,"name":"Salon"}'],
  ["Bureau", '{"type":"volet","positional":true,"name":"Bureau"}'],
  ["Portail", '{"type":"portail","positional":false,"name":"Portail"}'],
  ["Tout", '{"type":"volet","positional":false,"name":"Tout","role":"central","members":["Chambre_Parents","Salon"]}'],
];
const ITEMS: readonly ListItem[] = [
  { enabled: true, device: "Chambre_Parents", order: SCHED_ACTION.up, time: "07:30", days: 31, vary: true },
  { enabled: false, device: "Salon", order: SCHED_ACTION.pos, position: 30, time: "21:00", days: 127, vary: false },
  { enabled: true, device: "Tout", order: SCHED_ACTION.down, time: "22:15", days: 96, vary: false },
];

const msg = (path: string, payload: string, retained: boolean) => applyMessage(`${ROOT}/${BOX}/${path}`, payload, retained, 1)!;
const listState = () => boxState(family.id, BOX)?.lists.get(SCHED_LIST_ID);
const optionGroups = (): [string, string, string][] =>
  (listState()?.options[LIST_KEY.device] ?? []).map((o) => [o.group?.fr ?? "", o.value, o.label.fr]);

beforeEach(() => {
  clearDeviceFamilies();
  clearScheduleBoxes();
  registerDeviceFamily(family);
});

test("schema : bornes lues dans le firmware, ordres du firmware, position visible pour l'ordre position seulement", () => {
  assert.equal(SCHED_LIST.max, SCHED_MAX);
  assert.deepEqual(family.boxLists?.map((l) => l.id), [SCHED_LIST_ID]);
  const order = SCHED_LIST.fields.find((f) => f.key === LIST_KEY.order);
  assert.deepEqual(order && "options" in order ? order.options?.map((o) => [o.value, o.label.fr]) : null,
    [["up", "Ouvrir"], ["down", "Fermer"], ["stop", "Stop"], ["pos", "Position"]]);
  const pos = SCHED_LIST.fields.find((f) => f.key === LIST_KEY.position);
  assert.deepEqual(pos && "max" in pos ? [pos.max, pos.visibleWhen] : null, [SCHED_POS_MAX, { field: LIST_KEY.order, equals: [SCHED_ACTION.pos] }]);
});

test("liste reelle du boitier : lue entiere, options groupees Volets, Centrales, sans le portail", () => {
  for (const [id, a] of ATTRS) assert.deepEqual(msg(`cover/${id}/attrs`, a, true).refused, [], id);
  assert.deepEqual(msg(SCHED_TOPIC.list, LIST, true).refused, []);
  assert.deepEqual(listState()?.items, ITEMS);
  assert.deepEqual(optionGroups(), [
    ["Volets", "Bureau", "Bureau"], ["Volets", "Chambre_Parents", "Chambre Parents"], ["Volets", "Salon", "Salon"],
    ["Centrales", "Tout", "Tout"],
  ]);
});

test("liste recue avant les descriptions (portail qui redemarre) : lue quand meme, les noms suivent", () => {
  assert.deepEqual(msg(SCHED_TOPIC.list, LIST, true).refused, []);
  assert.deepEqual(listState()?.items, ITEMS);
  assert.deepEqual(optionGroups().map(([g, v, l]) => [g, v, l]),
    [["Volets", "Chambre_Parents", "Chambre_Parents"], ["Volets", "Salon", "Salon"], ["Centrales", "Tout", "Tout"]]);
  for (const [id, a] of ATTRS) msg(`cover/${id}/attrs`, a, true);
  assert.ok(optionGroups().some(([, v, l]) => v === "Chambre_Parents" && l === "Chambre Parents"));
  // un appareil retire du boitier n'est plus propose
  msg("cover/Bureau/attrs", "", true);
  assert.ok(!optionGroups().some(([, v]) => v === "Bureau"));
});

test("cible qu'un programme garde mais que le boitier refuse ou ne trouve plus : proposee a part, la liste se lit", () => {
  for (const [id, a] of ATTRS) msg(`cover/${id}/attrs`, a, true);
  // le firmware garde un programme dont la cible a change (portail ajoute a la centrale, volet supprime) ;
  // il le dit par cible_type (sched_target_kind_t : 4 centrale avec portail, -1 introuvable)
  const doc: { programmes: Record<string, unknown>[] } = JSON.parse(LIST);
  doc.programmes[2]!.cible_type = 4;
  doc.programmes[0]!.cible = "Ancien";
  doc.programmes[0]!.cible_type = -1;
  assert.deepEqual(msg(SCHED_TOPIC.list, JSON.stringify(doc), true).refused, []);
  const g = optionGroups();
  assert.deepEqual(g.filter(([grp]) => grp === "Non programmables").map(([, v]) => v), ["Tout"]);
  assert.deepEqual(g.filter(([grp]) => grp === "Introuvables").map(([, v]) => v), ["Ancien"]);
  assert.ok(!g.some(([, v]) => v === "Portail"), "un portail sans programme n'est jamais propose");
});

test("liste illisible : rien plutot qu'une liste amputee", () => {
  const base: Record<string, unknown> & { programmes: Record<string, unknown>[] } = JSON.parse(LIST);
  const variant = (f: (d: typeof base) => void): string => { const d = structuredClone(base); f(d); return JSON.stringify(d); };
  const bad = [
    "", "[]", "{}",
    variant((d) => { delete d.presence; }),
    variant((d) => { d.ecart = 61; }),
    variant((d) => { d.programmes[0]!.action = "jump"; }),
    variant((d) => { d.programmes[1]!.position = 101; }),
    variant((d) => { d.programmes[0]!.cible_type = 9; }),
    variant((d) => { d.programmes[0]!.cible = ""; }),
    variant((d) => { d.programmes = Array.from({ length: SCHED_MAX + 1 }, () => ({ ...base.programmes[0] })); }),
    // sans generation, ou pas un entier positif : on ne saurait pas dire si elle est a jour
    variant((d) => { delete d[FW_FIELD.generation]; }),
    variant((d) => { d[FW_FIELD.generation] = -1; }),
    variant((d) => { d[FW_FIELD.generation] = "12"; }),
  ];
  for (const p of bad) assert.deepEqual(readScheduleList(BOX, SCHED_TOPIC.list, p), [], p);
});

test("envoi : la liste modifiee part sur sched/set, non retenue, au format du firmware ; la republication l'enregistre", async () => {
  for (const [id, a] of ATTRS) msg(`cover/${id}/attrs`, a, true);
  msg(SCHED_TOPIC.state, STATE, true);
  msg(SCHED_TOPIC.list, LIST, true);
  const edited: ListItem[] = [...ITEMS.slice(0, 2), { enabled: true, device: "Bureau", order: SCHED_ACTION.stop, time: "12:00", days: 1, vary: false }];
  const sent: [string, string, boolean][] = [];
  const answer = sendBoxList(familyById(family.id)!, BOX, SCHED_LIST_ID, edited, { online: true, timeoutMs: 2000, publish: (t, p, r) => { sent.push([t, p, r]); } });
  await new Promise((r) => setImmediate(r));
  assert.equal(sent.length, 1);
  const [topic, payload, retain] = sent[0]!;
  assert.deepEqual([topic, retain], [`${ROOT}/${BOX}/${SCHED_TOPIC.set}`, false]);
  // presence, ecart et generation : ceux que le boitier a publies (sched/set les exige) ; position seulement pour
  // l'ordre position. Ce texte, passe a sched_set_json (sched_task.c compile sur PC) dans l'etat qui a produit LIST,
  // est accepte (rc 0), mesure le 2026-12-03.
  assert.equal(payload, '{"presence":true,"ecart":20,"programmes":[{"actif":true,"jours":31,"heure":"07:30","cible":"Chambre_Parents","action":"up","position":50,"varier":true},'
    + '{"actif":false,"jours":127,"heure":"21:00","cible":"Salon","action":"pos","position":30,"varier":false},'
    + '{"actif":true,"jours":1,"heure":"12:00","cible":"Bureau","action":"stop","varier":false}],"generation":4294967295}');
  // le boitier republie sa liste (publication du moment, pas un retenu rejoue)
  const doc: { programmes: Record<string, unknown>[] } = JSON.parse(LIST);
  doc.programmes[2] = { actif: true, jours: 1, heure: "12:00", cible: "Bureau", action: "stop", position: 0, varier: false, cible_type: 0 };
  msg(SCHED_TOPIC.list, JSON.stringify(doc), false);
  assert.deepEqual(await answer, { outcome: LIST_SEND.saved });
  assert.deepEqual(listState()?.items, edited);
});

test("refus du boitier : sa raison, publiee sur sched/refused avant la republication, est rendue telle quelle", async () => {
  for (const [id, a] of ATTRS) msg(`cover/${id}/attrs`, a, true);
  msg(SCHED_TOPIC.state, STATE, true);
  msg(SCHED_TOPIC.list, LIST, true);
  const edited: ListItem[] = [{ enabled: true, device: "Tout", order: SCHED_ACTION.pos, position: 40, time: "08:00", days: 31, vary: false }];
  const answer = sendBoxList(familyById(family.id)!, BOX, SCHED_LIST_ID, edited, { online: true, timeoutMs: 2000, publish: () => {} });
  await new Promise((r) => setImmediate(r));
  // shutters.c : la raison d'abord (non retenue), puis sched/list republiee inchangee
  assert.deepEqual(msg(SCHED_TOPIC.refused, "programme 1 : position impossible vers une centrale", false).refused, []);
  msg(SCHED_TOPIC.list, LIST, false);
  assert.deepEqual(await answer, { outcome: LIST_SEND.refused, reason: { fr: "programme 1 : position impossible vers une centrale", en: "programme 1 : position impossible vers une centrale" } });
  assert.deepEqual(listState()?.items, ITEMS, "rien n'a change");
  // un refus retenu ne vaut rien (il resterait sur le broker) : le coeur l'ecarte
  assert.notDeepEqual(msg(SCHED_TOPIC.refused, "vieux refus", true).refused, []);
});


test("generation : une liste perimee (pas celle du dernier sched/state) ne s'ecrit pas, et l'utilisateur sait pourquoi", async () => {
  for (const [id, a] of ATTRS) msg(`cover/${id}/attrs`, a, true);
  // la liste retenue est restee a une generation ancienne : sa publication s'est perdue (memoire epuisee), le boitier
  // a change ses programmes depuis. L'etat, lui, est parti.
  msg(SCHED_TOPIC.list, atGeneration(LIST, GENERATION - 1), true);
  msg(SCHED_TOPIC.state, STATE, true);
  const sent: string[] = [];
  const io = { online: true, timeoutMs: 2000, publish: (_t: string, p: string) => { sent.push(p); } };
  const r = await sendBoxList(familyById(family.id)!, BOX, SCHED_LIST_ID, ITEMS, io);
  assert.equal(r.outcome, LIST_SEND.invalid);
  assert.match("error" in r ? r.error : "", new RegExp(WRITE_REFUSAL.stale.slice(0, 40)));
  assert.deepEqual(sent, [], "rien n'est parti vers le boitier");
  // la bonne liste arrive (nouvel essai du boitier) : l'ecriture repart, avec cette generation
  msg(SCHED_TOPIC.list, LIST, true);
  const ok = writeScheduleList({ box: BOX }, SCHED_LIST_ID, ITEMS);
  assert.equal(ok && JSON.parse(ok.payload)[FW_FIELD.generation], GENERATION);
  // l'etat avance seul (HA a bascule un programme) : la liste gardee redevient perimee jusqu'a la suivante
  msg(SCHED_TOPIC.state, atGeneration(STATE, 0), true);
  assert.throws(() => writeScheduleList({ box: BOX }, SCHED_LIST_ID, ITEMS), { message: WRITE_REFUSAL.stale });
});

test("generation : sans etat lu (ou illisible), on ne sait pas si la liste est a jour, on n'ecrit pas", () => {
  readScheduleList(BOX, SCHED_TOPIC.list, LIST);
  assert.throws(() => writeScheduleList({ box: BOX }, SCHED_LIST_ID, ITEMS), { message: WRITE_REFUSAL.noState });
  noteScheduleState(BOX, SCHED_TOPIC.state, STATE);
  assert.ok(writeScheduleList({ box: BOX }, SCHED_LIST_ID, ITEMS));
  // un etat sans generation (firmware d'avant) fait oublier la precedente
  noteScheduleState(BOX, SCHED_TOPIC.state, '{"presence":true,"ecart":20,"max":16,"programmes":[]}');
  assert.throws(() => writeScheduleList({ box: BOX }, SCHED_LIST_ID, ITEMS), { message: WRITE_REFUSAL.noState });
  // un autre sujet ne touche a rien
  noteScheduleState(BOX, SCHED_TOPIC.state, STATE);
  noteScheduleState(BOX, SCHED_TOPIC.list, atGeneration(STATE, 7));
  assert.ok(writeScheduleList({ box: BOX }, SCHED_LIST_ID, ITEMS));
});

test("position de reserve : un programme inchange la garde (sched_same_program la compare), un modifie la perd", () => {
  noteScheduleState(BOX, SCHED_TOPIC.state, STATE);
  readScheduleList(BOX, SCHED_TOPIC.list, LIST);
  const sent = (items: readonly ListItem[]): Record<string, unknown>[] =>
    JSON.parse(writeScheduleList({ box: BOX }, SCHED_LIST_ID, items)!.payload).programmes;
  // inchange : sa position de reserve (50, mise par l'interface du boitier) repart telle quelle
  assert.equal(sent(ITEMS)[0]!.position, 50);
  // deplace au deuxieme rang (un programme ajoute devant) : reconnu quand meme, comme sched_carry_last
  const added: ListItem = { enabled: true, device: "Salon", order: SCHED_ACTION.down, time: "06:00", days: 31, vary: false };
  assert.deepEqual(sent([added, ...ITEMS]).map((p) => p.position), [undefined, 50, 30, 0]);
  // modifie (autre heure) : plus le meme programme, pas de position inventee
  assert.equal(sent([{ ...ITEMS[0]!, time: "07:45" }])[0]!.position, undefined);
  // deux programmes identiques : la position de reserve d'un publie ne sert qu'une fois
  assert.deepEqual(sent([ITEMS[0]!, ITEMS[0]!]).map((p) => p.position), [50, undefined]);
});

test("ecriture refusee tant que le boitier n'a pas publie sa presence et son ecart", () => {
  assert.equal(writeScheduleList({ box: "opf-inconnu" }, SCHED_LIST_ID, ITEMS), null);
  // boitier dont on connait deja les appareils, mais pas encore la liste
  noteScheduleDevice("opf-sans-liste", "Salon", { name: "Salon", type: "volet", role: null });
  assert.equal(writeScheduleList({ box: "opf-sans-liste" }, SCHED_LIST_ID, ITEMS), null);
  assert.equal(writeScheduleList({ box: BOX }, "autre", ITEMS), null);
});

test("ecriture : jamais plus longue que ce que le boitier recoit sur sched/set (octets, accents compris)", () => {
  noteScheduleState(BOX, SCHED_TOPIC.state, STATE);
  readScheduleList(BOX, SCHED_TOPIC.list, LIST);
  const item = (name: string): ListItem => ({ enabled: true, device: name, order: SCHED_ACTION.up, time: "07:30", days: 31, vary: false });
  const sized = (n: number, name: string): ListItem[] => Array.from({ length: n }, () => item(name));
  // la plus longue liste que le portail laisse passer (SCHED_MAX elements) tient largement
  const ok = writeScheduleList({ box: BOX }, SCHED_LIST_ID, sized(SCHED_MAX, "x".repeat(23)));
  assert.ok(ok && fitsBox(ok.payload));
  // au-dela (writeList ne compte pas sur le portail pour borner) : refusee, et comptee en OCTETS. Le plus grand
  // nombre de programmes aux noms accentues qui passe ; un de plus est refuse alors que ses CARACTERES tiendraient.
  const accented = "é".repeat(20);
  // borne de la recherche : sans limite, on depasserait vite toute liste raisonnable
  const SEARCH_MAX = 200;
  let n = 1;
  while (n < SEARCH_MAX && writeScheduleList({ box: BOX }, SCHED_LIST_ID, sized(n + 1, accented))) n++;
  assert.ok(n < SEARCH_MAX, "une liste demesuree doit etre refusee");
  const last = writeScheduleList({ box: BOX }, SCHED_LIST_ID, sized(n, accented))!.payload;
  const step = last.length - writeScheduleList({ box: BOX }, SCHED_LIST_ID, sized(n - 1, accented))!.payload.length;
  assert.ok(new TextEncoder().encode(last).length <= SCHED_LIST_PAYLOAD_MAX);
  assert.equal(writeScheduleList({ box: BOX }, SCHED_LIST_ID, sized(n + 1, accented)), null);
  assert.ok(last.length + step <= SCHED_LIST_PAYLOAD_MAX, "en caracteres, le refuse aurait tenu : la limite est bien en octets");
});

test("generateur : une definition absente du firmware arrete la construction", () => {
  const real = readSchedSources(FW_MAIN);
  assert.equal(schedOf(real).max, SCHED_MAX);
  const without = (file: (typeof SCHED_SOURCES)[number], re: RegExp): SchedSources => ({ ...real, [file]: real[file].replace(re, "") });
  assert.throws(() => schedOf(without("sched.h", /^#define SCHED_MAX .*$/m)), /SCHED_MAX/);
  assert.throws(() => schedOf(without("sched_text.h", /^#define SCHED_TOPIC_REFUSED .*$/m)), /SCHED_TOPIC_REFUSED/);
  assert.throws(() => schedOf(without("sched_task.c", /\[SCHED_POS\] = "pos"/)), /SCHED_POS/);
  assert.throws(() => schedOf(without("sched.h", /^#define SCHED_JSON_GENERATION .*$/m)), /SCHED_JSON_GENERATION/);
  assert.throws(() => schedOf(without("cover_attrs.c", /\[TYPE_VOLET\]\s*= "volet",/)), /TYPE_VOLET/);
});

test("faits : la liste et le refus portent l'identifiant declare", () => {
  const f = readScheduleList(BOX, SCHED_TOPIC.list, LIST)!;
  assert.deepEqual(f.map((x) => [x.fact, x.fact === FACT.list && x.list]), [[FACT.list, SCHED_LIST_ID]]);
});

test("un boitier qui annonce trop d'appareils : le portail et le plugin s'arretent au double du firmware", () => {
  clearDeviceFamilies(); clearScheduleBoxes();
  registerDeviceFamily(family);
  const f = familyById(family.id)!;
  assert.equal(f.devicesMax, BOX_DEVICES_MAX);
  assert.ok(BOX_DEVICES_MAX > DEVICES_MAX, "une marge pour les appareils disparus que le broker retient encore");
  const attrs = (i: number): string => JSON.stringify({ type: "volet", positional: true, name: `V${i}` });
  for (let i = 0; i < 4 * DEVICES_MAX; i++) applyMessage(`${ROOT}/${BOX}/cover/V${i}/attrs`, attrs(i), true, 0);
  assert.equal(boxState(family.id, BOX)!.devices.size, BOX_DEVICES_MAX);
  const fact = noteScheduleDevice(BOX, "inconnu", null);
  assert.equal(fact.fact === FACT.list ? fact.options?.[LIST_KEY.device]?.length : -1, BOX_DEVICES_MAX);
});
