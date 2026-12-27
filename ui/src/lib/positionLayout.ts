// Le dessin de la position d'un volet, choisi dans ce navigateur (Systeme › Appareil › Affichage), et la position
// qu'un clic ou une touche y designe. Position en % de FERMETURE, comme le firmware la compte : 0 = ouvert (en haut),
// 100 = ferme (en bas).
import { POSITION_LAYOUT, type PositionLayout } from '../domain';

export const POSITION_LAYOUTS: readonly PositionLayout[] = Object.values(POSITION_LAYOUT);

/* Le choix garde dans le navigateur, sinon la barre : une valeur absente ou inconnue (abimee, venue d'une autre
   version) laisse l'affichage par defaut. */
export const layoutOf = (saved: string | null): PositionLayout => POSITION_LAYOUTS.find(l => l === saved) ?? POSITION_LAYOUT.bar;

const clamp = (position: number): number => Math.max(0, Math.min(100, position));

/* Position designee par un clic : sa distance au debut de la jauge (bord gauche de la barre, haut de la vitre), sur la
   longueur de la jauge, arrondie et bornee (un clic sur le cadre de la fenetre tombe hors de la vitre). Une jauge sans
   taille ne designe rien : null, plutot qu'un NaN envoye au boitier. */
export function positionAt(offset: number, length: number): number | null {
  if (!(length > 0) || !Number.isFinite(offset)) return null;
  return clamp(Math.round((100 * offset) / length));
}

/* Touches du clavier (KeyboardEvent.key) qui deplacent la position. */
export const STEP_KEY = { right: 'ArrowRight', left: 'ArrowLeft', down: 'ArrowDown', up: 'ArrowUp' } as const;
const STEP = 10;
/* Droite et gauche sur la barre (la partie fermee grandit vers la droite), bas et haut sur la fenetre : le tablier suit
   la fleche, bas ferme. C'est l'inverse d'un curseur vertical ordinaire, ou haut fait monter la valeur, mais la valeur
   est ici la fermeture, et le tablier qui monterait sous une fleche vers le bas tromperait. Une Map : la touche est un
   nom libre, un objet ordinaire repondrait aussi a « toString ». */
const STEPS = {
  [POSITION_LAYOUT.bar]: new Map<string, number>([[STEP_KEY.right, STEP], [STEP_KEY.left, -STEP]]),
  [POSITION_LAYOUT.window]: new Map<string, number>([[STEP_KEY.down, STEP], [STEP_KEY.up, -STEP]]),
} satisfies Record<PositionLayout, ReadonlyMap<string, number>>;

/* La position apres une touche, ou null si la touche ne deplace rien sur ce dessin. */
export function stepped(position: number, key: string, layout: PositionLayout): number | null {
  const step = STEPS[layout].get(key);
  return step === undefined ? null : clamp(position + step);
}
