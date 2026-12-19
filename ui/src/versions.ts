// Comparaison de versions du firmware : celle d'isno-ui (ui/shared/src/lib/versions.ts), commune aux interfaces
// ISNO. Une version de test (« 0.2.12-test9 ») y est plus ancienne que la version publiee (« 0.2.12 »).
import type { OtaStatus } from './api/types';
import { isNewer, withoutV } from '#isno-ui/lib/versions';

export { isNewer, withoutV };

/* Une mise a jour attend : le boitier a trouve une release plus recente, avec l'image de SA carte. */
export const updateAvailable = (st: OtaStatus | null): boolean => !!(st && st.latest_url && isNewer(st.latest, st.version));
