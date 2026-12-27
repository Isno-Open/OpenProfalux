// Le dessin de la position des volets, garde dans le navigateur (display.ts) : relu au chargement de la page, la barre
// pour une valeur inconnue, et une navigation privee (localStorage qui refuse, ou absent) ne casse rien.
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import { POSITION_LAYOUT, POSITION_LAYOUT_STORAGE_KEY } from './domain';

const memory = new Map<string, string>();
const storage = {
  getItem: (key: string): string | null => memory.get(key) ?? null,
  setItem: (key: string, value: string): void => { memory.set(key, value); },
};
const refusing = {
  getItem: (): string | null => { throw new Error('refus du navigateur'); },
  setItem: (): void => { throw new Error('refus du navigateur'); },
};
/* Un nouveau chargement de la page : display.ts relit ce qui est garde. */
const load = async () => { vi.resetModules(); return import('./display'); };

beforeEach(() => { memory.clear(); });
afterEach(() => { vi.unstubAllGlobals(); });

describe('le dessin garde dans le navigateur', () => {
  it('rien de garde : la barre', async () => {
    vi.stubGlobal('localStorage', storage);
    expect((await load()).positionLayout.value).toBe(POSITION_LAYOUT.bar);
  });
  it('la fenetre gardee est relue au chargement', async () => {
    memory.set(POSITION_LAYOUT_STORAGE_KEY, POSITION_LAYOUT.window);
    vi.stubGlobal('localStorage', storage);
    expect((await load()).positionLayout.value).toBe(POSITION_LAYOUT.window);
  });
  it('une valeur inconnue : la barre', async () => {
    memory.set(POSITION_LAYOUT_STORAGE_KEY, 'vertical');
    vi.stubGlobal('localStorage', storage);
    expect((await load()).positionLayout.value).toBe(POSITION_LAYOUT.bar);
  });
  it('un choix change la page tout de suite, et se retrouve au chargement suivant', async () => {
    vi.stubGlobal('localStorage', storage);
    const page = await load();
    page.setPositionLayout(POSITION_LAYOUT.window);
    expect(page.positionLayout.value).toBe(POSITION_LAYOUT.window);
    expect(memory.get(POSITION_LAYOUT_STORAGE_KEY)).toBe(POSITION_LAYOUT.window);
    expect((await load()).positionLayout.value).toBe(POSITION_LAYOUT.window);
    page.setPositionLayout(POSITION_LAYOUT.bar);
    expect((await load()).positionLayout.value).toBe(POSITION_LAYOUT.bar);
  });
  it('navigation privee : la barre, et un choix change quand meme la page, sans erreur', async () => {
    vi.stubGlobal('localStorage', refusing);
    const page = await load();
    expect(page.positionLayout.value).toBe(POSITION_LAYOUT.bar);
    expect(() => page.setPositionLayout(POSITION_LAYOUT.window)).not.toThrow();
    expect(page.positionLayout.value).toBe(POSITION_LAYOUT.window);
  });
  it('sans localStorage du tout : la barre, sans erreur', async () => {
    vi.stubGlobal('localStorage', undefined);
    const page = await load();
    expect(page.positionLayout.value).toBe(POSITION_LAYOUT.bar);
    expect(() => page.setPositionLayout(POSITION_LAYOUT.window)).not.toThrow();
  });
});
