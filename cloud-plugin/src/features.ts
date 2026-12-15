// Fonctions du firmware OpenProfalux que le portail doit savoir absentes sur un boitier trop ancien, et la
// version qui les apporte. Declaration UNIQUE : la famille la passe au portail (features), une liste du boitier
// en exige une (requires), et read() dit pour chaque boitier, d'apres la version qu'il publie, s'il la gere.
// Le portail ne compare aucune version : c'est ici que se decide « ce boitier gere-t-il les horaires ? ».
//
// Une version qui n'est pas lisible ne gere RIEN : on ne propose pas un editeur qu'un firmware inconnu ne
// saurait peut-etre pas lire. Le portail le dit alors (« demande le firmware 0.2.21 ou plus recent »).
import type { FeatureDecl } from "../opencloudapp/server/src/family-contract.js";

/** Texte affiche : en francais, y compris dans le champ `en` que le contrat exige (comme schedule-list.ts). */
const fr = (text: string): { fr: string; en: string } => ({ fr: text, en: text });

/** Identifiants des fonctions, tels que le portail les connait (features, requires). */
export const FEATURE = { schedules: "schedules" } as const;
export type FeatureId = (typeof FEATURE)[keyof typeof FEATURE];

/** Chaque fonction, avec la version du firmware qui l'apporte. Une fonction de plus = une ligne ici ; un essai
 *  verifie que sa version n'est pas posterieure a celle du firmware (firmware/CMakeLists.txt, PROJECT_VER). */
export const FEATURES = [
  // programmes horaires dans le boitier, composes depuis le portail (sched/list, sched/set)
  { id: FEATURE.schedules, label: fr("Programmes horaires"), since: "0.2.21" },
] as const satisfies readonly (FeatureDecl & { id: FeatureId })[];

/** Une version du firmware : MAJEUR.MINEUR.CORRECTIF, numeriques. Le suffixe d'une build de test
 *  (« 0.2.21-test171 », « 0.2.16+cloud ») est ignore : une build de test de main porte deja ce que sa version
 *  annonce. */
export type Version = readonly [number, number, number];
const VERSION_RE = /^v?(\d+)\.(\d+)\.(\d+)(?:[-+].*)?$/;

/** La version lue, ou null si elle n'a pas la forme X.Y.Z. */
export function parseVersion(text: string): Version | null {
  const m = VERSION_RE.exec(text.trim());
  return m ? [Number(m[1]), Number(m[2]), Number(m[3])] : null;
}

/** `version` est-elle au moins `min` ? Comparaison numerique, champ par champ (0.2.10 apres 0.2.9). */
export function versionAtLeast(version: Version, min: Version): boolean {
  for (let i = 0; i < 3; i++) if (version[i] !== min[i]) return version[i]! > min[i]!;
  return true;
}

/** Ce que gere un boitier qui publie cette version : chaque fonction declaree, geree ou non. Version
 *  illisible : aucune (false partout, jamais « inconnu » : le portail montrerait un editeur vide). */
export function featuresOf(firmware: string): Readonly<Record<string, boolean>> {
  const v = parseVersion(firmware);
  return Object.fromEntries(FEATURES.map((f) => {
    const since = parseVersion(f.since);
    return [f.id, v !== null && since !== null && versionAtLeast(v, since)];
  }));
}
