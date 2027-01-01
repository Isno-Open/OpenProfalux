// Les contrats echanges avec le firmware (web_ui.c, shutters.c, ota.c...) : un type par reponse ou par corps
// envoye. Les noms de champs sont ceux du JSON du firmware (des donnees, pas des identifiants : ils restent tels
// quels). Les fausses donnees (mock*.ts) sont verifiees contre ces memes types.
import type { ClickKind, ClickState, Command, Flag, Follow, IoFieldName, MoveCommand, RxDecoder, SchedAction, TargetKind, TxFieldName } from '../domain';

/* Refus metier commun a beaucoup de routes : { ok: 0, err }. */
import type { OkReply } from '#isno-ui/lib/http';
export type { OkReply };

export interface Session { protected: boolean; authed: boolean }

/* Une commande apprise : bouton et serial de la telecommande. */
export interface LearnedCommand { b: number; s: string }

/* Releves io d'un volet io (hexadecimal), absents pour les autres. */
export type IoReadings = Partial<Record<IoFieldName, string>>;
/* Un appareil de /api/status (champ volets) : volet, portail, centrale ou zone. */
export interface Device extends IoReadings {
  id: string;
  type?: number;
  marque?: string;
  central?: boolean;
  zone?: boolean;
  members?: string;
  follows?: string[];   // les zones que ce volet suit
  order: number;
  orientation?: number;
  position?: number;
  freq_khz?: number;
  te_us?: number;
  tx_rpt?: number;
  tx_rmt?: number;
  frame_bits?: number;
  virt?: boolean;
  virt_serial?: string;
  proto?: string;
  rejeu?: boolean;
  rejeu_cmds?: Partial<Record<Command, boolean>>;
  serials: string[];
  cmd: Partial<Record<Command, LearnedCommand>>;
  travel_up_ms?: number;
  travel_down_ms?: number;
}

export interface RfFrame { serial: string; button: string; rssi: number; hop?: string; t?: number; proto?: RxDecoder; radio?: number }
export interface WifiStatus { connected: boolean; ssid: string; rssi?: number; ip: string; fallback: boolean }
export interface BatteryState { low: boolean }

export interface Status {
  uptime: number;
  listening: boolean;
  volets: Device[];
  remotes: Record<string, string>;
  remotes_ignored: string[];
  remotes_max?: number;
  remote_battery?: Record<string, BatteryState>;
  rf: RfFrame[];
  wifi?: WifiStatus;
  mqtt?: boolean;
}

/* /api/sched (sched_task.c) : un programme, tel qu'il s'enregistre (jours : bit 0 = lundi). */
export interface SchedProgram {
  actif: boolean;
  jours: number;
  heure: string;        // HH:MM, heure locale
  cible: string;        // volet, centrale ou zone
  action: SchedAction;
  position: number;     // % de fermeture, pour une position
  varier: boolean;      // heure decalee en simulation de presence
}
/* Le meme, relu : nature de la cible, heure reelle du jour et execution du jour (si coche aujourd'hui). */
export interface SchedProgramStatus extends SchedProgram { cible_type?: TargetKind; aujourdhui?: string; fait?: boolean }
export interface SchedNext { programme: number; dans_jours: number; jour: string; heure: string }
/* generation : celle de la liste lue, sur laquelle la saisie est composee. Le boitier la change a chaque changement
   accepte et a chaque demarrage ; il refuse une liste envoyee avec une autre que la sienne (« liste perimee ») : un
   changement fait ailleurs entre-temps (HA, portail) ne s'efface pas en silence. */
export interface SchedUpdate { presence: boolean; ecart: number; programmes: SchedProgram[]; generation: number }
/* Les bornes du boitier (sched.h), relues plutot que recopiees. */
export interface SchedLimits { programmes: number; ecart_min: number; ecart_max: number; position_max: number }
export interface SchedStatus extends SchedUpdate {
  programmes: SchedProgramStatus[];
  limites?: SchedLimits;
  synchro: boolean;     // heure prise sur Internet (SNTP) : sans elle, rien ne s'execute
  maintenant?: string;  // « mar. 09:00 »
  prochain?: SchedNext;
}

