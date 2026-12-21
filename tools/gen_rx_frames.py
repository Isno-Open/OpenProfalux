#!/usr/bin/env python3
"""Engendre rx_frames.h depuis le catalogue des protocoles (firmware/main/web/profiles.json).

La capture DMA du S3 previent le firmware a chaque descripteur DMA plein (voir rx_dma.h). Un
descripteur plus long que la plus courte trame a capter peut donc garder cette trame sans jamais la
rendre, et la fenetre d'ecoute suivante la jette : c'est le defaut de la 0.2.22 sur la Super. La
taille d'un descripteur se deduit donc de la trame la plus courte que le catalogue DECLARE, pas d'un
nombre ecrit dans le C.

Chaque profil qui se recoit par l'ecoute decoupee (les telecommandes KeeLoq aujourd'hui) declare
`rx.frame_symbols` : le nombre de symboles RMT (un haut puis un bas) de sa trame. Ce script en prend
le minimum et l'ecrit dans RX_FRAME_SYMBOLS_MIN. Il refuse un catalogue ou aucun profil ne le
declare (la taille du descripteur ne se deduirait de rien), et une valeur qui n'est pas un entier
strictement positif. Les bornes qui dependent du buffer (rx_dma.h) refusent ensuite a la
compilation une trame trop courte pour etre decoupee.

    python3 tools/gen_rx_frames.py firmware/main/web/profiles.json build/board/rx_frames.h
"""
import json
import sys

# Cle du catalogue, dans le bloc `rx` d'un profil.
FRAME_SYMBOLS_KEY = "frame_symbols"


def shortest_frame(catalog):
    """Rend (symboles, nom du profil) de la plus courte trame declaree ; leve ValueError sinon."""
    declared = []
    for i, prof in enumerate(catalog.get("profils", [])):
        rx = prof.get("rx") or {}
        if FRAME_SYMBOLS_KEY not in rx:
            continue
        n = rx[FRAME_SYMBOLS_KEY]
        name = prof.get("nom", f"profil {i}")
        # bool est un int en Python : on le refuse explicitement.
        if isinstance(n, bool) or not isinstance(n, int) or n <= 0:
            raise ValueError(f"{name} : rx.{FRAME_SYMBOLS_KEY} doit etre un entier > 0 (lu {n!r})")
        declared.append((n, name))
    if not declared:
        raise ValueError(f"aucun profil ne declare rx.{FRAME_SYMBOLS_KEY} : "
                         "la taille des descripteurs DMA de l'ecoute ne se deduirait de rien")
    return min(declared)


def main(argv):
    if len(argv) != 3:
        sys.exit(f"usage : {argv[0]} <profiles.json> <rx_frames.h>")
    with open(argv[1], encoding="utf-8") as f:
        catalog = json.load(f)
    try:
        n, name = shortest_frame(catalog)
    except ValueError as e:
        sys.exit(f"gen_rx_frames.py : {e}")
    with open(argv[2], "w", encoding="utf-8") as f:
        f.write("/* ENGENDRE par tools/gen_rx_frames.py depuis profiles.json : ne pas modifier. */\n")
        f.write("#pragma once\n")
        f.write(f"/* Plus courte trame que l'ecoute doit capter, en symboles RMT : {name}. */\n")
        f.write(f"#define RX_FRAME_SYMBOLS_MIN {n}\n")


if __name__ == "__main__":
    main(sys.argv)
