// Fausses donnees (mode mock) : les memes champs que /api/status du firmware (shutters_status_json), avec des
// noms generiques. Les ordres sont simules : un volet met quelques secondes a monter ou a descendre, une
// centrale entraine ses volets, une zone ses suiveurs. Position en % de FERMETURE, comme le firmware (0 =
// ouvert, 100 = ferme). Les captures, l'enrolement et le calage reussissent apres un court delai, comme si on
// appuyait bien sur la telecommande.
import profilesTable from '../../../firmware/main/web/profiles.json';   // la vraie table, source unique
import {
  ALL_DAYS_MASK, BAND, BRAND, COMMAND, DEVICE_TYPE, FLAG, PROTOCOL, SCHED_ACTION, SCHED_LIMITS, TARGET_KIND, TRISTATE,
  TX_FIELD, type Command, type TargetKind,
} from '../domain';
import { isIntIn, targetKindOf } from '../schedules';
/* Les profils des fausses fiches (identifiants du catalogue). */
const MOCK_PROFILE = { copy: 'profalux-copy', enrol: 'profalux-enrol', replay: 'came-replay' } as const;
import type realApi from './real';
import type { CaptureRequest, CaptureResult } from './real';
import type { Catalog, Profile } from './catalog.generated';
import { TEST_STATUS } from '../lib/user-profile';
import type {
  Device, LearnedCommand, OkReply, PfxModel, PfxState, RadioSummary, RfFrame, SchedNext, SchedProgram, SchedStatus, SchedUpdate,
  Session, ShutterOrder, Status,
} from './types';

const WRONG_PASSWORD = 'faux';   // le seul mot de passe refuse en mode mock (essai de l'ecran de connexion)
const wait = (ms: number): Promise<void> => new Promise(resolve => setTimeout(resolve, ms));
const startedAt = Date.now();

/* Reglages d'emission d'une fiche : 0 = heriter du profil (tri-etat 0 / 1 non / 2 oui pour tx_rpt, tx_rmt). */
const TX_INHERIT = { freq_khz: 0, te_us: 0, tx_rpt: 0, tx_rmt: 0, frame_bits: 0 };
const BUTTON_CODE: Partial<Record<Command, number>> = { [COMMAND.up]: 2, [COMMAND.stop]: 4, [COMMAND.down]: 8 };
const threeCommands = (s: string): Device['cmd'] => ({ up: { b: 2, s }, stop: { b: 4, s }, down: { b: 8, s } });

const devices: Device[] = [
  { id: 'Général', central: true, members: 'Salon,Cuisine,Chambre,Bureau', order: 0, serials: ['0x0A1B2E0'], cmd: {} },
  { id: 'Salon', type: DEVICE_TYPE.shutter, profile: MOCK_PROFILE.copy, marque: 'Profalux', ...TX_INHERIT, position: 0, order: 1, orientation: 180, serials: ['0x0A1B2C3'], cmd: threeCommands('0x0A1B2C3'), travel_up_ms: 21000, travel_down_ms: 19500 },
  { id: 'Cuisine', type: DEVICE_TYPE.shutter, profile: MOCK_PROFILE.copy, marque: 'Profalux', ...TX_INHERIT, position: 65, order: 2, orientation: 90, serials: ['0x0A1B2D7'], cmd: threeCommands('0x0A1B2D7'), travel_up_ms: 18000, travel_down_ms: 17000 },
  { id: 'Chambre', type: DEVICE_TYPE.shutter, profile: MOCK_PROFILE.enrol, marque: 'Profalux', ...TX_INHERIT, te_us: 400, tx_rpt: 2, position: 100, order: 3, orientation: -1, virt: true, proto: 'profalux', virt_serial: '0x0670012', serials: ['0x0B44A10'], cmd: {}, travel_up_ms: 20000, travel_down_ms: 19000 },
  { id: 'Bureau', type: DEVICE_TYPE.shutter, profile: MOCK_PROFILE.copy, marque: 'Profalux', ...TX_INHERIT, freq_khz: 868330, position: 40, order: 4, orientation: -1, serials: ['0x0B44A21'], cmd: { up: { b: 2, s: '0x0B44A21' }, down: { b: 8, s: '0x0B44A21' } }, travel_up_ms: 16000, travel_down_ms: 15000 },
  { id: 'Étage', type: DEVICE_TYPE.shutter, profile: MOCK_PROFILE.copy, zone: true, members: 'Chambre,Bureau', order: 5, serials: ['0x0B44A30'], cmd: {} },
  { id: 'Portail entrée', type: DEVICE_TYPE.gate, profile: MOCK_PROFILE.replay, marque: 'CAME', ...TX_INHERIT, freq_khz: 433920, rejeu: true, rejeu_cmds: { up: true }, order: 6, serials: [], cmd: {} },
];
const remotes: Record<string, string> = {
  '0x0A1B2E0': 'Télécommande générale', '0x0A1B2C3': 'Salon', '0x0A1B2D7': 'Cuisine', '0x0B44A10': 'Chambre', '0x0B44A21': 'Bureau',
  '0x0B44A30': 'Murale étage', '0x0D12E77': '',
};
let ignoredRemotes = ['0x0C99F01'];
const remoteBattery = { '0x0A1B2C3': { low: false }, '0x0A1B2D7': { low: true }, '0x0B44A21': { low: false }, '0x0A1B2E0': { low: false } };
const rfFrames: RfFrame[] = [
  { serial: '0x0A1B2C3', rssi: -58, button: '2' }, { serial: '0x0A1B2D7', rssi: -81, button: '8' },
  { serial: '0x0B44A21', rssi: -66, button: '4' }, { serial: '0x0A1B2E0', rssi: -63, button: '2' }, { serial: '0x0D12E77', rssi: -92, button: '2' },
];
const radios: RadioSummary[] = [
  { idx: 0, band: BAND.mhz868, chip: 'CC1101', freq_khz: 868425, ok: true },
  { idx: 1, band: BAND.mhz433, chip: 'CC1101', freq_khz: 433920, ok: true },
];