/* Corps de /api/shutter. */
export interface ShutterOrder { id: string; cmd: Command; value?: number }
/** Restauration : volets io restes sans cle (a reappairer), adresse MQTT reprise (mot de passe a saisir). */
export interface RestoreReply extends OkReply { io_missing?: number; mqtt?: boolean }
export interface ShutterReply extends OkReply { busy?: boolean }

/* profiles.json : types d'appareil, profils (marque, methode), roles et bornes. */
export interface TypeEntry {
  label: string;
  code: number;
  icon?: string;
  positional?: boolean;
  dpad?: Partial<Record<Command, string>>;
  travel_s?: { min: number; max: number };
  capture?: { cmd: string; label: string; en?: { label: string } }[];
  en?: { label: string; dpad?: Partial<Record<Command, string>> };   // les memes textes, en anglais
}
export interface ProfileTx { te_us?: number; repeat_bit?: boolean; rmt?: boolean; frame_bits?: number }
/* Octets d'action poses sur la commande captee, par commande : des paires [decalage, "0xHH"]. Typees comme le JSON
   les donne (un tableau de JSON n'est pas un tuple pour TypeScript) ; le firmware verifie chaque paire et refuse
   l'appairage si l'une est mal formee (io_pair_1w_run). */
export type IoOverlay = Record<MoveCommand, (number | string)[][]>;
/* Bloc io d'un profil io : textes d'aide de l'appairage, et octets d'action declares par marque. */
export interface ProfileIo {
  man_id?: number;         // marque du protocole io : sert au firmware quand le PROG n'a pas ete entendu
  learn?: string;
  appaire_note?: string;
  moteur_plein?: string;   // que faire si le moteur a reagi a l'appairage mais n'obeit pas
  en?: { learn?: string; appaire_note?: string; moteur_plein?: string };
  cmd?: IoOverlay;
}
export interface Profile {
  nom: string;
  marque: string;
  type: string;          // une cle de types (DEVICE_TYPE)
  mecanisme: string;     // MECHANISM
  flow: string;          // FLOW
  band: string;
  freq_khz?: number;
  description?: string;
  rx?: { datarate_baud?: number; bandwidth_khz?: number; frame_symbols?: number; decoder?: string };
  tx?: ProfileTx;
  io?: ProfileIo;
  en?: { nom: string; description?: string };
}
export interface RoleEntry { label?: string; icon?: string; members_label?: string; members?: string[]; positional_only?: boolean; list_first?: boolean; en?: { label?: string; members_label?: string } }
export interface Profiles {
  types: Record<string, TypeEntry>;   // cles : DEVICE_TYPE, et celles qu'une version future ajoutera
  profils: Profile[];
  roles?: { central?: RoleEntry; zone?: RoleEntry };
  name_max?: number;
  devices_max?: number;
}

/* /api/radios. */
export interface RadioSummary { idx: number; band: string; chip?: string; freq_khz?: number; ok?: boolean }
export interface RadioDetail {
  idx: number;
  band: string;
  band_low_khz: number;
  band_high_khz: number;
  partnum: number;
  version: number;
  present: boolean;
  primary: boolean;
  radio_profile: string;
  freq_khz: number;
  freq_custom_khz: number;
  rx_gain: number;
  profiles: string[];
}
export interface RadiosReply { active?: number; radios: RadioDetail[] }

/* Detection (/api/capture/last) et captures brutes. */
export interface CaptureLast { n: number; band?: string; freq_khz?: number; rssi?: number; nframes?: number }
export interface ReplayCaptureReply { n: number }
/* Capture d'une commande KeeLoq (/api/learn/poll). */
export interface LearnPoll { bits?: string; serial: string; button: string; rssi: number }
/* Balayage « Caler sur ma telecommande » (/api/rx/sweep). */
export interface Sweep { state: number; status: number; center_khz: number; from_khz: number; peak_dbm: number; floor_dbm: number }
/* Calibration du gain (/api/rx/calibrate). */
export interface GainCalibration { state: number; testing?: number; result?: number }

