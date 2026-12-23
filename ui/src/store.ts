// L'etat partage de l'interface : la session, le statut du boitier (relu toutes les 3 s, comme aujourd'hui),
// la table des profils et les messages. Les ecrans lisent ici et agissent par la couche api.
import { computed, reactive } from 'vue';
import api from './api/index';
import { whenUnauthorized } from '#isno-ui/lib/http';
import { toast } from '#isno-ui/toast';
import type { Device, OtaStatus, Profiles, RadioDetail, RadioSummary, ShutterOrder, Status, TypeEntry } from './api/types';
import { COMMAND, DEVICE_TYPE, FAILURE, HTTP_UNAUTHORIZED, isFlagOn, type Command } from './domain';
import { updateAvailable } from './versions';
import { localizedProfiles } from './i18n/profiles';
import { firmwareText, i18n, t } from './i18n/index';

const STATUS_PERIOD_MS = 3000;          // comme app.js
const STATUS_TIMEOUT_MS = 4000;         // au-dela, la requete est abandonnee
const PROFILES_TIMEOUT_MS = 4000;       // de meme pour profiles.json
const OFFLINE_AFTER_FAILURES = 2;       // bandeau « injoignable » apres deux echecs de suite
const OFFLINE_RETRY_MS = 1000;          // boitier injoignable : l'essai suivant part 1 s apres l'echec du precedent
const UPDATE_CHECK_PERIOD_MS = 30 * 60 * 1000; // relecture de la verification GitHub du boitier

interface AppState {
  ready: boolean;                       // la session est connue (sinon on n'affiche rien)
  status: Status | null;                // /api/status
  statusOkAt: number | null;            // heure du dernier statut recu
  profiles: Profiles | null;            // profiles.json (route protegee : lu apres la connexion)
  isProtected: boolean;                 // /api/session : interface protegee par mot de passe
  loggedIn: boolean;
  offline: boolean;                     // le boitier ne repond plus
  failedTries: number;                  // relectures echouees de suite : le bandeau les compte, pour montrer qu'on cherche
  missingRadios: RadioDetail[];         // radios declarees par la carte qui ne repondent pas (module absent ou mal cable)
  hasMikrobus: boolean;                 // la carte a un mikroBUS : Systeme > Carte Click
  radioBusy: boolean;                   // une emission ou une capture est en cours : la radio est une ressource unique
  sending: { id: string; cmd: Command } | null;   // commande en cours, pour l'animer
  updateAvailable: boolean;             // une version plus recente attend sur GitHub : pastille sur l'onglet OTA
}

export const state = reactive<AppState>({
  ready: false, status: null, statusOkAt: null, profiles: null, isProtected: false, loggedIn: false, offline: false, failedTries: 0,
  missingRadios: [], hasMikrobus: false,
  radioBusy: false, sending: null, updateAvailable: false,
});

/* profiles.json tel que l'interface le montre : ses textes dans la langue choisie. Les ecrans lisent toujours celui-ci,
   jamais state.profiles, pour que deux lectures rendent les memes objets. */
export const profilesDoc = computed<Profiles | null>(() => state.profiles && localizedProfiles(state.profiles, i18n.lang));

let refreshing = false, launched = false;
let loadingProfiles: Promise<void> | null = null;

/* Le message bref en bas de l'ecran (OpToast) : celui d'isno-ui, que les ecrans prennent ici avec le reste. */
export { toast };

/* Un 401 : la session a expire ou le mot de passe a change. La connexion ne s'affiche que si le boitier est
   vraiment protege (un 401 residuel apres un retrait de protection ne doit pas bloquer l'interface). */
whenUnauthorized(async () => {
  const s = await api.session().catch(() => null);
  if (s && !s.protected) { state.isProtected = false; return; }
  state.isProtected = true;
  state.loggedIn = false;
});

/* profiles.json : lu au lancement, puis relu a chaque relecture du statut tant qu'il manque (coupure au
   demarrage) : sans lui, Ajouter un appareil et les reglages d'emission n'ont rien a montrer. L'ancienne
   interface le redemandait de meme a chaque ecran qui en avait besoin. La requete est bornee comme celle du
   statut : un fichier qui ne vient pas ne retient ni le lancement ni les relectures, et se redemande ensuite. */
