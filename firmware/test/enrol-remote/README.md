# Banc de la télécommande d'origine à l'enrôlement

Teste `enrol_remote.c` (et `pfx_buttons.c`), compilés **tels quels**, sur PC. Pendant un enrôlement
Profalux, l'utilisateur manie sa vraie télécommande : un appui à la capture, puis les gestes de
validation. Le boîtier ne la rattachait pas au volet enregistré : appuyer dessus ne mettait pas à jour la
position, et l'écran n'affichait ni le nom du volet ni l'action. Constaté le 2026-12-21 sur un ATOM Lite :
4 volets enrôlés, tous sans télécommande, alors que 16 télécommandes avaient été captées.

La session retient les télécommandes entendues depuis la capture, et les commandes vues de chacune. À
l'enregistrement du volet, une seule télécommande entendue lui est associée par `shutters_attach_remote`
(la même association que « Associer à un volet ») ; plusieurs, l'interface propose le choix ; aucune,
elle dit comment l'associer plus tard.

## Lancer

```bash
firmware/test/enrol-remote/run.sh         # l'unité, puis le câblage (check_wiring.py)
firmware/test/enrol-remote/mutations.sh   # les témoins : chaque défaut injecté doit faire échouer run.sh
```

## Ce qui est vérifié

| Test | Scénario | Attendu |
|---|---|---|
| T0 | Trame hors session | Rien de retenu |
| T1 | Capture puis gestes R6 (▲ ▼ ■ ▲) | Associée, les trois commandes vues |
| T2 | Gestes sans arrêt | Associée, ■ manquant (l'écran propose de compléter) |
| T3 | Un voisin appuie pendant la session | Choix proposé, rien de deviné |
| T4 | Notre identité virtuelle entendue | Exclue |
| T5 | Bouton sans commande (apprentissage) | Ignoré |
| T6 | Recapture | La session d'avant est oubliée |
| T7 | Session laissée ouverte | Expire après `ER_SESSION_MS` |
| T8 | Plus de télécommandes que de places | Choix proposé |
| T9 | Session fermée | Rien |
| T10 | Noms de la décision, CSV borné | Valeurs du fil, pas de débordement |

## Le câblage

L'unité ne voit pas le firmware. `check_wiring.py` lit `web_ui.c` et `shutters.c` et refuse un
enregistrement qui n'appelle pas l'association, une association qui ne passe pas par
`shutters_attach_remote`, une capture qui n'ouvre pas la session ou dont la trame n'entre ni au journal RF
ni dans la session, une session sans observateur de l'écoute, une désélection qui ne la ferme pas, une
écoute qui ne transmet rien à l'observateur ou qui s'éteint malgré lui.

## Les témoins

`mutations.sh` injecte chaque défaut dans une copie de `firmware/main` et exige l'échec de `run.sh` :
l'appel de l'association retiré à l'enregistrement, l'écoute coupée dès l'enregistrement, l'écoute forcée sans échéance, l'association annoncée sans
`shutters_attach_remote`, la session jamais ouverte, l'observateur jamais posé, la trame de la capture
hors session ou hors journal, l'écoute qui ne transmet rien ou qui s'éteint, puis la règle elle-même
(plusieurs télécommandes associées au hasard, exclusion retirée, trames retenues hors session, session qui
n'expire jamais, recapture qui garde la session d'avant).

## Ce que le banc ne couvre pas

- La radio : l'écoute réelle des gestes se vérifie sur un boîtier.
- Les réponses JSON de `web_ui.c` : leur lecture par l'interface est éprouvée par
  `ui/src/lib/enrolFollow.test.ts`.
