// Essais du dessin de la position des volets (positionLayout.ts) : le choix relu, la position qu'un clic designe, et
// celle qu'une touche donne. Position en % de fermeture : 0 = ouvert, 100 = ferme.
import { describe, expect, it } from 'vitest';
import { POSITION_LAYOUT } from '../domain';
import { POSITION_LAYOUTS, STEP_KEY, layoutOf, positionAt, stepped } from './positionLayout';

/* Touches qui ne deplacent rien, dont des noms qu'un objet ordinaire connaitrait. */
const OTHER_KEYS = ['Enter', ' ', 'Home', 'toString', 'constructor', '__proto__', ''];

describe('layoutOf, le choix garde dans le navigateur', () => {
  it('rend chaque dessin connu tel quel', () => {
    for (const layout of POSITION_LAYOUTS) expect(layoutOf(layout)).toBe(layout);
    expect(POSITION_LAYOUTS).toEqual([POSITION_LAYOUT.bar, POSITION_LAYOUT.window]);
  });
  it('rien de garde : la barre', () => {
    expect(layoutOf(null)).toBe(POSITION_LAYOUT.bar);
  });
  it('valeur inconnue ou abimee : la barre', () => {
    for (const saved of ['', 'vertical', 'Window', ' window', 'window ', 'null', '1']) expect(layoutOf(saved)).toBe(POSITION_LAYOUT.bar);
  });
});

describe('positionAt, la position designee par un clic', () => {
  it('du debut a la fin de la jauge : de 0 a 100', () => {
    expect(positionAt(0, 200)).toBe(0);
    expect(positionAt(50, 200)).toBe(25);
    expect(positionAt(130, 200)).toBe(65);
    expect(positionAt(200, 200)).toBe(100);
  });
  it('arrondie au pour cent', () => {
    expect(positionAt(0.9, 300)).toBe(0);
    expect(positionAt(1.5, 300)).toBe(1);
    expect(positionAt(149, 300)).toBe(50);
  });
  it('hors de la jauge (poignee de la barre qui deborde, cadre de la fenetre) : bornee a 0 ou 100', () => {
    expect(positionAt(-9, 200)).toBe(0);
    expect(positionAt(-2, 150)).toBe(0);
    expect(positionAt(209, 200)).toBe(100);
    expect(positionAt(152, 150)).toBe(100);
  });
  it('jauge sans taille ou mesure illisible : rien de designe', () => {
    expect(positionAt(10, 0)).toBeNull();
    expect(positionAt(0, 0)).toBeNull();
    expect(positionAt(10, -40)).toBeNull();
    expect(positionAt(10, Number.NaN)).toBeNull();
    expect(positionAt(Number.NaN, 200)).toBeNull();
    expect(positionAt(Number.POSITIVE_INFINITY, 200)).toBeNull();
  });
});

describe('stepped, la position apres une touche', () => {
  it('barre : droite ferme de 10, gauche ouvre de 10', () => {
    expect(stepped(40, STEP_KEY.right, POSITION_LAYOUT.bar)).toBe(50);
    expect(stepped(40, STEP_KEY.left, POSITION_LAYOUT.bar)).toBe(30);
  });
  it('fenetre : bas ferme de 10 (le tablier descend), haut ouvre de 10', () => {
    expect(stepped(40, STEP_KEY.down, POSITION_LAYOUT.window)).toBe(50);
    expect(stepped(40, STEP_KEY.up, POSITION_LAYOUT.window)).toBe(30);
  });
  it('butees : jamais sous 0 ni au-dessus de 100', () => {
    expect(stepped(95, STEP_KEY.right, POSITION_LAYOUT.bar)).toBe(100);
    expect(stepped(100, STEP_KEY.right, POSITION_LAYOUT.bar)).toBe(100);
    expect(stepped(4, STEP_KEY.left, POSITION_LAYOUT.bar)).toBe(0);
    expect(stepped(97, STEP_KEY.down, POSITION_LAYOUT.window)).toBe(100);
    expect(stepped(3, STEP_KEY.up, POSITION_LAYOUT.window)).toBe(0);
    expect(stepped(0, STEP_KEY.up, POSITION_LAYOUT.window)).toBe(0);
  });
  it('les touches de l\'autre dessin ne deplacent rien (la page defile comme avant)', () => {
    expect(stepped(40, STEP_KEY.up, POSITION_LAYOUT.bar)).toBeNull();
    expect(stepped(40, STEP_KEY.down, POSITION_LAYOUT.bar)).toBeNull();
    expect(stepped(40, STEP_KEY.right, POSITION_LAYOUT.window)).toBeNull();
    expect(stepped(40, STEP_KEY.left, POSITION_LAYOUT.window)).toBeNull();
  });
  it('une autre touche ne deplace rien', () => {
    for (const layout of POSITION_LAYOUTS) for (const key of OTHER_KEYS) expect(stepped(40, key, layout)).toBeNull();
  });
});
