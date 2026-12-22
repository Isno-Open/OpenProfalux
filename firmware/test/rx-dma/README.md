# Banc du découpage DMA de l'écoute

Sur la Super (ESP32-S3), l'écoute capte GDO0 par le RMT avec le DMA. Avec le DMA, `mem_block_symbols` ne
réserve aucune mémoire RMT : il compte les descripteurs DMA, et le pilote (ESP-IDF v6.1) ne prévient le
firmware qu'à **chaque descripteur plein**, ou après 32 ms de silence. En 0.2.22, deux descripteurs de
512 symboles : une rafale Profalux (78 symboles par trame, une trame toutes les ~110 ms, 16 à 23 ms
entre trames) n'en remplissait jamais un dans une fenêtre d'écoute de 250 ms, et l'écoute ne recevait
plus rien (constaté le 2026-12-21 sur une Super v1.1).

Règle : une part DMA ne dépasse pas la plus courte trame que le catalogue des protocoles déclare.

- `firmware/main/web/profiles.json` : chaque profil reçu par l'écoute découpée (KeeLoq) déclare
  `rx.frame_symbols`, le nombre de symboles RMT de sa trame.
- `tools/gen_rx_frames.py` en prend le minimum et engendre `rx_frames.h` (`RX_FRAME_SYMBOLS_MIN`) à la
  configuration, à côté de `board_pins.h`. Il refuse un catalogue sans déclaration.
- `firmware/main/rx_dma.h` en déduit le nombre de descripteurs (puissance de deux) et le
  `mem_block_symbols` du canal, et **refuse de compiler** si la règle ne tient pas.

Le banc, dans l'image `espressif/idf:v6.1` :

    firmware/test/rx-dma/run.sh          # banc, générateur, câblage
    firmware/test/rx-dma/mutations.sh    # témoins : chaque mutation doit faire échouer run.sh

`run.sh` :

1. engendre `rx_frames.h` depuis le vrai catalogue ;
2. compile `main/test_main.c` sur `rx_dma.h`, avec `DMA_DESCRIPTOR_BUFFER_MAX_SIZE` lu dans
   `hal/dma_types.h` de l'IDF (cet en-tête ne se compile pas sur un hôte 64 bits), et rejoue pour
   chaque alignement de 1 à 64 octets le compte de descripteurs (`esp_dma_calculate_node_count`) et le
   partage du buffer (`rmt_receive`) ; le témoin intégré exige que le réglage de la 0.2.22 soit refusé ;
3. `check_gen.py` : le générateur retient le minimum et refuse les déclarations invalides ; chaque
   profil KeeLoq déclare la trame que l'encodeur émet (préambule de `hardware_config.h`, bits de
   `rx_confirm.h`) ;
4. `check_wiring.py` : `cc1101_capture_init` donne bien `RX_DMA_MEM_BLOCK_SYMBOLS` au canal DMA, sur le
   buffer que l'écoute reçoit en `en_partial_rx`, et aucun autre canal de réception n'est créé.

`mutations.sh` injecte, chacune dans une copie : l'ancien réglage (`mem_block_symbols = CAP_SYMBOLS`),
l'appel retiré, une trame déclarée de 12 symboles, un nombre de descripteurs figé, un `mem_block_symbols`
sous le compte voulu, un générateur qui retient le maximum, un profil KeeLoq sans déclaration.
