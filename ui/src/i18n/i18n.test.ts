// La traduction, controlee d'apres les sources : aucun texte visible hors de t(), aucune entree du dictionnaire morte,
// aucune valeur ni balise perdue, aucun texte de profiles.json ni refus du firmware sans anglais. Chaque controle a son
// temoin dans ui/test/i18n/mutations.sh, qui injecte le defaut et exige l'echec.
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { afterEach, beforeAll, describe, expect, it, vi } from 'vitest';
import { uiTexts } from '#isno-ui/texts';
import type { Profiles } from '../api/types';
import { FALLBACK_LANG, LANG, LANG_STORAGE_KEY } from '../domain';
import { createI18n, type Row, type Table } from './core';
import { DICT, FIRMWARE_NESTED, FIRMWARE_TEXTS, UI_TEXTS } from './dict';
import { firmwareText, setLang, t } from './index';
import { localizedProfiles } from './profiles';
import { scan, sourceFiles } from './scan.testkit';

const SRC = fileURLToPath(new URL('../', import.meta.url));
const FIRMWARE = fileURLToPath(new URL('../../../firmware/main/', import.meta.url));

/* Mots identiques en francais et en anglais, laisses tels quels dans les pages. */
const TECHNICAL = new Set([
  'OpenProfalux', 'openprofalux', 'ISNO', 'isno', 'fr', 'app', 'https', 'mqtt', 'mqtts', 'Profalux', 'Eveno', 'NeoSol', 'Somfy', 'RTS', 'Bubendorff', 'CAME', 'KeeLoq',
  'Wi', 'Fi', 'MQTT', 'TLS', 'OTA', 'NVS', 'RMT', 'TX', 'OK', 'TE', 'GDO', 'SDIO', 'eFuse', 'PARTNUM', 'VERSION', 'OLED', 'HTTP', 'MHz', 'kHz', 'dBm', 'µs', 'bits',
  'Broker', 'Cloud', 'Firmware', 'Radio', 'nbsp',
]);
/* Valeurs entieres qui ressemblent a un texte et n'en sont pas. Une exception qui ne sert plus fait echouer l'essai. */
const EXCEPTIONS = new Set([
  // le nom de chaque langue s'ecrit dans sa langue (Systeme › Appareil)
  'Français', 'English',
  // la forme d'un certificat et d'une cle, a coller tels quels
  '-----BEGIN CERTIFICATE-----', '-----BEGIN PRIVATE KEY-----',
  // valeurs du fil et de profiles.json (domain.ts)
  'volet', 'portail', 'rejeu', 'cloner', 'essai',
  // reperes ecrits dans le journal du boitier, qui reste en francais (IO_BANNER)
  'PROG telecommande', 'passerelle',
  // contenu du fichier de sauvegarde fabrique par les fausses donnees
  'fausses données',
  // touches du clavier (KeyboardEvent.key) qui deplacent la position d'un volet (lib/positionLayout.ts)
  'ArrowRight', 'ArrowLeft', 'ArrowDown', 'ArrowUp',
]);

const words = (text: string): string[] => text.match(/\p{L}+/gu) ?? [];
/* Les mots du francais que l'anglais n'emploie jamais, d'apres le dictionnaire lui-meme : ils trahissent un texte d'un
   seul mot, sans accent ni majuscule (« aucun », « volets »), qu'aucune forme ne distingue d'un identifiant. */
const english = new Set(Object.values(DICT).flatMap(([en]) => words(en)).map(w => w.toLowerCase()));
const sourceWords = new Set(Object.keys(DICT).flatMap(words).filter(w => w.length > 2 && w === w.toLowerCase() && !english.has(w)));

const NOT_INTERFACE = /\/api\/mock[^/]*\.ts$|\/i18n\/|\.test\.ts$|\.d\.ts$/;   // fausses donnees, dictionnaire, essais
const files = sourceFiles(SRC).filter(f => /\.(ts|vue)$/.test(f) && !NOT_INTERFACE.test(f));
const sources = scan(SRC, files, { technical: TECHNICAL, exceptions: EXCEPTIONS, sourceWords });
const report = (found: { where: string; text: string }[]): string[] => found.map(f => `${f.where} : ${f.text}`);

describe('les pages', () => {
  it('ne portent aucun texte visible ecrit hors de t()', () => {
    expect(files.length).toBeGreaterThan(40);
    expect(report(sources.hardcoded)).toEqual([]);
  });
  it('n\'evaluent jamais t() une fois pour toutes : un texte fige ne suivrait pas la langue', () => {
    expect(report(sources.frozen)).toEqual([]);
  });
  it('n\'ont pas d\'exception declaree qui ne serve plus', () => {
    expect([...EXCEPTIONS].filter(e => !sources.exempted.has(e))).toEqual([]);
  });
  it('emploient chaque entree du dictionnaire', () => {
    expect(Object.keys(DICT).filter(key => !sources.used.has(key))).toEqual([]);
  });
});

