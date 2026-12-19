// Les valeurs du domaine, declarees une seule fois (AGENTS.md : pas de texte compare a la main). Le code
// s'y refere par leur nom. Les valeurs qui partent sur le fil (firmware, profiles.json, adresses) gardent la
// forme que le firmware attend : seul le nom, cote interface, est en anglais.

import type { Encoder, Modulation } from './api/catalog.generated';

type ValueOf<T> = T[keyof T];

/* Commandes d'un appareil (corps de /api/shutter, /api/pfx/cmd, captures). */
/* step : un appui du bouton pas a pas d'un portail (le boitier suit son cycle ; #134, etape 5). */
export const COMMAND = { up: 'up', stop: 'stop', down: 'down', position: 'pos', prog: 'prog', step: 'step', pulse: 'pulse' } as const;
export type Command = ValueOf<typeof COMMAND>;
/* Les trois commandes d'un pave, dans l'ordre d'affichage. */
/* Ce qui designe un bouton du pave pendant son emission : son id pour un appui (une telecommande en a plusieurs),
   sa commande sinon. */
export const padKey = (cmd: Command, button?: string): string => (cmd === COMMAND.pulse && button ? button : cmd);
/* La famille d'entites d'un type (profiles.json, entity.component) : button = une telecommande, des appuis. */
export const COMPONENT = { cover: 'cover', button: 'button' } as const;
/* Ce qu'un protocole fait des boutons (profiles.json, protocols[].buttons) : fixed, il n'emet que ses commandes
   codees ; free, chaque bouton emet la trame capturee pour lui. */
export const PROTOCOL_BUTTONS = { fixed: 'fixed', free: 'free' } as const;
/* Le symbole d'un bouton du pave, selon ce qu'il fait : la tuile et l'editeur de profil dessinent le meme. */
export const COMMAND_SYMBOL: Partial<Record<Command, string>> = { [COMMAND.up]: '▲', [COMMAND.stop]: '■', [COMMAND.down]: '▼', [COMMAND.step]: '⏻', [COMMAND.prog]: 'PROG', [COMMAND.pulse]: '●' };
export const MOVE_COMMANDS = [COMMAND.up, COMMAND.stop, COMMAND.down] as const;
export type MoveCommand = (typeof MOVE_COMMANDS)[number];
const COMMAND_VALUES: readonly string[] = Object.values(COMMAND);
/* Une commande lue ailleurs que dans le code (choix d'une liste) : verifiee avant d'etre envoyee. */
export const isCommand = (value: string): value is Command => COMMAND_VALUES.includes(value);
const MOVE_VALUES: readonly string[] = MOVE_COMMANDS;
export const isMoveCommand = (value: string): value is MoveCommand => MOVE_VALUES.includes(value);
/* Serial vide d'une telecommande (aucune trame, aucune identite) dans les reponses du firmware. */
export const NO_SERIAL = '0x0000000';
/* Choix « nouvel appareil » d'une liste de puces (valeur interne, jamais un nom d'appareil valide). */
export const NEW_DEVICE = '__new';

/* Types d'appareil : cles du catalogue « types ». Leur numero dans la fiche (mode legacy) est dans le catalogue. */
export const DEVICE_TYPE = { shutter: 'volet', gate: 'portail', remote: 'telecommande' } as const;
export type DeviceType = ValueOf<typeof DEVICE_TYPE>;
/* Encodeurs du firmware (catalogue, protocols[].encoder) : du code, que l'interface nomme pour choisir un parcours. */
export const ENCODER = { keeloq: 'keeloq', somfyRts: 'somfy-rts', rawReplay: 'raw-replay', fixedCode: 'fixed-code' } as const satisfies Record<string, Encoder>;

/* Protocole d'un appareil virtuel (champ proto). */
export const PROTOCOL = { somfy: 'somfy', profalux: 'profalux' } as const;
export type Protocol = ValueOf<typeof PROTOCOL>;

/* Mecanisme d'un profil (deduit de sa methode et de son protocole) et d'un appareil. */
export const MECHANISM = { enrolment: 'enrolement', replay: 'rejeu', clone: 'cloner' } as const;
export type Mechanism = ValueOf<typeof MECHANISM>;

/* Parcours d'ajout d'un profil (deduit de sa methode et de son encodeur, profiles.ts). */
export const FLOW = { learn: 'learn', replay: 'rejeu', enrolPfx: 'enrol-pfx', createSomfy: 'create-somfy' } as const;
export type Flow = ValueOf<typeof FLOW>;

/* Marques nommees par le code (catalogue « brand », et champ marque des fiches). */
export const BRAND = { profalux: 'Profalux', somfy: 'Somfy RTS', came: 'CAME' } as const;

/* Role d'un appareil (profiles.json « roles », membres permis d'une centrale ou d'une zone). */
export const ROLE = { simple: 'simple', central: 'central', zone: 'zone' } as const;
export type Role = ValueOf<typeof ROLE>;

/* Bandes radio (champ band des radios et des profils). */
export const BAND = { mhz868: '868', mhz433: '433' } as const;

