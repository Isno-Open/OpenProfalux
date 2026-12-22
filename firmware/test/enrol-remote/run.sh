#!/usr/bin/env bash
# Banc enrol_remote : l'unite pure (gcc + AddressSanitizer), puis le cablage dans le firmware.
#   firmware/test/enrol-remote/run.sh [racine firmware/main]   (par defaut : ../../main)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
main="${1:-$here/../../main}"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fsanitize=address -g \
   -I "$here/main" -I "$main" "$here/main/test_main.c" "$main/enrol_remote.c" "$main/pfx_buttons.c" \
   -o "$out/enrol_remote_host_test"
"$out/enrol_remote_host_test"
python3 "$here/check_wiring.py" "$main"
