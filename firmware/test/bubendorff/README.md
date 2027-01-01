# Banc du codec Bubendorff

Teste `bubendorff.c` **tel quel**, sur PC : un simple compilateur C suffit.

```bash
firmware/test/bubendorff/run.sh         # codec, puis branchement dans le firmware
firmware/test/bubendorff/mutations.sh   # chaque défaut injecté doit faire échouer le banc
```

| Essai | Ce qui est vérifié |
|---|---|
| T1 | Trames comparées à des vecteurs calculés par un modèle Python indépendant : code tournant, mot de compteur, commande, somme de contrôle, retour au début du cycle |
| T2 | Suite des compteurs, dont le saut de 0 à 2 après la présentation |
| T3 | Envoi complet, unité par unité : silence, porteuse, bit de départ, polarité, remplissage |
| Branchement | Même porteuse que `profiles.json`, ordres et enrôlement branchés, compteur enregistré avant l'émission, graine absente du statut et du journal |

Les identités et les graines des vecteurs sont arbitraires.

**Ce que le banc ne prouve pas** : qu'un volet obéisse ou s'enrôle. Voir [docs/BUBENDORFF.md](../../../docs/BUBENDORFF.md).
