import { describe, expect, it } from 'vitest';
import { REBOOT_MARGIN_MS, backFromLauncher, type LauncherReturn } from './domain';

/* La page ouverte juste apres le clic : la carte n'est pas encore partie. */
const STILL_THERE: LauncherReturn = { sawDown: false, before: '0.2.24', version: '0.2.24', bootBefore: 1000, bootNow: 1000 };

describe('le retour du launcher', () => {
  it('pas encore partie : on attend', () => expect(backFromLauncher(STILL_THERE)).toBe(false));
  it('la coupure a ete vue', () => expect(backFromLauncher({ ...STILL_THERE, sawDown: true })).toBe(true));
  it('telephone verrouille pendant l\'installation : la version a change', () =>
    expect(backFromLauncher({ ...STILL_THERE, version: '0.2.25' })).toBe(true));
  it('meme version, mais la carte a redemarre : la mise a jour a echoue', () =>
    expect(backFromLauncher({ ...STILL_THERE, bootNow: 1000 + REBOOT_MARGIN_MS + 1 })).toBe(true));
  it('l\'arrondi de l\'uptime n\'est pas un redemarrage', () =>
    expect(backFromLauncher({ ...STILL_THERE, bootNow: 1000 + REBOOT_MARGIN_MS })).toBe(false));
  it('version de depart inconnue : ce n\'est pas un changement', () =>
    expect(backFromLauncher({ ...STILL_THERE, before: undefined })).toBe(false));
});
