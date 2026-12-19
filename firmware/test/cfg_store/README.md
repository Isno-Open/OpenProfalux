# Banc de test de la persistance de la config

Teste `cfg_model.c` (sérialisation JSON des volets, listes des centrales) et
`cfg_store.c` (rangement en NVS), compilés **tels quels**, sur la **vraie bibliothèque NVS d'ESP-IDF** avec une partition
émulée sur PC (cible `linux`). Aucun matériel requis, quelques secondes d'exécution.

## Lancer

Depuis la racine du dépôt, avec l'image ESP-IDF officielle (celle de `Dockerfile.esp-idf`) :

```bash
docker run --rm -v "$PWD/firmware:/project/firmware" \
  -w /project/firmware/test/cfg_store espressif/idf:v6.1 \
  bash -c "idf.py --preview set-target linux && idf.py build && ./build/cfg_store_host_test.elf"
```

Ou, avec un ESP-IDF 6.1 installé sous Linux, les trois mêmes commandes depuis ce
dossier. Le programme renvoie 0 si tout passe, 1 sinon.

## Ce qui est vérifié

Le banc manipule de vrais volets (trames de 66 bits, centrale, télécommandes nommées),
sérialisés et relus par le code du firmware. L'état de départ reproduit l'occupation
d'une NVS de 16 Ko relevée sur un boîtier en usage réel : pile Wi-Fi, calibration radio,
réglages, 6 volets, 15 télécommandes, dataset de trames. Les contenus sont factices,
les tailles voisines de celles mesurées.

| Test | Scénario | Attendu |
|---|---|---|
| T0q | Fiches de ce firmware (portails et volets, avec ou sans profil, type égal ou non à celui du profil) relues par le lecteur des versions publiées (v0.2.21), recopié | Chaque portail relu en portail (`type` en nombre, jamais une clé en texte qui y devient NAN puis 0, donc volet) ; ce firmware relit le même type et le même profil |
| T0 | Export → import → export ; ancien export sans rang d'affichage ; volet en double ; zone et ses suiveurs | Config identique champ par champ ; `order` absent → -1 ; doublon ignoré ; suiveurs relus, `members` absent des volets qui n'en ont pas |
| T1 | Ancien format (une chaîne unique), dataset qui grossit | Le bug d'origine est reproduit : les sauvegardes échouent |
| T2 | Premier démarrage du nouveau firmware sur cette NVS | Migration réussie, chaque champ identique, anciennes clés effacées |
| T3 | 10 000 mouvements de volets | Aucun échec |
| T4 | Volets ajoutés jusqu'à saturation | Un refus laisse `nv` cohérent ; un ajout refusé n'est pas annoncé |
| T5 | Coupure de courant à **chaque** point d'écriture de la migration | Config toujours lisible et intacte ; migration terminée au démarrage suivant |
| T6 | Coupure à chaque point d'une sauvegarde ordinaire | Chaque volet a son ancienne ou sa nouvelle valeur, jamais autre chose |
| T7 | Coupure à chaque point de la suppression d'un volet | Aucun autre volet perdu ni altéré |
| T8 | Boîtier neuf ; document impossible à produire (mémoire) | `nv` n'annonce rien de plus |
| T9 | Retour à un ancien firmware qui modifie la config, puis mise à jour, pour 7 tailles de config, puis avec une coupure à chaque point | La config de l'ancien firmware fait foi, pas les clés par volet périmées |
| T10 | Même retour, mais l'ancien firmware n'a pu écrire qu'une config vide | Les volets des clés par volet sont conservés |
| T11 | Le fichier du dataset ne peut pas être écrit ; puis coupure de courant pendant son écriture | Config intacte, dataset gardé en NVS, jamais de fichier incomplet pris pour le dataset ; tout se termine au démarrage suivant |
| T12 | Centrale de 23 membres aux identifiants les plus longs ; limite de la liste ; parcours de listes piégées ; suppressions d'un volet placé avant une centrale et d'une centrale suivie d'une autre ; pire cas qu'une NVS de 16 Ko enregistre (17 volets enrôlés et leur centrale) ; même config dans l'ancien format | Tous les membres gardés, en mémoire, après export → import et après redémarrage ; 576 caractères acceptés, 577 refusés ; mêmes volets désignés que l'ancien parcours ; aucune liste perdue ni partagée ; l'ancien format ne pouvait pas l'enregistrer |
| T15 | Appareils à capture de rejeu (~2,3 Ko chacune) ajoutés sur la NVS d'un boîtier de terrain, captures en NVS puis en fichier ; 100 mouvements ; capture changée ; appareil supprimé ; coupure pendant l'écriture d'une capture ; capture relue ; fichier de capture illisible au démarrage ; dossier impossible à écrire | En fichier, beaucoup plus d'appareils tiennent (12 contre 1) ; le document NVS ne porte que le nom du fichier, l'export garde la capture en clair ; aucun mouvement ne réécrit de fichier, une capture changée réécrit le sien seulement ; le fichier d'un appareil supprimé part ; l'état d'avant se relit, capture comprise ; une capture relue ne tient en RAM que sa taille ; une capture illisible garde son fichier et son nom, et revient au démarrage suivant ; sans dossier, la capture reste en NVS et se relit |
| T16 | Longueur de l'export calculée appareil par appareil ; portails captés (300 impulsions) jusqu'au refus, avec la place de la table d'enrôlement | La longueur calculée est celle de l'export ; le boîtier refuse la capture qui ferait dépasser CFG_BACKUP_MAX (« sauvegarde pleine »), la capture refusée ne change rien, et aucune sauvegarde ne dépasse ce que la restauration accepte |
| T17 | Créneau d'émission de chaque commande pour un volet, un portail et un type inconnu | Volet : chaque commande par son bouton, `prog` refusée ; portail : ouvrir, stop et fermer par son bouton pas à pas ; type inconnu de ce catalogue : tout est refusé |
| T18 | Cycle pas à pas du portail lu dans le catalogue : appuis depuis le repos, en ouverture, en butée, arrêté en chemin ; cycle ouvre-ferme ; position du cycle enregistrée | Ouvre, stop, ferme, stop ; fermé, un appui ouvre ; en ouverture, fermer = 2 appuis ; en butée la carte saute le stop ; un ordre que le cycle ne permet pas est refusé ; la position du cycle se relit |

