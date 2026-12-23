# Banc radio-modem

Vérifie ce que le CC1101 émet réellement pour chaque protocole géré : modulation, format de
paquet, débit, excursion, puissance (PATABLE).

Le boîtier a deux couches radio sur la même puce : l'OOK asynchrone (Profalux, Eveno, NeoSol,
Somfy RTS, CAME) et le 2-FSK de l'io-homecontrol (Somfy io, Velux io). Il passe de l'une à
l'autre en permanence. Un registre que l'une règle et que l'autre oublie reste en place, et la
trame part dans un mélange des deux, sans aucun message.

Le banc lit la liste des profils dans `main/web/profiles.json` (`gen_profiles.py`), applique à
une puce simulée la configuration de chaque profil par le chemin du firmware
(`radio_phy_apply`), puis relit les registres. Chaque profil est éprouvé sur une puce sortant
de reset, juste après l'autre couche radio, et après 50 allers-retours.

```sh
./run.sh
```

Le firmware fait la même vérification sur la vraie puce : avant chaque rafale io, au retour en
OOK, et à la demande par `GET /api/io/radio-check` (sans émission). Le verdict part dans la
trace persistante (`/api/io/trace`) et les compteurs dans `/api/diag` (`phy_checks`, `phy_bad`).

Les mutations qui doivent faire échouer le banc sont listées en tête de `main/test_main.c`.