function loadProfiles(): Promise<void> {
  if (state.profiles) return Promise.resolve();
  if (!loadingProfiles) {
    const controller = new AbortController(), timer = setTimeout(() => controller.abort(), PROFILES_TIMEOUT_MS);
    loadingProfiles = api.profiles(controller.signal).then(p => { state.profiles = p; }, () => {})
      .finally(() => { clearTimeout(timer); loadingProfiles = null; });
  }
  return loadingProfiles;
}

export async function refresh(): Promise<void> {
  if (refreshing || !state.loggedIn) return;
  refreshing = true;
  const controller = new AbortController(), timer = setTimeout(() => controller.abort(), STATUS_TIMEOUT_MS);
  try {
    const s = await api.status(controller.signal);
    if (state.status && s.uptime < state.status.uptime) toast(t('Le boîtier a redémarré'));
    state.status = s;
    state.statusOkAt = Date.now();
    state.failedTries = 0;
    state.offline = false;
    if (!state.profiles) loadProfiles();
    checkRadios();
    checkMikrobus();
  } catch (e) {
    if (e !== HTTP_UNAUTHORIZED && ++state.failedTries >= OFFLINE_AFTER_FAILURES) state.offline = true;
  } finally {
    clearTimeout(timer);
    refreshing = false;
    /* Un boitier debranche ne repond pas du tout : chaque essai dure jusqu'a STATUS_TIMEOUT_MS, plus long que
       STATUS_PERIOD_MS, et la relecture periodique tombait pendant l'essai, donc un tour sur deux etait saute. */
    if (state.offline && !document.hidden) setTimeout(refresh, OFFLINE_RETRY_MS);
  }
}

/* Les radios que la carte declare et qui ne repondent pas : un module mal cable ne se voyait que dans
   Systeme > Radio, et l'on cherchait la panne du cote de la telecommande. Le cablage ne change pas en marche :
   lu au lancement, puis relu tant que la lecture echoue (meme rattrapage que profiles.json). */
let radiosChecked = false, checkingRadios = false;
async function checkRadios(): Promise<void> {
  if (radiosChecked || checkingRadios) return;
  checkingRadios = true;
  try {
    const reply = await api.radioDetails();
    state.missingRadios = (reply.radios ?? []).filter(r => !r.present);
    radiosChecked = true;
  } catch { /* relu a la prochaine relecture du statut */ }
  finally { checkingRadios = false; }
}

/* La carte a-t-elle un mikroBUS ? Comme les radios : lu une fois, repris tant que la lecture echoue. */
let mikrobusChecked = false, checkingMikrobus = false;
async function checkMikrobus(): Promise<void> {
  if (mikrobusChecked || checkingMikrobus) return;
  checkingMikrobus = true;
  try {
    state.hasMikrobus = isFlagOn((await api.config()).display_available, false);
    mikrobusChecked = true;
  } catch { /* relu a la prochaine relecture du statut */ }
  finally { checkingMikrobus = false; }
}

export async function checkUpdate(): Promise<OtaStatus | null> {
  const st = await api.otaStatus().catch(() => null);
  if (st) state.updateAvailable = updateAvailable(st);
  return st;
}

/* L'application une fois la session ouverte : profils, statut, rafraichissements. Une seule fois. Les profils
   d'abord, pour que la grille montre d'emblee le bon type de chaque appareil ; leur attente est bornee. */
async function launch(): Promise<void> {
  state.loggedIn = true;
  await loadProfiles();
  await refresh();
  if (launched) return;
  launched = true;
  setInterval(() => { if (!document.hidden) refresh(); }, STATUS_PERIOD_MS);
  checkUpdate();
  setInterval(() => { if (!document.hidden) checkUpdate(); }, UPDATE_CHECK_PERIOD_MS);
  document.addEventListener('visibilitychange', () => { if (!document.hidden) refresh(); });
}

/* Au chargement : l'etat de la session AVANT tout, pour ne pas declencher une volee de 401. */
export async function start(): Promise<void> {
  const s = await api.session().catch(() => null);   // firmware plus ancien : route absente, interface ouverte
  state.isProtected = !!(s && s.protected);
  state.ready = true;
  if (!s || s.authed || !s.protected) await launch();
}