/* Mouvements en cours : position de depart et d'arrivee (% de fermeture, 100 = ferme), debut, duree. */
interface Movement { from: number; to: number; start: number; duration: number }
const movements: Record<string, Movement> = {};
/* Deja connecte ; avec ?connexion dans l'adresse, l'ecran de connexion s'affiche (essais). */
const session: Session = { protected: true, authed: !new URLSearchParams(location.search).has('connexion') };
interface PfxIdentity { serial: string; idx: number; counter: number; remote: string; model: number; marque?: string }
let pfx: PfxIdentity | null = null;                // identite virtuelle en cours d'enrolement
/* Reglages d'emission de la session d'enrolement, comme le firmware : poses a la capture et a l'apprentissage,
   remis a zero quand l'identite est deselectionnee ou enregistree. */
let pfxTx: NonNullable<PfxState['tx']> = {};
let pfxBrand = '';
function readSessionTx(body: Record<string, unknown>): void {
  const tristate = (v: unknown): number => (typeof v === 'boolean' ? (v ? TRISTATE.yes : TRISTATE.no) : TRISTATE.inherit);
  pfxTx = {
    [TX_FIELD.frequency]: Number(body.freq_khz) || 0, [TX_FIELD.te]: Number(body.te_us) || 0,
    [TX_FIELD.repeat]: tristate(body.tx_repeat_bit), [TX_FIELD.rmt]: tristate(body.tx_rmt),
  };
  pfxBrand = typeof body.marque === 'string' ? body.marque : '';
}
function clearSessionTx(): void { pfxTx = {}; pfxBrand = ''; }
let nextIdentity = 0x0670013;

const find = (id: string): Device | undefined => devices.find(x => x.id === id);
const mustFind = (id: string): Device => { const d = find(id); if (!d) throw 404; return d; };
const hex7 = (n: number): string => `0x${n.toString(16).toUpperCase().padStart(7, '0')}`;

function advance(): void {
  const now = Date.now();
  for (const [id, m] of Object.entries(movements)) {
    const d = find(id);
    if (!d) { delete movements[id]; continue; }
    const f = Math.min(1, (now - m.start) / m.duration);
    d.position = Math.round(m.from + (m.to - m.from) * f);
    if (f >= 1) delete movements[id];
  }
}

function start(d: Device, cmd: Command, value?: number): void {
  if (d.position == null) return;
  if (cmd === COMMAND.stop) { advance(); delete movements[d.id]; return; }
  let to: number;
  if (cmd === COMMAND.up) to = 0;
  else if (cmd === COMMAND.down) to = 100;
  else if (cmd === COMMAND.position) to = Math.max(0, Math.min(100, value ?? 0));
  else return;
  advance();
  const travel = to < d.position ? (d.travel_up_ms || 18000) : (d.travel_down_ms || 17000);
  const duration = Math.max(400, travel * Math.abs(to - d.position) / 100 / 3);   // accelere x3 pour le mode mock
  movements[d.id] = { from: d.position, to, start: Date.now(), duration };
}