/* Telecommande virtuelle (/api/pfx). */
export interface PfxModel { name: string; routine: string }
export interface PfxState {
  models: PfxModel[];
  active: Flag;
  learn_ok?: Flag;
  serial?: string;
  idx?: number;
  counter?: number;
  remote?: string;
  model?: number;
  marque?: string;                                      // marque de la session (celle de la derniere capture)
  tx?: Partial<Record<TxFieldName, number>>;            // reglages d'emission de la session (0 = heriter du profil)
  heard?: PfxHeardRemote[];                             // telecommandes entendues depuis la capture (session ouverte)
}
/* Une telecommande entendue pendant l'enrolement : les commandes vues ("up,stop,down"), et si c'est celle de la
   capture. */
export interface PfxHeardRemote { serial: string; moves: string; captured: Flag }
/* Enregistrement du volet enrole : ce que le boitier a fait de la telecommande d'origine (follow). attached : remote
   associee, learned = commandes rangees ; choose : candidates, a l'utilisateur de choisir ; failed : remote, why. */
export interface PfxSaveReply extends OkReply {
  id?: string;                                          // identifiant du volet tel que le boitier l'a cree
  listen_s?: number;                                    // ecoute gardee pour « Completer le suivi », en secondes
  follow?: Follow;
  remote?: string;
  learned?: string;
  why?: string;
  candidates?: PfxHeardRemote[];
}
export interface PfxCaptureReply { done: boolean | number; rc: number; new: boolean | number; serial: string; remote: string }
export interface PfxRenewReply extends OkReply { serial?: string; rc?: number }

/* Telecommandes captees. */
/* Creation d'un volet depuis une telecommande captee, ou association a un volet enrole : les commandes trouvees. */
export interface DeviceFromRemoteReply { learned?: string }

/* /api/config (lecture) : reglages du boitier et de la radio primaire. */
export interface Config {
  wifi_ssid: string;
  device: string;
  mdns_default?: string;
  mdns_host?: string;
  mqtt_uri: string;
  mqtt_user: string;
  mqtt_pass_len: number;
  mqtt_ca_len: number;
  mqtt_cert_len: number;
  mqtt_key_len: number;
  mqtt_obey?: Flag;      // absent sur un firmware d'avant : oui
  log_frames: Flag;
  debug: Flag;
  ui_auth: Flag;
  update_auto?: Flag;    // absent sur un firmware d'avant : oui
  display_available?: Flag;    // la carte a un mikroBUS ; absent sur un firmware d'avant : non
  radio_profile?: string;
  freq_khz?: number;
  rx_gain?: number;
  io_freq_offset_khz?: number;   // absent sur un firmware sans io
}
/* /api/config (ecriture) : seuls les champs envoyes changent ; radio: N pour une radio secondaire. Les drapeaux
   s'ecrivent en booleen ; ui_auth ne s'ecrit pas (ui_pass). */
type ConfigLength = 'mqtt_pass_len' | 'mqtt_ca_len' | 'mqtt_cert_len' | 'mqtt_key_len';
type ConfigFlag = 'mqtt_obey' | 'log_frames' | 'debug' | 'ui_auth' | 'update_auto' | 'display_available';
export const WRITABLE_CONFIG_FLAGS = ['mqtt_obey', 'log_frames', 'debug', 'update_auto'] as const satisfies readonly ConfigFlag[];
export type ConfigUpdate = Partial<Omit<Config, ConfigLength | ConfigFlag>>
  & Partial<Record<(typeof WRITABLE_CONFIG_FLAGS)[number], boolean>> & {
  radio?: number;
  wifi_pass?: string;
  mqtt_pass?: string;
  mqtt_ca?: string;
  mqtt_cert?: string;
  mqtt_key?: string;
  ui_pass?: string;
  click?: string;
  reboot?: boolean;
};
export interface ConfigReply extends OkReply { radio_applied?: number }
export interface MqttDiscovery { uri?: string }

