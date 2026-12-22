// Les textes de profiles.json dans la langue choisie. Le francais est a sa place dans le fichier, l'anglais dans le
// bloc « en » de chaque entree : la meme convention que lisait deja le plugin cloud (cloud-plugin/scripts/gen-kinds.ts).
// Un texte sans anglais reste en francais ; i18n.test.ts refuse un profiles.json qui en laisserait un.
import type { Profile, Profiles, RoleEntry, TypeEntry } from '../api/types';
import { LANG, type Lang } from '../domain';

const roleOf = (role: RoleEntry): RoleEntry => ({ ...role, ...role.en });
const profileOf = (profile: Profile): Profile => ({ ...profile, ...profile.en, io: profile.io && { ...profile.io, ...profile.io.en } });
const typeOf = (type: TypeEntry): TypeEntry => ({ ...type, ...type.en, capture: type.capture?.map(c => ({ ...c, ...c.en })) });

/* En francais, le fichier tel qu'il est lu. */
export function localizedProfiles(doc: Profiles, lang: Lang): Profiles {
  if (lang === LANG.fr) return doc;
  const { central, zone } = doc.roles ?? {};
  return {
    ...doc,
    types: Object.fromEntries(Object.entries(doc.types).map(([key, type]) => [key, typeOf(type)])),
    profils: doc.profils.map(profileOf),
    roles: doc.roles && { ...doc.roles, central: central && roleOf(central), zone: zone && roleOf(zone) },
  };
}