/* Un nom d'appareil sert de cle (centrales, zones, Home Assistant) : on le remplace partout. */
function replaceMember(previous: string, next: string): void {
  for (const d of devices) {
    if (!d.members) continue;
    d.members = d.members.split(',').map(x => (x === previous ? next : x)).filter(Boolean).join(',');
  }
}

function newDevice(fields: Partial<Device> & { id: string }): Device {
  const d: Device = { type: DEVICE_TYPE.shutter, ...TX_INHERIT, position: 100, order: -1, orientation: -1, serials: [], cmd: {}, travel_up_ms: 0, travel_down_ms: 0, ...fields };
  devices.push(d);
  return d;
}

const copy = <T>(o: T): T => JSON.parse(JSON.stringify(o));
const ok = (): OkReply => ({ ok: 1 });
const okWith = <T extends object>(extra: T): OkReply & T => ({ ok: 1, ...extra });
/* La table est verifiee contre le contrat : un champ de profiles.json qui s'en ecarte casse la verification. */
/* La meme frontiere que la vraie route (real.ts, json<Catalog>) : le texte du catalogue, que le generateur a valide
   contre son schema (scripts/gen-catalog.ts). Importe tel quel, le JSON n'aurait que des chaines, pas ses enumerations. */
const PROFILES: Catalog = JSON.parse(JSON.stringify(profilesTable));
/* Un profil de l'utilisateur deja enregistre, pour que l'ecran des profils montre les deux sortes. */
let userProfiles: Profile[] = [{ id: 'franciaflex-enrol', inherits: 'profalux-enrol', name: 'Nouvelle télécommande Franciaflex', brand: 'Franciaflex', radio: { freq_khz: 868330 }, test: { status: TEST_STATUS.untested } }];
/* Les modeles reconnus, comme le firmware les lit dans le catalogue (catalog.c) : dans l'ordre des profils. */
const pfxModels = (): PfxModel[] => PROFILES.profiles.flatMap(p => (p.models ?? []).map(name => ({ name, profile: p.id })));