/* Ce qu'une traduction doit garder : ses valeurs {0}, {1}..., et ses balises <b>, <link>... */
const marks = (text: string): string[] => (text.match(/\{\d+\}|<\/?[a-z]+>/g) ?? []).sort();
describe('le dictionnaire', () => {
  const rows = [...Object.entries<Row>(DICT), ...Object.entries<Row>(FIRMWARE_TEXTS)];
  it('a une traduction par texte, avec les memes valeurs et les memes balises', () => {
    expect(rows.filter(([, row]) => !row.every(text => text.trim())).map(([fr]) => fr)).toEqual([]);
    expect(rows.filter(([fr, row]) => row.some(text => marks(text).join() !== marks(fr).join())).map(([fr]) => fr)).toEqual([]);
  });
  it('n\'a pas de tiret cadratin ni d\'espace avant la ponctuation, dans l\'anglais', () => {
    expect(rows.flatMap(([, row]) => row).filter(text => /[\u2013\u2014]| [:;?!](?!\/\/)|\} %|[«»]/.test(text))).toEqual([]);
  });
  it('traduit les textes des composants d\'isno-ui', () => {
    expect(Object.keys(uiTexts).filter(key => !Object.hasOwn(UI_TEXTS.en, key))).toEqual([]);
  });
});

/* Dans profiles.json, tout objet qui porte l'un de ces champs les redit en anglais dans son bloc « en ». */
const TEXT_FIELDS = ['label', 'members_label', 'nom', 'description', 'dpad', 'learn', 'appaire_note', 'moteur_plein'];
const isRecord = (v: unknown): v is Record<string, unknown> => typeof v === 'object' && v !== null;
function untranslated(node: unknown, path: string): string[] {
  if (Array.isArray(node)) return node.flatMap((n, i) => untranslated(n, `${path}[${i}]`));
  if (!isRecord(node)) return [];
  const en = isRecord(node.en) ? node.en : {};
  const complete = (fr: unknown, text: unknown): boolean => (isRecord(fr)
    ? isRecord(text) && Object.keys(fr).every(k => complete(fr[k], text[k])) : typeof text === 'string' && text.trim() !== '');
  return [
    ...TEXT_FIELDS.filter(k => k in node && !complete(node[k], en[k])).map(k => `${path}.${k}`),
    ...Object.entries(node).filter(([k]) => k !== 'en').flatMap(([k, v]) => untranslated(v, `${path}.${k}`)),
  ];
}
describe('profiles.json', () => {
  const doc: Profiles = JSON.parse(readFileSync(`${FIRMWARE}web/profiles.json`, 'utf8'));
  it('a un anglais pour chaque texte affiche', () => { expect(untranslated(doc, 'profiles')).toEqual([]); });
  it('est lu tel quel en francais, et dans son bloc « en » en anglais', () => {
    expect(localizedProfiles(doc, LANG.fr)).toBe(doc);
    const en = localizedProfiles(doc, LANG.en);
    expect(en.types.volet?.label).toBe('Shutter');
    expect(en.types.volet?.capture?.[0]?.label).toBe('Up');
    expect(en.roles?.central?.members_label).toBe(doc.roles?.central?.en?.members_label);
    expect(en.profils.map(p => p.nom)).toEqual(doc.profils.map(p => p.en?.nom));
    expect(en.profils.map(p => p.marque)).toEqual(doc.profils.map(p => p.marque));   // une marque ne se traduit pas
  });
});

/* Les refus que le firmware ecrit en toutes lettres, la ou il les ecrit. Un mot seul (« exists », « nvs ») est un code :
   les ecrans le comparent, ils ne l'affichent pas. */
