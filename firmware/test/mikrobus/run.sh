#!/bin/bash
# Le mikroBUS engendre depuis la declaration de la carte, puis les temoins.
set -euo pipefail
cd "$(dirname "$0")"
gen=../../../tools/gen_board.py
work=$(mktemp -d); trap 'rm -r "$work"' EXIT
python3 check_gen.py
mutate() {
  sed "$1" $gen > "$work/gen_board.py"
  if cmp -s $gen "$work/gen_board.py"; then echo "MUTATION NON APPLIQUEE : $2"; exit 1; fi
  if python3 check_gen.py "$work/gen_board.py" > /dev/null 2>&1; then echo "SURVIT : $2"; exit 1; fi
}
mutate 's/^    host = MIKROBUS_SPI_HOST_BY_MCU.get(d.get("mcu"))$/    host = "SPI3_HOST"/' "une puce sans second bus SPI"
mutate 's/^        if mb\[p\] in used:$/        if False:/' "un GPIO deja pris"
mutate 's/^    if len(set(pins)) != len(pins):$/    if False:/' "deux broches sur le meme GPIO"
mutate 's/BOARD_HAS_MIKROBUS   1/BOARD_HAS_MIKROBUS   0/' "une carte qui perd son mikroBUS"
echo "mikroBUS : 4 mutations"
