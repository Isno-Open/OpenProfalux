# Banc de test de la reprise du WiFi du launcher

Teste `launcher_wifi.c`, compilé **tel quel**, sur la **vraie bibliothèque NVS d'ESP-IDF**
avec une partition émulée sur PC (cible `linux`). Aucun matériel requis.

Sur une carte ISNO, le launcher dépose le WiFi du client dans l'espace NVS `isno_wifi`
avant de lancer OpenProfalux. Le boîtier le reprend s'il n'a aucun réseau à lui.

## Lancer

Depuis la racine du dépôt :

```bash
docker run --rm -v "$PWD/firmware:/project/firmware" \
  -w /project/firmware/test/launcher-wifi espressif/idf:v6.1 \
  bash -c "idf.py --preview set-target linux && idf.py build && ./build/launcher_wifi_host_test.elf"
```

## Ce qui est vérifié

| Test | Attendu |
|---|---|
| T1 | carte sans launcher : rien n'est repris ni écrit |
| T2 | réseau déposé, boîtier sans réseau : repris et rangé dans le réglage du boîtier |
| T3 | le boîtier a déjà son réseau : il prime, rien n'est écrasé |
| T4 | le dépôt disparaît après une reprise : le boîtier garde son réseau |
| T5 | réseau ouvert (clé vide) : repris |
| T6 | 32 et 64 caractères : repris entiers, jamais tronqués |
| T7 | hors bornes ou incomplet : refusé en entier, rien n'est écrit |
| T8 | reprise interrompue après la première écriture : il ne reste que la clé, le boîtier reprend le dépôt au démarrage suivant |
