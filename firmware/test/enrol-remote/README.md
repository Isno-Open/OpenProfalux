# Banc de la télécommande d'origine à l'enrôlement

Teste `enrol_remote.c` (et `pfx_buttons.c`), compilés **tels quels**, sur PC. Pendant un enrôlement
Profalux, l'utilisateur manie sa vraie télécommande : un appui à la capture, puis les gestes de
validation. Le boîtier ne la rattachait pas au volet enregistré : appuyer dessus ne mettait pas à jour la
position, et l'écran n'affichait ni le nom du volet ni l'action. Constaté le 2026-12-21 sur un ATOM Lite :
4 volets enrôlés, tous sans télécommande, alors que 16 télécommandes avaient été captées.

La session retient deux choses distinctes : la télécommande **captée** (l'identité du moteur, prise à la
porteuse de la session, parfois sur l'autre radio) et les télécommandes **entendues** par l'écoute
permanente, celle du suivi de position, avec les commandes vues de chacune. La trame de la capture ne compte
pas comme entendue : ce que la session entend est ce que le suivi entendra.

À l'enregistrement, la captée, seule entendue, est associée par `shutters_attach_remote` (la même
association que « Associer à un volet »). Toute autre situation (une autre entendue, même seule ; plusieurs ;
débordement) laisse le choix à l'utilisateur. Rien d'entendu : aucune association, l'écran dit pourquoi.

## Lancer

```bash
firmware/test/enrol-remote/run.sh         # l'unité, puis le câblage (check_wiring.py)
firmware/test/enrol-remote/mutations.sh   # les témoins : chaque défaut injecté doit faire échouer run.sh
```

## Ce qui est vérifié

| Test | Scénario | Attendu |
|---|---|---|
| T0 | Trame hors session | Rien de retenu |
| T1 | Capture puis gestes R6 entendus | La captée associée, trois commandes |
| T2 | Gestes sans arrêt | Associée, ■ manquant |
| T3 | Un voisin appuie aussi | Choix |
| T4 | Une seule entendue, pas la captée | Choix, rien d'office |
| T5 | Captée jamais entendue par l'écoute | Aucune |
| T6 | Captée ignorée par l'utilisateur | Pas associée |
| T7 | Notre identité virtuelle entendue | Exclue |
| T8 | Bouton sans commande | Ignoré |
| T9 | Recapture | La session d'avant oubliée |
| T10 | Session laissée ouverte | Expire, plus rien de décidé |
| T11 | Liste pleine | La captée retenue en priorité, choix |
| T12 | Session fermée | Rien |
| T13 | Noms de la décision, CSV borné | Constantes distinctes, pas de débordement |
| T14 | Commande lue par son nom | Le bon bouton, 0 pour un nom inconnu |

## Le câblage

L'unité ne voit pas le firmware. `check_wiring.py` lit `web_ui.c` et `shutters.c` et refuse notamment : un
enregistrement qui n'appelle pas l'association ou qui vise le nom demandé au lieu de l'identifiant créé ;
une association sans `shutters_attach_remote` ; une capture qui n'ouvre pas la session, ne dit pas quelle
télécommande est captée, ou compte sa trame comme entendue ; un observateur posé sans échéance ; une
échéance qui ne relit pas, sous le verrou, une échéance repoussée ; une écoute coupée dès l'enregistrement.

## Les témoins

`mutations.sh` injecte chaque défaut dans une copie de `firmware/main` et exige l'échec de `run.sh`, dont
l'appel de l'association retiré de l'enregistrement, une seule restante qui n'est pas la captée associée
d'office, l'exclusion retirée (captée ignorée), la captée perdue quand la liste déborde, une échéance
périmée qui coupe une session rouverte.

## Ce que le banc ne couvre pas

- La radio : l'écoute réelle des gestes se vérifie sur un boîtier.
- Les réponses JSON de `web_ui.c` : leur lecture par l'interface est éprouvée par
  `ui/src/lib/enrolFollow.test.ts`.
