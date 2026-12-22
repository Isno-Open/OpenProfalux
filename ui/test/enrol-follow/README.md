# Essais de l'écran d'enrôlement : la télécommande d'origine

Ce que l'écran d'enrôlement dit de la télécommande d'origine, pendant la session (celle que le boîtier a
entendue, les commandes qui manquent) et après l'enregistrement (associée, à compléter, à choisir parmi
plusieurs, absente). Le boîtier décide (`firmware/main/enrol_remote.c`, banc `firmware/test/enrol-remote`) ;
l'interface affiche.

- `ui/src/lib/enrolFollow.test.ts` : les essais (vitest) de `enrolFollow.ts` et `moves.ts`, sur les réponses
  du firmware. `npm test` dans `ui/`.
- `check_wiring.py` : l'écran les appelle bien (la réponse de l'enregistrement est lue, la session affichée,
  « Compléter le suivi » et le choix associent).
- `mutations.sh` : chaque défaut injecté dans une copie de `ui/src` doit faire échouer les essais ou le
  contrôle, dont l'appel retiré de l'enregistrement.

```bash
cd ui && npm ci && npm test && test/enrol-follow/mutations.sh
```
