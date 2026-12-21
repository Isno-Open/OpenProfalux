#!/usr/bin/env bash
# Banc des decodeurs de l'ecoute (rx_decoders.c), sur une racine de depot (le vrai, ou une copie mutee).
#
#   firmware/test/rx-decoders/run.sh [racine]
#
# Compile rx_decoders.c, keeloq_decode.c, somfy_rts.c et came_frame.c TELS QUELS avec le banc (aller-
# retour avec les encodeurs du depot), la forme de trame KeeLoq lue dans hardware_config.h (qui ne se
# compile pas sur PC). Un simple compilateur C suffit. Rend 1 au premier echec.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "${1:-$here/../../..}" && pwd)"
main="$root/firmware/main"
define() { sed -n "s/^#define $1 *\([0-9]*\).*/\1/p" "$main/hardware_config.h"; }
pre="$(define PROFALUX_PREAMBLE_ELEMENTS)"; hdr_us="$(define PROFALUX_HEADER_US)"
[ -n "$pre" ] && [ -n "$hdr_us" ] || { echo "forme de trame introuvable dans hardware_config.h : banc a mettre a jour"; exit 1; }
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -g \
   -DSIM_PREAMBLE_ELEMENTS="$pre" -DSIM_HEADER_US="$hdr_us" -I "$main" \
   "$here/main/test_main.c" "$main/rx_decoders.c" "$main/keeloq_decode.c" "$main/somfy_rts.c" "$main/came_frame.c" \
   -o "$work/rx_decoders_host_test"
"$work/rx_decoders_host_test"
