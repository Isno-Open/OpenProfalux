# Banc : mise à jour depuis Home Assistant

Signalé le 2026-12-02 par un utilisateur, puis reproduit sur un ATOM Lite : le bouton « Installer » de l'entité `update` de Home Assistant lançait bien le téléchargement, mais HA ne montrait rien pendant les quelque 40 s qu'il dure. Le boîtier ne publiait ni `in_progress` ni `update_percentage`. De plus, un clic arrivé avant la première vérification GitHub, dans la minute qui suit un démarrage, était ignoré en silence.

`ha_update.c` est pur. Il fournit :
- l'état publié ;
- la cadence de la progression, par pas de `HA_UPDATE_STEP_PCT` ;
- la décision prise sur un ordre « Installer ».

```sh
cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address -g \
   -I ../../main main/test_main.c ../../main/ha_update.c -o ha_update_host_test
./ha_update_host_test
python3 check_wiring.py     # le firmware s'en sert
```

`check_wiring.py` vérifie les appels :
- l'état publié passe par `ha_update_state_json` ;
- le suiveur est enregistré ;
- chaque morceau et chaque échec du téléchargement sont signalés ;
- l'ordre « Installer » passe par `ha_install_decide` ;
- la vérification GitHub installe ce qu'un clic attendait.

En CI, un témoin retire l'enregistrement du suiveur et exige que le contrôle échoue.
