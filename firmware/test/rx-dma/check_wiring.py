#!/usr/bin/env python3
"""Controle de cablage : la capture de l'ecoute APPELLE le decoupage de rx_dma.h.

    python3 check_wiring.py [dossier firmware/main]   (defaut : celui du depot)

Le banc (main/test_main.c) prouve que la REGLE de rx_dma.h tient ; il ne voit pas cc1101.c. Ce
controle lit cc1101.c, commentaires retires, et exige :
  W1 cc1101.c inclut rx_dma.h ;
  W2 dans cc1101_capture_init, la branche DMA (#elif SOC_RMT_SUPPORT_DMA) active le DMA et donne au
     canal mem_block_symbols = RX_DMA_MEM_BLOCK_SYMBOLS, et rien d'autre ;
  W3 le buffer alloue est celui que rx_dma.h decoupe (CAP_SYMBOLS symboles) ;
  W4 l'ecoute (cc1101_rx_listen_bits, branche DMA du S3) recoit en en_partial_rx dans ce buffer ;
  W5 aucun autre canal de reception n'est cree hors de cc1101_capture_init (la reprise apres une
     emission et le changement de radio passent par elle) et de sec_capture_init (le canal sans DMA
     de chaque radio secondaire, sur sa broche GDO0).
Rend 1 au premier ecart.
"""
import os
import re
import sys

MAIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "../../main"))
fails = 0


def check(ok, name):
    global fails
    print(("  ok   " if ok else "  FAIL ") + name)
    if not ok:
        fails += 1


def strip_comments(src):
    src = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), src, flags=re.S)
    return re.sub(r"//[^\n]*", "", src)


def body(src, signature):
    """Corps de la fonction dont la definition commence par `signature`, accolades comprises."""
    i = src.find(signature)
    if i < 0:
        return ""
    j = src.index("{", i)
    depth = 0
    for k in range(j, len(src)):
        depth += {"{": 1, "}": -1}.get(src[k], 0)
        if depth == 0:
            return src[j:k + 1]
    return ""


def branch(text, opener):
    """Texte entre `opener` (une directive #if/#elif) et la directive suivante du meme niveau."""
    i = text.find(opener)
    if i < 0:
        return ""
    m = re.search(r"^\s*#\s*(elif|else|endif)\b", text[i + len(opener):], flags=re.M)
    return text[i + len(opener): i + len(opener) + m.start()] if m else ""


src = strip_comments(open(os.path.join(MAIN, "cc1101.c"), encoding="utf-8").read())
print("Cablage du decoupage DMA de l'ecoute (cc1101.c)")

check(re.search(r'^\s*#\s*include\s+"rx_dma\.h"', src, flags=re.M) is not None, "W1 cc1101.c inclut rx_dma.h")

init = body(src, "int cc1101_capture_init(void)")
dma = branch(init, "#elif SOC_RMT_SUPPORT_DMA")
assigns = re.findall(r"c\.mem_block_symbols\s*=\s*([^;]+);", dma)
check(re.search(r"c\.flags\.with_dma\s*=\s*true\s*;", dma) is not None, "W2a la branche DMA active le DMA")
check(assigns == ["RX_DMA_MEM_BLOCK_SYMBOLS"],
      f"W2b la branche DMA donne mem_block_symbols = RX_DMA_MEM_BLOCK_SYMBOLS (lu : {assigns})")

check(re.search(r"s_capbuf_sz\s*=\s*CAP_SYMBOLS\s*\*\s*sizeof\(rmt_symbol_word_t\)\s*;", init) is not None,
      "W3 le buffer alloue fait CAP_SYMBOLS symboles")

listen = body(src, "int cc1101_rx_listen_bits(")
ping = branch(listen, "#if SOC_RMT_SUPPORT_DMA")
check(re.search(r"\.flags\.en_partial_rx\s*=\s*true", ping) is not None
      and re.search(r"rmt_receive\(\s*s_cap\s*,\s*s_capbuf\s*,\s*s_capbuf_sz\s*,", ping) is not None,
      "W4 l'ecoute recoit en en_partial_rx dans ce buffer")

sec_init = body(src, "static int sec_capture_init(int r)")
check(src.count("rmt_new_rx_channel(") == 1 + ("rmt_new_rx_channel(" in sec_init) and "rmt_new_rx_channel(" in init,
      "W5 canaux de reception crees par cc1101_capture_init (radio active, DMA) et sec_capture_init (radios suivantes) seulement")

print("ECHEC : %d controle(s)" % fails if fails else "OK")
sys.exit(1 if fails else 0)