/* /api/click et /api/click/catalog : la carte du mikroBUS. choice : un CLICK_CHOICE, ou l'id d'une Click. */
/* label_en : le pilote de la carte nomme ses mesures dans les deux langues (absent d'un firmware d'avant). */
/* send_every, send_change : quand la mesure part vers Home Assistant (secondes ; ecart dans l'unite de la mesure, « 0 » : aucun). */
export interface ClickValue { label: string; label_en?: string; value: string; unit: string; order?: string; kind?: ClickKind; slug?: string; send_change?: string }
export interface ClickStatus { choice: string; state: ClickState; id?: string; name?: string; send_every?: string; values: ClickValue[] }
export interface ClickCatalog { clicks: { id: string; name: string }[] }

/* Cloud ISNO. */
export interface CloudStatus { paired: boolean; enabled: boolean; connected: boolean; name: string; device_id: string }
export interface CloudGrantReply extends OkReply { uri?: string; user_code?: string; status?: number }
/* En attente (pending), le boitier redonne le code et l'adresse : l'ecran reprend l'appairage. */
export interface CloudGrantPoll { state: string; device_id?: string; user_code?: string; uri?: string }
export interface CloudPairReply extends OkReply { device_id?: string }

/* /api/health et /api/diag. */
export interface Crash { pc: string; cause: number; bt: string }
export interface Health {
  reset: number;
  heap: number;
  heap_min: number;
  heap_blk: number;
  nvs_free: number;
  nvs_avail: number;
  nvs_total: number;
  nvs_used: number;
  nvs_ns: Record<string, number>;
  volets: number;
  volet_entries: number;
  spiffs_used: number;
  spiffs_total: number;
  part: string;
  version: string;
  crash?: Crash;
  net_reboots?: number;
}
export interface Diag { partnum: number; version: number; tx_ok: number; gdo0: number; gdo0_lvl: number; spi_retries: number; spi_fails: number }
export interface ReceptionTest { serial: string; button: string; rssi: number }
export interface MultiCaptureReply { nframes?: number }

/* Trames RF et dataset. */
export interface RfPage { total: number; frames: RfFrame[] }
export interface DatasetFrame { hop: string; button: string; t: number }
export interface Dataset { trames: Record<string, { count: number; frames: DatasetFrame[] }> }

/* /api/ota/status. */
export interface OtaStatus {
  version: string;
  part?: string;
  target?: string;
  rb_auto?: number;
  img?: string;
  rb_possible?: Flag;
  precedente?: string;
  annulee?: string;
  annulee_auto?: number;
  launcher_update?: Flag;   // ... et ce launcher sait mettre a jour sur demande
  launcher?: Flag;   // firmware installe par ISNO Launcher : les mises a jour viennent de lui
  latest: string;
  latest_url: string;
  checks: number;
  checking?: number;
  check_waiting?: number;
  state: number;
  written: number;
  total: number;
  msg: string;   // echec (OTA_STATE.failed) : sa raison, ou vide ; sinon un mot interne du firmware, jamais affiche
}
export interface OtaInstallReply { rebooting: boolean }

/* Sauvegarde. */
export interface UndoInfo { available: boolean; t?: number }

/* Support. */
export interface ReportBody { email: string; brand: string; model: string; purpose: string; note: string }
export interface ReportReply extends OkReply { status?: number }   // status : reponse du relais

/* io-homecontrol : /api/io/sniff (une trame captee, et la porteuse mesuree), /api/io/pair/1w (le volet cree),
   /api/io/listen, /api/io/erase. */
export interface IoSniffReply extends OkReply { len?: number; frame?: string; freq_khz?: number }
export interface IoPairRequest {
  cmd: string;
  enroll?: string;   // le 0x30 du PROG, quand il a ete entendu
  moved?: boolean;   // PROG non entendu, mais l'utilisateur a vu le volet bouger
  overlay: IoOverlay;
  freq_khz: number;
  man_id?: number;   // marque declaree par le profil, pour le cas ou le 0x30 n'a pas ete entendu
}
export interface IoPairReply extends OkReply { id: string }
export interface IoListenReply extends OkReply { on?: number }
export interface IoEraseReply extends OkReply { erased?: number }
