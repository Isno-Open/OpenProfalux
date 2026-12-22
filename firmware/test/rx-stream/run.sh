#!/usr/bin/env bash
# Banc de l'ecoute continue, sur une racine de depot (le vrai, ou une copie mutee).
#
#   firmware/test/rx-stream/run.sh [racine]        dans l'image espressif/idf:v6.1 (IDF_PATH)
#
# 1. compile rx_stream.c, keeloq_decode.c et rx_confirm.c tels quels avec le simulateur
#    (main/test_main.c), et le lance : appuis simules, captes ou non, regle #39 ;
# 2. check_wiring.py : cc1101.c et radio.c appellent l'ecoute continue comme il faut.
# Rend 1 au premier echec. Dans l'image espressif/idf:v6.1 (IDF_PATH), comme le banc rx-dma.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "${1:-$here/../../..}" && pwd)"
main="$root/firmware/main"
[ -n "${IDF_PATH:-}" ] || { echo "IDF_PATH absent : lancer dans espressif/idf:v6.1"; exit 1; }
hdr="$IDF_PATH/components/esp_hal_dma/include/hal/dma_types.h"
dmax="$(sed -n 's/^#define DMA_DESCRIPTOR_BUFFER_MAX_SIZE *(\([0-9]*\)).*/\1/p' "$hdr")"
[ -n "$dmax" ] || { echo "DMA_DESCRIPTOR_BUFFER_MAX_SIZE introuvable dans $hdr : banc a mettre a jour"; exit 1; }
# Forme de la trame KeeLoq, lue la ou le firmware la declare (hardware_config.h ne se compile pas sur PC).
define() { sed -n "s/^#define $1 *\([0-9]*\).*/\1/p" "$main/hardware_config.h"; }
pre="$(define PROFALUX_PREAMBLE_ELEMENTS)"; hdr_us="$(define PROFALUX_HEADER_US)"
# Memoire d'un canal RMT du S3 (la radio 433 en prend un bloc, sans DMA) : soc_caps.h de l'IDF.
memw="$(sed -n 's/^#define SOC_RMT_MEM_WORDS_PER_CHANNEL *\([0-9]*\).*/\1/p' "$IDF_PATH/components/soc/esp32s3/include/soc/soc_caps.h")"
[ -n "$memw" ] || { echo "SOC_RMT_MEM_WORDS_PER_CHANNEL introuvable : banc a mettre a jour"; exit 1; }
[ -n "$pre" ] && [ -n "$hdr_us" ] || { echo "forme de trame introuvable dans hardware_config.h : banc a mettre a jour"; exit 1; }
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
python3 "$root/tools/gen_rx_frames.py" "$main/web/profiles.json" "$root/boards/isno-super.json" "$work/rx_frames.h"
cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -g \
   -DDMA_DESCRIPTOR_BUFFER_MAX_SIZE="$dmax" -DSIM_PREAMBLE_ELEMENTS="$pre" -DSIM_HEADER_US="$hdr_us" -DSIM_RMT_MEM_WORDS="$memw" \
   -I "$main" -I "$work" "$here/main/test_main.c" "$main/rx_stream.c" "$main/keeloq_decode.c" "$main/rx_confirm.c" "$main/rx_decoders.c" "$main/somfy_rts.c" "$main/came_frame.c" \
   -o "$work/rx_stream_host_test"
"$work/rx_stream_host_test"
python3 "$here/check_wiring.py" "$main"