export async function login(pass: string): Promise<boolean> {
  const ok = await api.login(pass);
  if (ok) await launch();
  return ok;
}

export async function logout(): Promise<void> {
  await api.logout().catch(() => {});
  location.reload();
}

/* Le mot de passe vient de changer : le firmware a ferme toutes les sessions, la notre comprise. */
export function sessionClosed(): void {
  if (history.replaceState) history.replaceState(null, '', location.pathname);
  state.isProtected = true;
  state.loggedIn = false;
}
export function protectionRemoved(): void {
  state.isProtected = false;
  launch();
}

/* Une commande a la fois : pendant qu'elle part, les autres boutons sont grises (pas de matraquage). */
export async function sendCommand(order: ShutterOrder): Promise<void> {
  if (state.radioBusy) return;
  state.radioBusy = true;
  state.sending = { id: order.id, cmd: order.cmd };
  try {
    const r = await api.sendShutter(order);
    if (r && r.busy) toast(t('Émission déjà en cours sur une autre carte, réessaie'));
  } catch { toast(t('Radio occupée, réessaie dans un instant')); }
  finally { state.radioBusy = false; state.sending = null; refresh(); }
}

/* Une operation radio longue (capture, enrolement, calage) : la radio est prise, le pilotage attend. */
export async function withRadio<T>(operation: () => Promise<T>): Promise<T> {
  if (state.radioBusy) { toast(t('Radio occupée, réessaie dans un instant')); throw FAILURE.busy; }
  state.radioBusy = true;
  try { return await operation(); }
  finally { state.radioBusy = false; refresh(); }
}

/* Les radios de la carte (bandes 868 / 433), lues une fois. Echec ou liste vide : null, et la pyramide montre
   tout (comme aujourd'hui, le filet de securite). */
let radiosPromise: Promise<RadioSummary[] | null> | null = null;
export function radios(): Promise<RadioSummary[] | null> {
  if (!radiosPromise) radiosPromise = api.radios().then(r => (Array.isArray(r) && r.length ? r : null)).catch(() => { radiosPromise = null; return null; });
  return radiosPromise;
}
export async function radioFor(band: string | undefined): Promise<number> {
  const list = (await radios()) || [];
  const match = list.find(x => String(x.band) === String(band));
  return match ? match.idx : 0;
}

export async function saveOrder(ids: string[]): Promise<void> {
  state.status?.volets.forEach(d => { d.order = ids.indexOf(d.id); });
  await api.saveDisplayOrder(ids).catch(() => toast(t('Ordre non enregistré')));
}

/* Renommer une telecommande : le boitier refuse ({"ok":0}, raison en texte) quand sa liste des telecommandes est
   pleine ; une erreur reseau ou HTTP n'est pas un refus. */
export const renameFailureText = (e: unknown): string => (typeof e === 'string' ? t('Refusé : liste des télécommandes pleine, nom non enregistré') : t('Échec du renommage'));

/* Un enregistrement refuse : la raison du boitier quand il en donne une. */
export const saveFailureText = (e: unknown): string =>
  (typeof e === 'string' ? t('Échec de l\'enregistrement : {0}', firmwareText(e)) : t('Échec de l\'enregistrement'));

/* Nom a afficher pour un serial : nom de la telecommande, sinon le serial. */
export const remoteName = (serial: string): string => state.status?.remotes[serial] || serial;

/* Le type declare d'un appareil, lu dans profiles.json (source unique) : volet, portail... */
const defaultType = (): TypeEntry => ({ label: t('Volet'), code: 0, dpad: { [COMMAND.up]: t('Montée'), [COMMAND.stop]: t('Stop'), [COMMAND.down]: t('Descente') } });
export function typeOf(device: Pick<Device, 'type'> | null | undefined): TypeEntry & { key: string } {
  const types = profilesDoc.value?.types ?? {};
  const code = device?.type ?? 0;
  const key = Object.keys(types).find(k => types[k]?.code === code) ?? DEVICE_TYPE.shutter;
  return { key, ...(types[key] ?? defaultType()) };
}
