// La langue de l'interface : francais, english. La page est ecrite en francais, le francais est la cle :
// t('Enregistrer') rend la traduction de la langue choisie. Le noyau est dans core.ts, les textes dans dict.ts.
// Voir docs/TRADUCTION.md.
//
// Le choix est garde dans le navigateur (rien n'est stocke dans le boitier). Changer de langue se voit aussitot :
// i18n est reactif, et les textes des composants d'isno-ui suivent (setUiTexts).
import { setUiTexts, uiTexts, type UiTexts } from '#isno-ui/texts';
import { FALLBACK_LANG, LANG, LANG_STORAGE_KEY, LOCALE, type Lang } from '../domain';
import { createI18n } from './core';
import { DICT, FIRMWARE_NESTED, FIRMWARE_TEXTS, UI_TEXTS, type Message } from './dict';

export const LANGS: readonly Lang[] = Object.values(LANG);

/* Les textes francais d'isno-ui, tels qu'il les declare : rendus au retour au francais. */
const FRENCH_UI_TEXTS: UiTexts = { ...uiTexts };

export const { i18n, t, firmwareText, locale, setLang, startI18n } = createI18n<Lang, typeof LANG.fr, Message>({
  source: LANG.fr,
  langs: LANGS,
  fallback: FALLBACK_LANG,
  columns: { [LANG.en]: 0 },
  locales: LOCALE,
  storageKey: LANG_STORAGE_KEY,
  dict: DICT,
  firmware: FIRMWARE_TEXTS,
  nested: FIRMWARE_NESTED,
  onApply: lang => setUiTexts(lang === LANG.fr ? FRENCH_UI_TEXTS : UI_TEXTS[lang]),
});

/* Un nombre ecrit avec un point, a la facon de la langue : « 868.425 » se lit « 868,425 » en francais. */
export const decimal = (text: string): string => (i18n.lang === LANG.fr ? text.replace('.', ',') : text);

export type { Message };
