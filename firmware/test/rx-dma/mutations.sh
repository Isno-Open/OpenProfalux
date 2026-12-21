#!/usr/bin/env bash
# Temoins de mutation du decoupage DMA de l'ecoute : chaque defaut est injecte dans une COPIE du
# depot, et run.sh doit ECHOUER dessus. Un controle qui ne sait pas echouer ne prouve rien. Rend 1
# si une mutation passe inapercue, ou si un motif n'est plus trouve (le temoin serait vide).
#
#   firmware/test/rx-dma/mutations.sh           dans l'image espressif/idf:v6.1 (IDF_PATH)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
fail=0

# Remplace exactement une occurrence de $2 par $3 dans le fichier $1 (copie), sinon echoue.
mutate() {
  python3 - "$1" "$2" "$3" <<'PY'
import sys
p, old, new = sys.argv[1:4]
s = open(p, encoding="utf-8").read()
if s.count(old) != 1:
    sys.exit(f"motif trouve {s.count(old)} fois dans {p} : temoin a mettre a jour\n  {old}")
open(p, "w", encoding="utf-8").write(s.replace(old, new))
PY
}

fresh() {   # une copie neuve de ce que le banc lit
  rm -rf "$work/r"; mkdir -p "$work/r/firmware" "$work/r/tools"
  cp -r "$root/firmware/main" "$work/r/firmware/main"
  cp "$root/tools/gen_rx_frames.py" "$work/r/tools/"; cp -r "$root/boards" "$work/r/boards"
}
bench() { "$here/run.sh" "$work/r" >/dev/null 2>&1; }

expect_fail() {
  if bench; then echo "FAIL temoin : $1, passe inapercu"; fail=1; else echo "ok   temoin : $1, vu"; fi
}

# La base doit passer, sinon les temoins ne prouvent rien.
fresh
if ! bench; then echo "FAIL : le banc echoue deja sur la copie non mutee"; exit 1; fi

# L'ancien code (0.2.22) : le canal recoit le buffer entier comme mem_block_symbols.
fresh; mutate "$work/r/firmware/main/cc1101.c" "    c.mem_block_symbols = RX_DMA_MEM_BLOCK_SYMBOLS;" "    c.mem_block_symbols = CAP_SYMBOLS;"
expect_fail "mem_block_symbols = CAP_SYMBOLS (le reglage de la 0.2.22)"

# L'appel retire : le canal garde le mem_block_symbols par defaut.
fresh; mutate "$work/r/firmware/main/cc1101.c" "    c.mem_block_symbols = RX_DMA_MEM_BLOCK_SYMBOLS;" ""
expect_fail "decoupage de rx_dma.h jamais donne au canal"

# Une trame declaree plus courte que la plus petite part possible (buffer / 64).
fresh; mutate "$work/r/firmware/main/web/profiles.json" '"rx": { "decoder": "keeloq", "frame_symbols": 78 },
      "tx": { "te_us": 400, "repeat_bit": true, "rmt": true },
      "note": "Genere' '"rx": { "decoder": "keeloq", "frame_symbols": 12 },
      "tx": { "te_us": 400, "repeat_bit": true, "rmt": true },
      "note": "Genere'
expect_fail "trame declaree de 12 symboles, plus courte que toute part DMA"

# La regle ignore la declaration : un nombre de descripteurs fige (parts de 128 > 78).
fresh; mutate "$work/r/firmware/main/rx_dma.h" "#define RX_DMA_NODES RX_DMA_NODES_FOR(RX_FRAME_SYMBOLS_MIN)" "#define RX_DMA_NODES 8"
expect_fail "nombre de descripteurs fige a 8, sans regarder la trame la plus courte"

# Le calcul du mem_block_symbols ne tombe plus sur le compte de l'IDF.
fresh; mutate "$work/r/firmware/main/rx_dma.h" "/ RX_SYMBOL_BYTES + 2) & ~(size_t)1)" "/ RX_SYMBOL_BYTES - 64) & ~(size_t)1)"
expect_fail "mem_block_symbols sous le compte de descripteurs voulu"

# Le generateur prend le maximum au lieu du minimum.
fresh; mutate "$work/r/tools/gen_rx_frames.py" "    return min(declared)" "    return max(declared)"
expect_fail "generateur qui retient la plus longue trame"

# Le generateur met tous les decodeurs sur la radio 0 (une trame 433 lue par la radio 868).
fresh; mutate "$work/r/tools/gen_rx_frames.py" "        radio = bands.index(band)" "        radio = 0"
expect_fail "generateur qui met les decodeurs 433 sur la radio 868"
# La porteuse d'ecoute par defaut (rx.listen_default) n'est plus reportee a la radio de sa bande.
fresh; mutate "$work/r/tools/gen_rx_frames.py" "            defaults[radio] = khz" "            pass"
expect_fail "porteuse d'ecoute par defaut ignoree (la 433 ecouterait la porteuse de la carte, CAME)"
# Le reglage de demodulation d'un profil n'est plus porte par sa declaration.
fresh; mutate "$work/r/tools/gen_rx_frames.py" "        bw = rx.get(\"bandwidth_khz\") if positive_int(rx.get(\"bandwidth_khz\")) else 0" "        bw = 0"
expect_fail "bande passante du profil perdue (CAME ecoute avec la bande d'origine)"

# Un profil KeeLoq perd sa declaration.
fresh; mutate "$work/r/firmware/main/web/profiles.json" '"rx": { "decoder": "keeloq", "frame_symbols": 78 },
      "tx": { "te_us": 400, "repeat_bit": true, "rmt": true },
      "note": "Genere' '"tx": { "te_us": 400, "repeat_bit": true, "rmt": true },
      "note": "Genere'
expect_fail "profil KeeLoq sans rx.frame_symbols"

exit "$fail"
