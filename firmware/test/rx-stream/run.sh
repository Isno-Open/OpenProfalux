#!/usr/bin/env bash
# Banc de l'ecoute continue, sur une racine de depot (le vrai, ou une copie mutee).
#
#   firmware/test/rx-stream/run.sh [racine]
#
# 1. compile rx_stream.c, keeloq_decode.c et rx_confirm.c tels quels avec le simulateur
#    (main/test_main.c), et le lance : appuis simules, captes ou non, regle #39 ;
# 2. check_wiring.py : cc1101.c et radio.c appellent l'ecoute continue comme il faut.
# Rend 1 au premier echec. Un simple compilateur C suffit (aucune dependance ESP-IDF).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "${1:-$here/../../..}" && pwd)"
main="$root/firmware/main"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -g \
   -I "$main" "$here/main/test_main.c" "$main/rx_stream.c" "$main/keeloq_decode.c" "$main/rx_confirm.c" \
   -o "$work/rx_stream_host_test"
"$work/rx_stream_host_test"
python3 "$here/check_wiring.py" "$main"