/* Profils de reception d'une radio (champ radio_profile). */
export const RADIO_PROFILE = { profalux: 'profalux', eveno: 'eveno', custom: 'custom' } as const;

/* Etats de /api/ota/status (champ state) et de l'image (champ img). */
export const OTA_STATE = { idle: 0, rebooting: 4, failed: 99 } as const;
/* Instant du dernier demarrage du boitier (ms, horloge du navigateur), d'apres son uptime (s, /api/status) lu a
   l'instant at : il avance a chaque redemarrage. L'uptime est arrondi a la seconde : deux demarrages se
   distinguent au-dela de REBOOT_MARGIN_MS. */
export const bootInstant = (uptimeS: number, at: number): number => at - uptimeS * 1000;
export const REBOOT_MARGIN_MS = 3000;
export const OTA_IMAGE = { trial: 'essai' } as const;

/* Balayage « Caler sur ma telecommande » (/api/rx/sweep) et calibration du gain (/api/rx/calibrate). */
export const SCAN_STATE = { running: 1, done: 2 } as const;
export const SWEEP_STATUS = { found: 0, tooWeak: -2, outOfRange: -3 } as const;

/* Appairage cloud par QR (/api/cloud/grant, champ state). */
export const GRANT_STATE = { idle: 'idle', pending: 'pending', ready: 'ready', expired: 'expired', denied: 'denied', error: 'error', noRoom: 'no_room' } as const;
/* Pourquoi le boitier refuse un paquet d'appairage (champ err de /api/cloud/pair, cloud_apply_word du firmware). */
/* Pourquoi le boitier refuse des certificats MQTT locaux (champ err de /api/config). */
export const CERT_ERROR = { noRoom: 'no_room', lost: 'lost', noMemory: 'no_memory' } as const;
export const PAIR_ERROR = { ...CERT_ERROR, bundle: 'bundle', enroll: 'enroll' } as const;   // les refus de certificats, plus ceux du portail
/* Refus d'une demande d'appairage : le boitier est deja appaire (champ err). */
export const CLOUD_ALREADY_PAIRED = 'paired';
/* Refus d'une frequence hors des bandes de la carte (garde de bande, champ err ; firmware : API_ERR_OUT_OF_BAND). */
export const OUT_OF_BAND = 'band';
export const OUT_OF_BAND_TEXT = 'Fréquence hors des bandes de ce boîtier : rien ne serait émis. Choisis une fréquence que sa radio couvre.';

/* Raisons de refus internes a l'interface (rejets de la couche api). */
export const FAILURE = {
  ...HTTP_FAILURE,             // timeout (delai d'attente depasse), refused (refus metier sans raison)
  nothing: 'nothing',          // rien capte
  busy: 'busy',                // radio deja prise
  silent: 'silent',            // le boitier ne repond pas
  github: 'github',            // verification GitHub finie sans resultat
  start: 'start',              // l'operation n'a pas demarre
  backupFull: 'backupFull',    // la sauvegarde deborderait : capture refusee
  undecoded: 'undecoded',      // code fixe : la capture ne contient aucune trame du protocole
  format: 'format',            // reponse sans le contenu attendu
} as const;
export type Failure = ValueOf<typeof FAILURE>;

/* Valeurs communes aux interfaces ISNO, declarees dans isno-ui (ui/shared) : nommees ici comme les autres. Ton
   d'un message ou d'un badge, variante d'un bouton, theme ; codes HTTP et rejets de la couche HTTP (FAILURE). */
import { HTTP_FAILURE } from '#isno-ui/lib/http';
export { BUTTON, THEME, TONE, type ButtonVariant, type Theme, type Tone } from '#isno-ui/kinds';
export { HTTP_CONFLICT, HTTP_UNAUTHORIZED } from '#isno-ui/lib/http';

/* Onglets et sections : les ancres d'adresse d'aujourd'hui (#control, #remotes/add, #sys/log...), qui sont des
   donnees (favoris, liens de la documentation, portail captif /#wifi). */
export const TAB = {
  control: 'control', schedule: 'sched', remotes: 'remotes', network: 'reseau', ota: 'ota', system: 'sys', support: 'support', about: 'about',
} as const;
export type TabId = ValueOf<typeof TAB>;
export const SECTION = {
  add: 'add', devices: 'devices', central: 'central', calibration: 'calib', captured: 'list',
  learn: 'learn', replay: 'rejeu', procedure: 'ajout', profiles: 'profils',
  wifi: 'wifi', mqtt: 'mqtt', cloud: 'cloud',
  device: 'device', health: 'health', radio: 'radio', backup: 'backup', rf: 'rf', log: 'log',
} as const;
export type SectionId = ValueOf<typeof SECTION>;
/* Le depot du projet sur GitHub, sa branche principale, et le dossier des profils proposes (un fichier par profil,
   assemble au catalogue a la construction : tools/assemble_profiles.py). */
export const PROJECT_REPO = 'https://github.com/Isno-Open/OpenProfalux';
export const PROJECT_BRANCH = 'main';
export const CONTRIB_DIR = 'profiles';
/* Ce que fait l'ecran des profils, d'apres la suite de l'adresse : #remotes/profils/deriver/<base>,
   #remotes/profils/modifier/<profil>, #remotes/profils/importer. Sans suite : la liste. */
