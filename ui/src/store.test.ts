// La relecture du statut quand le boitier ne repond plus (carte debranchee) : elle cherche presque en continu, le
// bandeau compte les essais, et tout repart seul des que le boitier repond. Retour d'un client, 23/12/2026.
import { afterEach, beforeEach, expect, test, vi } from 'vitest';

const status = vi.fn();
vi.mock('./api/index', () => ({ default: {
  status, session: async () => ({ protected: 0, authed: 1 }), profiles: async () => ({ types: {}, profils: [] }),
  radioDetails: async () => ({ radios: [] }), config: async () => ({}), otaStatus: async () => ({}),
} }));

/* Une carte sans courant : aucune reponse, jusqu'a l'abandon de la requete. */
const silent = (signal: AbortSignal): Promise<never> =>
  new Promise((_, reject) => { signal.addEventListener('abort', () => reject(new Error('abandon'))); });
const alive = async () => ({ uptime: 10, volets: [] });

beforeEach(() => { vi.useFakeTimers(); vi.stubGlobal('document', { hidden: false, addEventListener: () => {}, createElement: () => ({}) }); });
afterEach(() => { vi.useRealTimers(); vi.unstubAllGlobals(); });

test('boitier debranche : un essai toutes les 5 s au plus, comptes, puis reprise seule', async () => {
  status.mockImplementation(alive);
  const { start, state } = await import('./store');
  await start();
  expect(state.offline).toBe(false);

  status.mockImplementation(silent);
  await vi.advanceTimersByTimeAsync(15_000);
  expect(state.offline).toBe(true);
  const before = status.mock.calls.length, shown = state.failedTries;
  await vi.advanceTimersByTimeAsync(30_000);
  expect(status.mock.calls.length - before).toBeGreaterThanOrEqual(6);   // 4 s d'attente et 1 s de pause ; 5 avant la correction
  expect(state.failedTries).toBeGreaterThan(shown);

  status.mockImplementation(alive);
  await vi.advanceTimersByTimeAsync(5_000);
  expect(state.offline).toBe(false);
  expect(state.failedTries).toBe(0);
});
