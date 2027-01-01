#!/usr/bin/env bash
# Banc du codec Bubendorff, sur une racine de depot (le vrai, ou une copie mutee). Un compilateur C suffit.
#
#   firmware/test/bubendorff/run.sh [racine]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "${1:-$here/../../..}" && pwd)"
main="$root/firmware/main"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -g \
   -I "$main" "$here/main/test_main.c" "$main/bubendorff.c" -o "$work/bubendorff_host_test"
"$work/bubendorff_host_test"
python3 "$here/check_wiring.py" "$main"
