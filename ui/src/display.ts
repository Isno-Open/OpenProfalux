// Preferences d'affichage gardees dans ce navigateur, comme la langue et le theme : rien ne part au boitier.
import { ref } from 'vue';
import { POSITION_LAYOUT_STORAGE_KEY, type PositionLayout } from './domain';
import { layoutOf } from './lib/positionLayout';

function stored(): string | null {
  try { return localStorage.getItem(POSITION_LAYOUT_STORAGE_KEY); } catch { return null; }   // navigation privee
}

/* Le dessin de la position des volets, la barre par defaut (layoutOf). */
export const positionLayout = ref<PositionLayout>(layoutOf(stored()));

export function setPositionLayout(next: PositionLayout): void {
  positionLayout.value = next;
  try { localStorage.setItem(POSITION_LAYOUT_STORAGE_KEY, next); } catch { /* navigation privee */ }
}
