#!/usr/bin/env bash
# Banc de la confirmation des trames, sur une racine de depot (le vrai, ou une copie mutee).
#
#   firmware/test/rx-confirm/run.sh [racine]
#
# 1. compile rx_confirm.c tel quel avec main/test_main.c, et le lance : paire (#39), trame
#    isolee d'une telecommande connue et sa mise en attente (#195) ;
# 2. check_wiring.py : radio.c et shutters.c appellent la decision comme il faut.
# Rend 1 au premier echec. Un simple cc et python3 suffisent (unite pure).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "${1:-$here/../../..}" && pwd)"
main="$root/firmware/main"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -g \
   -I "$main" "$here/main/test_main.c" "$main/rx_confirm.c" -o "$work/rx_confirm_host_test"
"$work/rx_confirm_host_test"
python3 "$here/check_wiring.py" "$main"