/* Programmations : trois exemples. Les fausses donnees sont un mardi a 09:00 (bit 1 des jours). */
const schedules: SchedUpdate = {
  presence: false, ecart: SCHED_LIMITS.jitterDefault, generation: 1,
  programmes: [
    { actif: true, jours: 31, heure: '07:30', cible: 'Général', action: SCHED_ACTION.up, position: 0, varier: false },
    { actif: true, jours: 127, heure: '19:30', cible: 'Salon', action: SCHED_ACTION.position, position: 70, varier: true },
    { actif: false, jours: 96, heure: '09:30', cible: 'Bureau', action: SCHED_ACTION.up, position: 0, varier: false },
  ],
};
const MOCK_DAY = { bit: 1 << 1, name: 'mar.', nextName: 'mer.', now: '09:00' } as const;
/* Nature d'une cible : la regle de l'onglet (schedules.ts), comme sched_target_kind. */
const targetKind = (id: string): TargetKind => targetKindOf(find, id);
/* Les refus de sched.c (sched_check) et de sched_task.c (parse), mot pour mot, dans le meme ordre. */
function scheduleRefusal(body: SchedUpdate): string | null {
  if (!isIntIn(body.ecart, SCHED_LIMITS.jitterMin, SCHED_LIMITS.jitterMax)) {
    return `écart de présence absent ou hors de ${SCHED_LIMITS.jitterMin} à ${SCHED_LIMITS.jitterMax} min`;
  }
  if (body.programmes.length > SCHED_LIMITS.programs) return `${SCHED_LIMITS.programs} programmes au plus`;
  for (const [i, p] of body.programmes.entries()) {
    const prefix = `programme ${i + 1} : `;
    const isPosition = p.action === SCHED_ACTION.position;
    if (!isIntIn(p.jours, 0, ALL_DAYS_MASK)) return `${prefix}jours invalides`;
    if (!/^([01]\d|2[0-3]):[0-5]\d$/.test(p.heure)) return `${prefix}heure invalide`;
    if (isPosition && !isIntIn(p.position, 0, SCHED_LIMITS.positionMax)) return `${prefix}position absente ou hors de 0 à ${SCHED_LIMITS.positionMax} %`;
    if (!(p.jours & ALL_DAYS_MASK)) return `${prefix}aucun jour coché`;
    if (!p.cible) return `${prefix}aucune cible`;
    const kind = targetKind(p.cible);
    if (kind === TARGET_KIND.none) return `${prefix}cible introuvable (volet renommé ou supprimé ?)`;
    if (kind === TARGET_KIND.notShutter) return `${prefix}un portail ne se programme pas (volets, centrales et zones seulement)`;
    if (kind === TARGET_KIND.centralMixed) return `${prefix}cette centrale contient un portail : elle ne se programme pas`;
    if (kind === TARGET_KIND.zoneMixed) return `${prefix}cette zone fait suivre un portail : elle ne se programme pas`;
    if (isPosition && kind === TARGET_KIND.central) return `${prefix}position impossible vers une centrale`;
    if (isPosition && kind === TARGET_KIND.zone) return `${prefix}position impossible vers une zone`;
  }
  return null;
}
/* Comme sched_status_json : l'heure du jour des programmes coches aujourd'hui, et le prochain declenchement. */
function scheduleStatus(): SchedStatus {
  const programs = schedules.programmes.map((p: SchedProgram) => ({
    ...copy(p), cible_type: targetKind(p.cible),
    ...(p.jours & MOCK_DAY.bit ? { aujourdhui: p.heure, fait: p.heure < MOCK_DAY.now } : {}),
  }));
  const active = programs.map((p, i) => ({ p, i })).filter(x => x.p.actif);
  const today = active.filter(x => x.p.jours & MOCK_DAY.bit && x.p.heure > MOCK_DAY.now)
    .sort((a, b) => (a.p.heure < b.p.heure ? -1 : 1))[0];
  const first = active[0];
  const next: SchedNext | undefined = today ? { programme: today.i + 1, dans_jours: 0, jour: MOCK_DAY.name, heure: today.p.heure }
    : first ? { programme: first.i + 1, dans_jours: 1, jour: MOCK_DAY.nextName, heure: first.p.heure } : undefined;
  return {
    presence: schedules.presence, ecart: schedules.ecart, programmes: programs, synchro: true, maintenant: `${MOCK_DAY.name} ${MOCK_DAY.now}`,
    generation: schedules.generation,
    limites: { programmes: SCHED_LIMITS.programs, ecart_min: SCHED_LIMITS.jitterMin, ecart_max: SCHED_LIMITS.jitterMax, position_max: SCHED_LIMITS.positionMax },
    ...(next ? { prochain: next } : {}),
  };
}

