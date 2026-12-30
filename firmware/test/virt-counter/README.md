# Banc de test du compteur des télécommandes virtuelles

Teste `virt_counter.c`, compilé **tel quel**, sur PC. Une télécommande virtuelle (KeeLoq pour Profalux,
code roulant pour Somfy RTS) avance son compteur à chaque ordre, et le moteur retient le dernier reçu.
Restaurer une sauvegarde reprenait le compteur de la sauvegarde : s'il avait servi depuis, le boîtier
émettait des compteurs déjà vus, que le moteur ignore. On garde maintenant le plus avancé des deux, comme
la table d'enrôlement le fait déjà (`cnt_ahead` dans `pfx_enrol.c`), modulo 2^16.

```bash
bash run.sh
```

| Test | Attendu |
|---|---|
| T0-T2 | un pas d'avance, un pas de retard, égal |
| T3-T4 | le passage à 0 après 65535 |
| T5-T6 | demi-tour moins un pas en avance, demi-tour exact non (même règle que `cnt_ahead`) |
| T7-T11 | à la restauration : sauvegarde plus ancienne, plus récente, égale, passage à 0 d'un côté ou de l'autre |

Le banc détecte chaque règle cassée exprès : comparaison sans le modulo, égal compté en avance, demi-tour
compté en avance, garde inversée.

Le même compteur se partage entre boîtiers par le broker (`docs/PLUSIEURS-BOITIERS.md`). `check_wiring.py` lit le
firmware et vérifie qu'à la connexion il republie les compteurs que le broker a perdus ou qu'il a en retard, et
`run.sh` casse chaque branchement pour vérifier que le contrôle le voit.
