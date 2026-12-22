// Le noyau de la traduction : t(), firmwareText(), le choix de la langue et sa memoire. Rien ici n'est propre a
// OpenProfalux (ni textes, ni langues, ni cles) : tout arrive par createI18n, pour que ce fichier puisse monter tel
// quel dans isno-ui et servir aux autres interfaces.
//
// La page est ecrite dans une langue source, et le texte source est la cle : t('Enregistrer') rend la traduction de
// la langue choisie. Les cles sont TYPEES (les cles du dictionnaire) : une cle absente est une erreur de compilation.
import { shallowReactive } from 'vue';

/* Une ligne d'un dictionnaire : une traduction par langue, dans l'ordre de columns. */
export type Row = readonly string[];
export type Table = Readonly<Record<string, Row>>;

export interface I18nOptions<Lang extends string, Source extends Lang, Key extends string> {
  source: Source;                                              // la langue des cles
  langs: readonly Lang[];
  fallback: Lang;                                              // navigateur dans une langue que la page n'a pas
  columns: Readonly<Record<Exclude<Lang, Source>, number>>;    // la place de chaque langue dans une ligne
  locales: Readonly<Record<Lang, string>>;                     // dates et nombres
  storageKey: string;                                          // le choix, garde dans le navigateur (localStorage)
  dict: Readonly<Record<Key, Row>>;
  firmware: Table;                                             // textes composes par l'appareil
  nested: readonly string[];                                   // ceux dont une valeur est elle-meme un texte de l'appareil
  onApply?: (lang: Lang) => void;                              // ce qui suit la langue hors de t()
}

/* Les {0}, {1}... d'un texte remplaces par les valeurs. Une valeur absente laisse son repere : un oubli se voit. */
export const fill = (text: string, args: readonly (string | number)[]): string =>
  text.replace(/\{(\d+)\}/g, (mark, n: string) => String(args[Number(n)] ?? mark));

/* « programme {0} : heure invalide » -> l'expression qui le reconnait, et l'ordre de ses valeurs. */
const PLACEHOLDER = /\{(\d+)\}/;
const escapeRegExp = (s: string): string => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
function pattern(text: string, row: Row): { text: string; re: RegExp; order: number[]; row: Row } {
  const parts = text.split(PLACEHOLDER);   // texte, numero, texte, numero, texte...
  return {
    text,
    re: new RegExp(`^${parts.map((part, i) => (i % 2 ? '(.+?)' : escapeRegExp(part))).join('')}$`),
    order: parts.filter((_, i) => i % 2).map(Number),
    row,
  };
}

export function createI18n<Lang extends string, Source extends Lang, Key extends string>(options: I18nOptions<Lang, Source, Key>) {
  const { source, langs, fallback, columns, locales, storageKey, dict, firmware, nested, onApply } = options;
  const isLang = (value: string | null): value is Lang => value !== null && langs.some(l => l === value);
  const isTranslated = (lang: Lang): lang is Exclude<Lang, Source> => lang !== source;
  /* Le texte source, ou sa traduction dans la langue choisie. */
  const pick = (text: string, row: Row | undefined, lang: Lang): string => (isTranslated(lang) ? row?.[columns[lang]] : undefined) ?? text;

  function stored(): string | null {
    try { return localStorage.getItem(storageKey); } catch { return null; }   // navigation privee
  }
  /* Langue gardee, sinon celle du navigateur si la page l'a, sinon celle de repli. */
  function initialLang(): Lang {
    const saved = stored();
    if (isLang(saved)) return saved;
    const browser = navigator.language.slice(0, 2).toLowerCase();
    return isLang(browser) ? browser : fallback;
  }

  const i18n = shallowReactive<{ lang: Lang }>({ lang: initialLang() });

  function t(key: Key, ...args: (string | number)[]): string {
    return fill(pick(key, dict[key], i18n.lang), args);
  }

  /* Un texte compose par l'APPAREIL : il arrive dans la langue source, dans une chaine que la page ne choisit pas.
     Connu, il est traduit ; inconnu, il est rendu tel quel. Un modele avec {0} reconnait la valeur et la recopie : ce peut
     etre un nom donne par l'utilisateur. Seuls les modeles de nested (« programme {0} : {1} ») traduisent aussi la leur. */
  const patterns = Object.entries(firmware).filter(([text]) => PLACEHOLDER.test(text)).map(([text, row]) => pattern(text, row));
  function firmwareText(text: string): string {
    if (i18n.lang === source) return text;
    if (Object.hasOwn(firmware, text)) return pick(text, firmware[text], i18n.lang);
    for (const { text: model, re, order, row } of patterns) {
      const found = text.match(re);
      if (!found) continue;
      const args: string[] = [];
      const value = (raw: string): string => (nested.includes(model) ? firmwareText(raw) : raw);
      order.forEach((n, i) => { args[n] = value(found[i + 1] ?? ''); });
      return fill(pick(text, row, i18n.lang), args);
    }
    return text;
  }

  const locale = (): string => locales[i18n.lang];

  function apply(): void {
    document.documentElement.lang = i18n.lang;
    onApply?.(i18n.lang);
  }
  function setLang(lang: Lang): void {
    i18n.lang = lang;
    try { localStorage.setItem(storageKey, lang); } catch { /* navigation privee */ }
    apply();
  }
  /* Au demarrage : la langue retenue, appliquee a la page et a ce qui la suit. */
  const startI18n = (): void => apply();

  return { i18n, t, firmwareText, locale, setLang, startI18n };
}