## Comment la coupure est simulée

La NVS écrit en flash par `esp_partition_write_raw` et `esp_partition_erase_range`. Le
banc les intercepte à l'édition de liens (`ld --wrap`) : au point choisi, l'écriture en
cours est tronquée, puis plus rien n'atteint la flash. Le « redémarrage » ferme et
rouvre la NVS, qui relit tout depuis la flash.

Pour le fichier du dataset, ce sont `fwrite`, `rename` et `remove` qui sont interceptés :
la moitié des octets arrive sur le disque, puis plus rien ne se fait.

## Ce que le banc exerce, et ce qu'il n'exerce pas

Le démarrage joué par le banc (`boot_sequence`) fait les mêmes appels que
`shutters_init()`, dans le même ordre : `cfg_model_load`, `cfg_frames_load`,
`cfg_store_finish_boot`. L'ordre des opérations de migration et la règle « n'effacer
l'ancien qu'après avoir écrit le nouveau » sont dans `cfg_store_finish_boot`, donc
testés tels quels. Comme le firmware, le banc réécrit à la migration **ce qui a été lu
en flash**.

Le banc est compilé avec AddressSanitizer : la liste des membres d'une centrale vit
sur le tas, et un accès hors limites, après libération ou une double libération
l'arrête net. Les fuites ne sont pas comptées (le banc jette ses exemplaires de config).

Le banc détecte bien un code faux. Vérifié en cassant le firmware de quinze façons, toutes
détectées :

| Mutation | Détectée par |
|---|---|
| `nv` écrit même après une erreur | T4, T8 |
| Ancienne clé effacée avant l'écriture de la nouvelle config | T5, T9 |
| Dataset effacé après la migration au lieu d'avant | T2 |
| Clés par volet toujours prioritaires sur l'ancienne clé | T9 |
| Ancienne clé toujours prioritaire | T10 |
| Type écrit en texte, ou omis pour un portail : volet après un retour OTA (vérifié le 2026-12-14 : 4 portails sur 4 relus en volet) | T0p, T0q |
| Sérialisation : un champ n'est plus écrit | T0, T4, T8 |
| Lecture : un champ lu au mauvais endroit | T0, T4, T8, T9 |
| Dataset déclaré rangé alors que le fichier n'a pas pu être écrit | T11 |
| Volet en double non ignoré à la lecture | T0, T7 |
| Fichier du dataset écrit directement sous son nom final | T11 |
| Liste des membres d'une centrale revenue à 384 octets | T12 |
| Liste trop longue coupée au lieu d'être refusée | T12 |
| Membre au nom trop long pris pour le volet qui commence pareil | T12 |
| Suppression : liste libérée sur le volet suivant | T12 |
| Suppression : place libérée qui désigne encore une liste | T12 |

Non couvert :

- SPIFFS lui-même : le fichier du dataset est écrit sur le disque du PC. Le passage
  NVS → fichier, renommage compris, a été vérifié à part sur un ATOM Lite.
- Le reste de `shutters.c` : apprentissage, pilotage, suivi de position.

## Autre taille de NVS

Le banc s'adapte à la taille déclarée dans `partitions.csv` (32 Ko au plus). Pour
essayer 32 Ko : `nvs` à `0x8000`, et décaler `phy_init` (`0x11000`) et `factory`
(`0x20000`).
