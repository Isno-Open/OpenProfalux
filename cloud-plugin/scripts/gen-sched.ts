// Engendre src/sched.generated.ts depuis les sources C du firmware : ce que le plugin sait des horaires
// (nombre de programmes, bornes, mots des ordres, sujets MQTT, nature d'une cible) est LU dans le
// firmware, une seule declaration, jamais recopie. Lance a la construction et par les tests ; le
// fichier engendre n'est pas commis. Une definition introuvable arrete la construction.
//   node scripts/gen-sched.ts [dossier firmware/main] [sortie]
import { readFileSync, writeFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { dirname, join } from "node:path";

const here = dirname(fileURLToPath(import.meta.url));
const MAIN = process.argv[2] ?? join(here, "../../firmware/main");
const OUT = process.argv[3] ?? join(here, "../src/sched.generated.ts");

/** Les fichiers lus, par nom : ce sont eux, et eux seuls, que le Dockerfile copie dans l'image de construction. */
export const SCHED_SOURCES = ["sched.h", "sched_text.h", "sched_text.c", "sched_task.c", "cover_attrs.c", "catalog.h", "web/profiles.json"] as const;
export type SchedSources = Readonly<Record<(typeof SCHED_SOURCES)[number], string>>;

/** Valeur brute d'un `#define NOM valeur` (commentaire de fin retire). */
function rawDefine(src: string, file: string, name: string): string {
  const m = new RegExp(`^#define\\s+${name}\\s+(.+?)\\s*(?:/\\*.*)?$`, "m").exec(src);
  if (!m) throw new Error(`${file} : #define ${name} introuvable`);
  return m[1]!;
}
/** Un entier declare par `#define`. */
function intDefine(src: string, file: string, name: string): number {
  const v = rawDefine(src, file, name);
  if (!/^-?\d+$/.test(v)) throw new Error(`${file} : ${name} n'est pas un entier (${v})`);
  return Number(v);
}
/** Une chaine declaree par `#define`, faite de litteraux et d'autres `#define` du meme fichier mis bout a bout
 *  (`#define SCHED_TOPIC_SET SCHED_TOPIC_ROOT "set"`). */
function strDefine(src: string, file: string, name: string, depth = 0): string {
  if (depth > 8) throw new Error(`${file} : ${name} se definit en boucle`);
  const v = rawDefine(src, file, name);
  let out = "", rest = v;
  const tok = /^\s*(?:"([^"\\]*)"|([A-Z_][A-Z0-9_]*))/;
  while (rest.trim() !== "") {
    const m = tok.exec(rest);
    if (!m) throw new Error(`${file} : ${name} n'est pas une chaine lisible (${v})`);
    out += m[1] !== undefined ? m[1] : strDefine(src, file, m[2]!, depth + 1);
    rest = rest.slice(m[0].length);
  }
  return out;
}
/** Un tableau initialise par designation : `NOM[...] = { [CLE] = "mot", ... };` -> { CLE: mot }. */
function designated(src: string, file: string, name: string): Map<string, string> {
  const m = new RegExp(`\\b${name}\\s*\\[[^\\]]*\\]\\s*=\\s*\\{([\\s\\S]*?)\\};`).exec(src);
  if (!m) throw new Error(`${file} : tableau ${name} introuvable`);
  const out = new Map<string, string>();
  for (const e of m[1]!.matchAll(/\[(\w+)\]\s*=\s*(?:"([^"\\]*)"|NULL)/g)) out.set(e[1]!, e[2] ?? "");
  if (!out.size) throw new Error(`${file} : tableau ${name} vide`);
  return out;
}
/** Les membres d'un `typedef enum { ... } nom;`, avec leur valeur (explicite, ou la precedente plus un). */
function enumMembers(src: string, file: string, name: string): [string, number][] {
  const m = new RegExp(`typedef\\s+enum\\s*\\{([^{}]*)\\}\\s*${name}\\s*;`).exec(src);
  if (!m) throw new Error(`${file} : enum ${name} introuvable`);
  const body = m[1]!.replace(/\/\*[\s\S]*?\*\//g, "");
  let next = 0;
  return body.split(",").map((s) => s.trim()).filter(Boolean).map((e) => {
    const x = /^([A-Z_][A-Z0-9_]*)(?:\s*=\s*(-?\d+))?$/.exec(e);
    if (!x) throw new Error(`${file} : membre illisible dans ${name} (${e})`);
    const v = x[2] !== undefined ? Number(x[2]) : next;
    next = v + 1;
    return [x[1]!, v];
  });
}
/** La cle du type de profiles.json qui porte ce numero legacy (types.<cle>.legacy.code), undefined si aucun. */
function legacyTypeKey(json: string, file: string, code: number): string | undefined {
  let doc: unknown;
  try { doc = JSON.parse(json); } catch { throw new Error(`${file} : JSON illisible`); }
  const types = typeof doc === "object" && doc !== null && "types" in doc ? doc.types : undefined;
  if (typeof types !== "object" || types === null) throw new Error(`${file} : pas de types`);
  for (const [key, t] of Object.entries(types)) {
    const legacy: unknown = typeof t === "object" && t !== null && "legacy" in t ? t.legacy : undefined;
    if (typeof legacy === "object" && legacy !== null && "code" in legacy && legacy.code === code) return key;
  }
  return undefined;
}
/** SCHED_TARGET_CENTRAL_MIXED -> centralMixed (prefixe retire). */
const camel = (cName: string, prefix: string): string =>
  cName.slice(prefix.length).toLowerCase().replace(/_([a-z])/g, (_, c: string) => c.toUpperCase());

/** Identifiants C du firmware dont le generateur depend : declares ici une fois, chacun avec son role. */
export const C_NAME = {
  /** sentinelle de sched_action_t (nombre d'ordres), qui n'est pas un ordre */
  actionCount: "SCHED_ACTION_COUNT",
  /** prefixes retires pour nommer un ordre ou une nature de cible (SCHED_POS -> pos, SCHED_TARGET_ZONE -> zone) */
  actionPrefix: "SCHED_",
  targetKindPrefix: "SCHED_TARGET_",
  /** le type qu'une horaire peut viser : shutters.c compare le type d'une cible a celui de ce numero legacy (catalog.h),
   *  que profiles.json donne a un type (types.<cle>.legacy.code) */
  shutterLegacy: "CATALOG_LEGACY_SHUTTER",
  centralRole: "COVER_ROLE_CENTRAL",
  zoneRole: "COVER_ROLE_ZONE",
} as const;

/** Ce que le plugin lit du firmware, verifie : chaque ordre a son mot et son libelle, chaque sujet existe. */
export function schedOf(s: SchedSources) {
  const H = "sched.h", TH = "sched_text.h", TC = "sched_text.c", TK = "sched_task.c", CA = "cover_attrs.c", CH = "catalog.h", PJ = "web/profiles.json";
  const actions = enumMembers(s[H], H, "sched_action_t").filter(([n]) => n !== C_NAME.actionCount);
  const words = designated(s[TK], TK, "ACTION_CMD"), texts = designated(s[TC], TC, "SCHED_ACTION_TXT");
  const action: Record<string, string> = {}, actionText: Record<string, string> = {};
  for (const [n] of actions) {
    const w = words.get(n), t = texts.get(n);
    if (!w || !t) throw new Error(`ordre ${n} : mot (${TK} ACTION_CMD) ou libelle (${TC} SCHED_ACTION_TXT) absent`);
    action[camel(n, C_NAME.actionPrefix)] = w;
    actionText[camel(n, C_NAME.actionPrefix)] = t;
  }
  const targetKind = Object.fromEntries(enumMembers(s[H], H, "sched_target_kind_t").map(([n, v]) => [camel(n, C_NAME.targetKindPrefix), v]));
  const roles = designated(s[CA], CA, "COVER_ROLE_NAMES");
  // la regle du firmware : une cible est un volet si son type est celui du numero legacy CATALOG_LEGACY_SHUTTER
  // (shutters.c, shutters_target_kind), c'est-a-dire la cle du type de profiles.json qui porte ce numero
  const shutterCode = intDefine(s[CH], CH, C_NAME.shutterLegacy);
  const shutterType = legacyTypeKey(s[PJ], PJ, shutterCode);
  const central = roles.get(C_NAME.centralRole), zone = roles.get(C_NAME.zoneRole);
  if (!shutterType) throw new Error(`${PJ} : aucun type ne porte le numero legacy ${shutterCode} (${CH} ${C_NAME.shutterLegacy})`);
  if (!central || !zone) throw new Error(`${CA} : nom des roles centrale et zone absent`);
  return {
    max: intDefine(s[H], H, "SCHED_MAX"),
    positionMax: intDefine(s[H], H, "SCHED_POS_MAX"),
    jitterMin: intDefine(s[H], H, "SCHED_JITTER_MIN"),
    jitterMax: intDefine(s[H], H, "SCHED_JITTER_MAX"),
    listPayloadMax: intDefine(s[H], H, "SCHED_STATUS_JSON_MAX"),
    generationField: strDefine(s[H], H, "SCHED_JSON_GENERATION"),
    action, actionText, targetKind,
    topic: {
      state: strDefine(s[TH], TH, "SCHED_TOPIC_STATE"),
      list: strDefine(s[TH], TH, "SCHED_TOPIC_LIST"),
      set: strDefine(s[TH], TH, "SCHED_TOPIC_SET"),
      refused: strDefine(s[TH], TH, "SCHED_TOPIC_REFUSED"),
      presenceSet: strDefine(s[TH], TH, "SCHED_TOPIC_PRESENCE_SET"),
      program: strDefine(s[TH], TH, "SCHED_TOPIC_PROGRAM"),
      programSetSuffix: strDefine(s[TH], TH, "SCHED_PROGRAM_SET_SUFFIX"),
    },
    switchWord: { on: strDefine(s[TH], TH, "SCHED_SWITCH_ON"), off: strDefine(s[TH], TH, "SCHED_SWITCH_OFF") },
    shutterType,
    role: { central, zone },
  };
}

export function readSchedSources(dir: string): SchedSources {
  const r = (f: (typeof SCHED_SOURCES)[number]): string => readFileSync(join(dir, f), "utf8");
  return {
    "sched.h": r("sched.h"), "sched_text.h": r("sched_text.h"), "sched_text.c": r("sched_text.c"), "sched_task.c": r("sched_task.c"),
    "cover_attrs.c": r("cover_attrs.c"), "catalog.h": r("catalog.h"), "web/profiles.json": r("web/profiles.json"),
  };
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
  const d = schedOf(readSchedSources(MAIN));
  const c = (v: unknown): string => `${JSON.stringify(v)} as const`;
  writeFileSync(OUT, `// ENGENDRE par scripts/gen-sched.ts depuis les sources C du firmware (firmware/main) : ne pas editer.
/** Nombre maximal de programmes (sched.h SCHED_MAX). */
export const SCHED_MAX = ${d.max};
/** Position la plus fermee, en % de fermeture (sched.h SCHED_POS_MAX). */
export const SCHED_POS_MAX = ${d.positionMax};
/** Bornes de l'ecart de la simulation de presence, en minutes (sched.h SCHED_JITTER_MIN, SCHED_JITTER_MAX). */
export const SCHED_JITTER = { min: ${d.jitterMin}, max: ${d.jitterMax} } as const;
/** Plus long message que le boitier recoit sur sched/set, en octets (sched.h SCHED_STATUS_JSON_MAX = MQTT_RX_MAX). */
export const SCHED_LIST_PAYLOAD_MAX = ${d.listPayloadMax};
/** Champ de la generation de la liste, dans sched/state, sched/list et sched/set (sched.h SCHED_JSON_GENERATION). */
export const SCHED_GENERATION_FIELD = ${JSON.stringify(d.generationField)};
/** Mot de chaque ordre dans le JSON des horaires (sched_task.c ACTION_CMD), par membre de sched_action_t. */
export const SCHED_ACTION = ${c(d.action)};
/** Verbe de chaque ordre, tel que le boitier l'ecrit (sched_text.c SCHED_ACTION_TXT). */
export const SCHED_ACTION_TEXT = ${c(d.actionText)};
/** Nature d'une cible, champ cible_type de la liste (sched.h sched_target_kind_t). */
export const SCHED_TARGET_KIND = ${c(d.targetKind)};
/** Sujets des horaires, sous la racine du boitier (sched_text.h SCHED_TOPIC_*). */
export const SCHED_TOPIC = ${c(d.topic)};
/** Charges d'un interrupteur (sched_text.h SCHED_SWITCH_ON, SCHED_SWITCH_OFF). */
export const SCHED_SWITCH = ${c(d.switchWord)};
/** Le type d'appareil qu'une horaire peut viser (profiles.json, le type au numero legacy catalog.h CATALOG_LEGACY_SHUTTER). */
export const SHUTTER_TYPE = ${JSON.stringify(d.shutterType)};
/** Roles publies dans la description d'un appareil (cover_attrs.c COVER_ROLE_NAMES). */
export const DEVICE_ROLE = ${c(d.role)};
`);
  console.log(`horaires : ${d.max} programmes au plus, ${Object.keys(d.action).length} ordres -> ${OUT}`);
}