export default {
  async session() { return { ...session }; },
  async login(pass: string) {
    await wait(500);
    if (!pass || pass === WRONG_PASSWORD) return false;   // mode mock : tout mot de passe sauf « faux »
    session.authed = true;
    return true;
  },
  async logout(): Promise<unknown> { session.authed = false; return null; },
  async profiles(): Promise<Catalog> { return copy(PROFILES); },
  /* Profils de l'utilisateur : la maquette refuse comme le boitier ce que l'ecran doit savoir montrer (base absente,
     identifiant pris, profil utilise) ; les autres controles du boitier (champs, bande) ne sont pas imites. */
  async userProfiles(): Promise<Profile[]> { return copy(userProfiles); },
  async saveUserProfile(profile: Profile): Promise<OkReply> {
    await wait(300);
    const known = [...PROFILES.profiles, ...userProfiles].some(p => p.id === profile.inherits);
    if (!known) return { ok: 0, err: `catalogue : base absente ou declaree apres (${profile.id})` };
    if (PROFILES.profiles.some(p => p.id === profile.id)) return { ok: 0, err: `catalogue : identifiant deja pris (${profile.id})` };
    const saved: Profile = { ...copy(profile), test: profile.test ?? { status: 'untested' } };
    const at = userProfiles.findIndex(p => p.id === profile.id);
    if (at >= 0) userProfiles[at] = saved; else userProfiles.push(saved);
    return { ok: 1 };
  },
  async deleteUserProfile(id: string): Promise<OkReply> {
    await wait(300);
    const users = devices.filter(d => d.profile === id).length;
    if (users) return { ok: 0, err: `utilise par ${users} appareil(s)` };
    const child = userProfiles.find(p => p.inherits === id);
    if (child) return { ok: 0, err: `le profil ${child.id} en derive` };
    userProfiles = userProfiles.filter(p => p.id !== id);
    return { ok: 1 };
  },
  async status(): Promise<Status> {
    advance();
    return copy({
      uptime: Math.round((Date.now() - startedAt) / 1000) + 86400 * 3 + 7260,
      listening: true,
      volets: devices, remotes, remote_battery: remoteBattery, rf: rfFrames, remotes_ignored: ignoredRemotes,
      remotes_max: 16,
      wifi: { connected: true, ssid: 'MaBox', rssi: -54, ip: '192.168.1.50', fallback: false },
      mqtt: true,
    });
  },
  async sendShutter({ id, cmd, value }: ShutterOrder) {
    await wait(900);   // la radio emet ~1 s, comme le firmware
    const d = mustFind(id);
    const members = (d.members || '').split(',').map(find);
    const targets = d.central || d.zone ? [d.zone ? d : undefined, ...members] : [d];
    targets.forEach(t => { if (t) start(t, cmd, value); });
    return ok();
  },
  async saveDisplayOrder(ids: string[]) {
    devices.forEach(d => { d.order = ids.indexOf(d.id); });
    return ok();
  },

  /* ── Appareils ── */
  /* ── Programmations ── */
  async schedules(): Promise<SchedStatus> { await wait(150); return scheduleStatus(); },
  async saveSchedules(body: SchedUpdate) {
    await wait(300);
    const refusal = scheduleRefusal(body);
    if (refusal) return Promise.reject(refusal);
    /* sched_task.c : la generation se compare sous le verrou, apres le controle de la liste */
    if (body.generation !== schedules.generation) {
      return Promise.reject('liste périmée : les horaires ont changé sur le boîtier depuis sa lecture, rien n\'a changé');
    }
    Object.assign(schedules, copy(body), { generation: schedules.generation + 1 });
    return ok();
  },

  async radios() { return copy(radios); },
  /* Detection : la radio 868 entend la telecommande, la 433 rien. */
  async listen(radio: number) {
    await wait(2200);
    const r = radios.find(x => x.idx === radio);
    return r && r.band === BAND.mhz868 ? { n: 4, band: BAND.mhz868, rssi: -61 } : { n: 0 };
  },
  /* Capture d'une commande (clone KeeLoq ou rejeu brut). Cree l'appareil au premier appui. */
  async capture({ id, action, key, replay, type, brand, profile, remoteName }: CaptureRequest): Promise<CaptureResult> {
    await wait(2300);
    const serial = '0x0E5A3B9';
    const d = find(id) ?? (replay
      ? newDevice({ id, type, profile, marque: brand, rejeu: true, rejeu_cmds: {}, position: undefined })
      : newDevice({ id, type, marque: brand, serials: [serial] }));
    if (replay) { d.rejeu_cmds = { ...d.rejeu_cmds, [key]: true }; return { n: 412 }; }
    const learned: LearnedCommand = { b: BUTTON_CODE[action] ?? 0, s: serial };
    d.cmd[action] = learned;
    if (remoteName) remotes[serial] = remoteName;
    else if (!(serial in remotes)) remotes[serial] = '';
    return { serial, button: String(BUTTON_CODE[action] ?? 0), rssi: -57 };
  },
  async moveCapture({ id, from, to }: { id: string; from: Command; to: Command }) {
    const d = mustFind(id);
    const [a, b] = [d.cmd[from], d.cmd[to]];
    if (b) d.cmd[from] = b; else delete d.cmd[from];
    if (a) d.cmd[to] = a; else delete d.cmd[to];
    return ok();
  },
  /* « Caler sur ma telecommande » : balayage autour de la porteuse, renvoie le centre trouve. */
  async tuneToRemote(radio: number) {
    await wait(2600);
    const from_khz = radio === 1 ? 433920 : 868425;
    return { state: 2, status: 0, from_khz, center_khz: radio === 1 ? 433905 : 868338, peak_dbm: -47, floor_dbm: -103 };
  },
  async saveTxParams({ id, ...values }: Record<string, unknown>) {
    if (typeof id === 'string') Object.assign(mustFind(id), values);
    return ok();
  },
  async rename(id: string, name: string) {
    await wait(300);
    if (find(name)) throw 'exists';
    mustFind(id).id = name;
    replaceMember(id, name);
    return ok();
  },
  async setType(id: string, type: string) { mustFind(id).type = type; return ok(); },
  async deleteDevice(id: string) {
    await wait(300);
    devices.splice(devices.indexOf(mustFind(id)), 1);
    replaceMember(id, '');
    return ok();
  },
  async setOrientation(id: string, value: number) { mustFind(id).orientation = value; return ok(); },
  async setFollowers(id: string, members: string[]) {
    const d = mustFind(id);
    if (members.length) { d.zone = true; d.members = members.join(','); }
    else { delete d.zone; delete d.members; }
    return ok();
  },

  /* Telecommande virtuelle (enrolement) */
  async pfxState(): Promise<PfxState> { return { models: pfxModels(), active: pfx ? FLAG.on : FLAG.off, learn_ok: pfx ? FLAG.on : FLAG.off, ...(pfx || {}), marque: pfxBrand, tx: pfxTx }; },
  async pfxCapture(body: Record<string, unknown>) {
    const { model, marque } = body;
    readSessionTx(body);
    await wait(2500);
    pfx = { serial: hex7(nextIdentity++), idx: 12, counter: 1, remote: '0x0E5A3B9', model: Number(model) || 0, marque: typeof marque === 'string' ? marque : undefined };
    return { done: true, rc: 0, new: true, serial: pfx.serial, remote: pfx.remote };
  },
  async pfxRenew() {
    if (!pfx) return { ok: 0 };
    pfx.serial = hex7(nextIdentity++); pfx.idx += 1;
    return okWith({ serial: pfx.serial });
  },
  async pfxLearn(body: Record<string, unknown>) { readSessionTx(body); await wait(4500); if (pfx) pfx.counter += 6; return ok(); },
  async pfxCommand() { await wait(900); if (pfx) pfx.counter += 1; return ok(); },
  async pfxSave(id: string) {
    await wait(300);
    if (find(id)) throw 'exists';
    newDevice({ id, virt: true, proto: PROTOCOL.profalux, virt_serial: pfx?.serial, marque: pfx?.marque || BRAND.profalux });
    pfx = null; clearSessionTx();
    return ok();
  },
  async pfxForget() { pfx = null; clearSessionTx(); return ok(); },

  /* Somfy RTS */
  async somfyCreate({ id, address }: { id: string; address: string }) {
    await wait(400);
    if (find(id)) throw 'exists';
    newDevice({ id, virt: true, proto: PROTOCOL.somfy, marque: BRAND.somfy, virt_serial: address, freq_khz: 433420, frame_bits: 56 });
    return ok();
  },

  /* Centrale, calibration */
  async saveCentral({ id, members }: { id: string; members: string[] }) {
    await wait(300);
    const d = find(id);
    if (d && !d.central) throw 'exists';
    if (d) d.members = members.join(',');
    else newDevice({ id, central: true, members: members.join(','), position: undefined });
    return ok();
  },
  async calibrate({ id, travel_up_ms, travel_down_ms }: { id: string; travel_up_ms: number; travel_down_ms: number }) {
    Object.assign(mustFind(id), { travel_up_ms, travel_down_ms });
    return ok();
  },

  /* Telecommandes captees */
  async remoteRename(serial: string, name: string) { remotes[serial] = name; return ok(); },
  async remoteDelete(serial: string) { delete remotes[serial]; return ok(); },
  async remoteIgnore(serial: string) {
    delete remotes[serial];
    if (!ignoredRemotes.includes(serial)) ignoredRemotes.push(serial);
    return ok();
  },
  async remoteUnignore(serial: string) { ignoredRemotes = ignoredRemotes.filter(s => s !== serial); return ok(); },
  /* Creer un volet depuis les dernieres trames d'une telecommande dans le journal RF : ici, montee et
     descente sont dans le journal, pas stop. */
  async deviceFromRemote(serial: string, name: string) {
    await wait(400);
    if (find(name)) throw 'exists';
    newDevice({ id: name, marque: BRAND.profalux, serials: [serial], cmd: { up: { b: 2, s: serial }, down: { b: 8, s: serial } } });
    return { learned: 'up,down' };
  },
  /* Associer une telecommande captee a un volet enrole : memes trames du journal, rangees pour le suivi. */
  async attachRemote(serial: string, id: string) {
    await wait(400);
    const d = find(id);
    if (!d || !d.virt) throw 'refus';
    if (!d.serials.includes(serial)) d.serials.push(serial);
    return { learned: 'up,down' };
  },
} satisfies typeof realApi;
