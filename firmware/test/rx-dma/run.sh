#!/usr/bin/env bash
# Banc du decoupage DMA de l'ecoute, sur une racine de depot (le vrai, ou une copie mutee).
#
#   firmware/test/rx-dma/run.sh [racine]        dans l'image espressif/idf:v6.1 (IDF_PATH)
#
# 1. engendre rx_frames.h depuis profiles.json, comme la construction du firmware ;
# 2. compile le banc sur rx_dma.h, avec DMA_DESCRIPTOR_BUFFER_MAX_SIZE lu dans l'en-tete de l'IDF
#    (hal/dma_types.h ne se compile pas sur un hote 64 bits : ses static_assert supposent des
#    pointeurs de 32 bits), et le lance : decoupage exact de l'IDF pour chaque alignement ;
# 3. check_gen.py : le generateur et la declaration des trames ;
# 4. check_wiring.py : la capture appelle bien ce decoupage.
# Rend 1 au premier echec.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "${1:-$here/../../..}" && pwd)"
[ -n "${IDF_PATH:-}" ] || { echo "IDF_PATH absent : lancer dans espressif/idf:v6.1"; exit 1; }
hdr="$IDF_PATH/components/esp_hal_dma/include/hal/dma_types.h"
dmax="$(sed -n 's/^#define DMA_DESCRIPTOR_BUFFER_MAX_SIZE *(\([0-9]*\)).*/\1/p' "$hdr")"
[ -n "$dmax" ] || { echo "DMA_DESCRIPTOR_BUFFER_MAX_SIZE introuvable dans $hdr : banc a mettre a jour"; exit 1; }

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
python3 "$root/tools/gen_rx_frames.py" "$root/firmware/main/web/profiles.json" "$root/boards/isno-super.json" "$work/rx_frames.h"
cc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -g \
   -DDMA_DESCRIPTOR_BUFFER_MAX_SIZE="$dmax" -I "$root/firmware/main" -I "$work" \
   "$here/main/test_main.c" -o "$work/rx_dma_host_test"
"$work/rx_dma_host_test"
python3 "$here/check_gen.py" "$root"
python3 "$here/check_wiring.py" "$root/firmware/main"