const REFUSAL_SOURCES = ['web_ui.c', 'shutters.c', 'sched.c', 'sched_task.c', 'enrol_gate.c'];
const REFUSALS = [
  /\berr = "([^"]*)"/g, /\*why = "([^"]*)"/g, /snprintf\((?:err, errlen|msg, sizeof\(msg\)), "([^"]*)"/g,
  /\breturn "([^"]*)";/g, /\{\\"ok\\":0,\\"err\\":\\"([^"\\]*)\\"\}/g,
];
/* « programme %d : %s » et « programme {0} : {1} » disent la meme chose. */
function asPattern(format: string): string {
  let n = 0;
  return format.replace(/%[ds]/g, () => `{${n++}}`).replaceAll('%%', '%');
}
describe('les textes du firmware', () => {
  const code = REFUSAL_SOURCES.map(f => readFileSync(FIRMWARE + f, 'utf8')).join('\n').replace(/ESP_LOG\w\([^;]*;/g, '');
  /* L'appairage io rend ses refus en texte simple (postWithText) : ceux de sa route, et eux seuls. */
  const pairIo = code.slice(code.indexOf('io_pair_1w_run(httpd_req_t *r) {'), code.indexOf('h_io_listen(httpd_req_t *r) {'));
  const ioRefusals = [...pairIo.matchAll(/httpd_resp_send_err\(r, HTTPD_\w+, "([^"]*)"\)/g)].map(m => m[1] ?? '').filter(text => text.includes(' '));
  it('lisent les refus de l\'appairage io', () => { expect(ioRefusals.length).toBeGreaterThan(3); });
  const refusals = REFUSALS.flatMap(re => [...code.matchAll(re)].map(m => asPattern(m[1] ?? ''))).filter(text => text.includes(' ')).concat(ioRefusals);
  const table: Table = FIRMWARE_TEXTS;
  it('ont tous leur anglais', () => {
    expect(refusals.length).toBeGreaterThan(40);
    expect([...new Set(refusals)].filter(text => !Object.hasOwn(table, text))).toEqual([]);
  });
  it('designent des modeles connus dans FIRMWARE_NESTED', () => {
    expect(FIRMWARE_NESTED.filter(text => !Object.hasOwn(table, text))).toEqual([]);
  });
  it('existent encore dans ses sources', () => {
    const days = readFileSync(`${FIRMWARE}sched_text.c`, 'utf8');
    expect(Object.keys(table).filter(text => !refusals.includes(text) && !days.includes(`"${text}"`))).toEqual([]);
  });
});

describe('le choix de la langue', () => {
  const page = { lang: '' };
  beforeAll(() => { vi.stubGlobal('document', { documentElement: page }); });
  afterEach(() => { setLang(LANG.fr); });
  it('traduit, insere les valeurs, et rend le francais a la lettre', () => {
    setLang(LANG.en);
    expect(page.lang).toBe('en');
    expect(t('Installer {0}', '0.3.0')).toBe('Install 0.3.0');
    expect(uiTexts.password).toBe('Password');
    setLang(LANG.fr);
    expect(page.lang).toBe('fr');
    expect(t('Installer {0}', '0.3.0')).toBe('Installer 0.3.0');
    expect(uiTexts.password).toBe('Mot de passe');
  });
  it('reconnait un texte du firmware, sa valeur, et rend l\'inconnu tel quel', () => {
    setLang(LANG.en);
    expect(firmwareText('volet inconnu')).toBe('unknown shutter');
    expect(firmwareText('utilisee par le volet Salon')).toBe('used by shutter Salon');
    expect(firmwareText('utilisee par le volet mar.')).toBe('used by shutter mar.');   // un nom, pas un jour
    expect(firmwareText('programme 2 : aucun jour coché')).toBe('program 2: no day ticked');
    expect(firmwareText('programme 2 : heure invalide')).toBe('program 2: invalid time');
    expect(firmwareText('ESP_ERR_OTA_VALIDATE_FAILED')).toBe('ESP_ERR_OTA_VALIDATE_FAILED');
    setLang(LANG.fr);
    expect(firmwareText('volet inconnu')).toBe('volet inconnu');
  });
  it('prend la langue gardee, sinon celle du navigateur, sinon l\'anglais', () => {
    const start = (browser: string, saved: string | null) => {
      vi.stubGlobal('navigator', { language: browser });
      vi.stubGlobal('localStorage', { getItem: (key: string) => (key === LANG_STORAGE_KEY ? saved : null) });
      return createI18n({
        source: LANG.fr, langs: Object.values(LANG), fallback: FALLBACK_LANG, columns: { en: 0 }, locales: { fr: 'fr', en: 'en' },
        storageKey: LANG_STORAGE_KEY, dict: DICT, firmware: {}, nested: [],
      }).i18n.lang;
    };
    expect(start('fr-CA', null)).toBe(LANG.fr);
    expect(start('en-US', null)).toBe(LANG.en);
    expect(start('de-DE', null)).toBe(LANG.en);
    expect(start('en-US', LANG.fr)).toBe(LANG.fr);
    expect(start('fr-FR', LANG.en)).toBe(LANG.en);
    expect(start('de-DE', 'xx')).toBe(LANG.en);
  });
});