export const PROFILE_ACTION = { derive: 'deriver', edit: 'modifier', import: 'importer' } as const;
export type ProfileAction = ValueOf<typeof PROFILE_ACTION>;
/* Suite d'adresse qui ouvre la capture sur un appareil existant (#remotes/learn/-/<nom>). */
export const EXISTING_DEVICE = '-';

/* Programmations (/api/sched, sched_task.c) : l'action d'un programme (champ action, une commande de volet) et
   la nature de sa cible (champ cible_type, memes valeurs que sched_target_kind_t dans sched.h). Un portail, ou
   une centrale qui en contient un, ne se programme pas ; une position ne vise qu'un volet. */
export const SCHED_ACTION = { up: COMMAND.up, down: COMMAND.down, stop: COMMAND.stop, position: COMMAND.position } as const;
export type SchedAction = ValueOf<typeof SCHED_ACTION>;
export const TARGET_KIND = { none: -1, shutter: 0, central: 1, zone: 2, notShutter: 3, centralMixed: 4, zoneMixed: 5 } as const;
export type TargetKind = ValueOf<typeof TARGET_KIND>;
/* Bornes du firmware (sched.h) : nombre de programmes, ecart de la simulation de presence en minutes, position
   en % de fermeture. Le boitier les envoie (champ limites de /api/sched) : ces valeurs ne servent qu'en repli. */
export const SCHED_LIMITS = { programs: 16, jitterMin: 5, jitterMax: 60, jitterDefault: 20, positionMax: 100 } as const;
/* Jours d'un programme (champ jours) : bit 0 = lundi ... bit 6 = dimanche. */
export const WEEKDAYS_MASK = 0x1F;
export const ALL_DAYS_MASK = 0x7F;

/* Champs d'emission reglables (cles de /api/volet/txparams). */
/* Modulations d'une copie (firmware/main/modulation.h, MODULATION_NAMES ; le schema les enumere a l'identique) et celles
   qui decalent la frequence, donc qui declarent une deviation (MODULATION_WITH_DEVIATION). Un protocole natif impose la
   sienne : il la declare (protocols.<p>.modulation), et le profil ne la porte pas. */
export const MODULATION = { ook: 'OOK', fsk2: '2-FSK', gfsk: 'GFSK' } as const satisfies Record<string, Modulation>;
export const MODULATIONS_WITH_DEVIATION: readonly Modulation[] = [MODULATION.fsk2, MODULATION.gfsk];

export const TX_FIELD = { frequency: 'freq_khz', te: 'te_us', repeat: 'tx_rpt', rmt: 'tx_rmt', frameBits: 'frame_bits' } as const;
export type TxFieldName = ValueOf<typeof TX_FIELD>;
/* Genre d'un champ d'emission, pour le controle qui le saisit. */
export const FIELD_KIND = { number: 'number', toggle: 'toggle', choice: 'choice' } as const;
export type FieldKind = ValueOf<typeof FIELD_KIND>;
/* Drapeau oui / non que le firmware envoie en nombre (« %d » : 0 ou 1, /api/config, /api/ota/status...). Il
   accepte un booleen en ecriture. */
export const FLAG = { off: 0, on: 1 } as const;
export type Flag = ValueOf<typeof FLAG>;
/* Lecture d'un drapeau : absent (firmware d'avant) = la valeur par defaut. */
export const isFlagOn = (flag: Flag | undefined, absent: boolean): boolean => (flag === undefined ? absent : flag !== FLAG.off);
/* Tri-etat d'un reglage oui / non d'une fiche (tx_rpt, tx_rmt) : 0 = celui du profil. */
export const TRISTATE = { inherit: 0, no: 1, yes: 2 } as const;

/* Fichiers telecharges (liens directs du boitier). */
export const DOWNLOAD = { backup: 'backup', frames: 'frames', log: 'log' } as const;
export type DownloadKey = ValueOf<typeof DOWNLOAD>;

/* Phases de la verification OTA, pour le message d'attente. */
export const CHECK_PHASE = { waiting: 'waiting', github: 'github' } as const;
export type CheckPhase = ValueOf<typeof CHECK_PHASE>;

/* Sources d'une mise a jour, et confirmations de l'ecran OTA. */
export const OTA_SOURCE = { github: 'github', file: 'file' } as const;
export type OtaSource = ValueOf<typeof OTA_SOURCE>;
export const OTA_CONFIRM = { none: '', github: 'github', file: 'file', rollback: 'rollback' } as const;
export type OtaConfirm = ValueOf<typeof OTA_CONFIRM>;

/* Cle du theme choisi dans le navigateur (THEME, attribut data-theme ; lue aussi par index.html). */
export const THEME_STORAGE_KEY = 'opfx_theme';

/* But d'un rapport Support (champ purpose de /api/report). */
export const REPORT_PURPOSE = { debug: 'debug', newBrand: 'new-brand' } as const;

