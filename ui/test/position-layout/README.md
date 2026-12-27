# Essais du curseur des volets : horizontal ou vertical

Dans **Système › Appareil › Affichage**, « Curseur des volets » : horizontal (par défaut), une barre sous les boutons,
ou vertical, une fenêtre dont le tablier descend à côté des boutons. Dans le code, ces deux dessins s'appellent
`bar` et `window` (`POSITION_LAYOUT`). Le choix est gardé dans le navigateur, rien ne part au boîtier. Un clic ou une
flèche choisit la position, en % de fermeture comme le firmware la compte.

- `ui/src/lib/positionLayout.test.ts` : les essais (vitest) de `positionLayout.ts`, c'est-à-dire le choix relu (une
  valeur inconnue donne la barre), la position désignée par un clic (arrondie, bornée, rien pour une jauge sans
  taille) et celle que donne une flèche selon le dessin.
- `ui/src/display.test.ts` : le choix gardé dans `localStorage`, relu au chargement, et la navigation privée qui
  refuse l'écriture sans rien casser.
- `check_wiring.py` : les composants s'en servent bien. Le clic passe par `positionAt`, sur la vitre de la
  fenêtre ; les flèches passent par `stepped` ; la fenêtre ne s'affiche que sur une tuile qui montre une position,
  jamais sur un portail ; la carte « Affichage » garde le choix.
- `mutations.sh` : chaque défaut injecté dans une copie de `ui/src` doit faire échouer les essais ou le contrôle.

```bash
cd ui && npm ci && npm test && python3 test/position-layout/check_wiring.py && test/position-layout/mutations.sh
```
