#!/usr/bin/env python3
"""Engendre rx_frames.h depuis le catalogue des protocoles et la declaration de la carte.

    python3 tools/gen_rx_frames.py firmware/main/web/profiles.json boards/<carte>.json build/board/rx_frames.h

Le catalogue (profiles.json) dit, pour chaque profil recu par l'ecoute permanente, son decodeur
(rx.decoder, nomme comme dans firmware/main/rx_decoders.c), sa bande et sa porteuse (freq_khz), et
s'il la declare la forme de sa trame (rx.frame_symbols) et son reglage de demodulation
(rx.datarate_baud, rx.bandwidth_khz). La carte dit quelle radio couvre quelle bande. D'ou :

  - RX_LISTEN_DECL_INIT : (radio, decodeur, porteuse) pour chaque profil recu dont la bande a une
    radio sur la carte. Le firmware n'active un decodeur que si sa porteuse tombe dans la bande
    passante d'ecoute de sa radio.
  - RX_FRAME_SYMBOLS_MIN : la plus courte trame de la radio 0, dont la capture DMA se decoupe
    (rx_dma.h). La radio 0 doit en declarer une.
  - RX_LISTEN_DECL_INIT porte aussi le reglage de demodulation de chaque profil (rx.bandwidth_khz,
    rx.datarate_baud, rx.agc_hysteresis). Une radio ecoute en BANDE ETROITE sur sa porteuse reglee
    (comme la 868) ; le firmware applique le reglage du profil dont la porteuse y correspond, sinon
    celui d'origine de la puce. (Mesure du 2026-12-21 : une ecoute large couvrant Somfy et CAME a la
    fois, 650 kHz, confirmait 2 ordres Somfy sur 10 ; en bande etroite, 9 sur 10.)
  - RX_LISTEN_DEFAULT_KHZ_INIT : la porteuse d'ecoute par defaut de chaque radio (rx.listen_default),
    tant que l'utilisateur n'en a pas regle une.

Il refuse : un profil recu sans decodeur ou avec une forme de trame invalide, une radio 0 sans forme
de trame. Un nom de decodeur inconnu devient un RX_DEC_ que le compilateur refuse.
"""
import json
import re
import sys

FRAME_SYMBOLS_KEY = "frame_symbols"
DECODER_KEY = "decoder"
AGC_HYST_KEY = "agc_hysteresis"   # decision OOK a 8 dB avec grande hysteresis (AGCCTRL0), mesure CAME
LISTEN_DEFAULT_KEY = "listen_default"   # porteuse d'ecoute par defaut de la radio de sa bande


def positive_int(v):
    return isinstance(v, int) and not isinstance(v, bool) and v > 0


def shortest_frame(catalog, band=None):
    """(symboles, nom) de la plus courte trame declaree, sur une bande ou toutes ; ValueError sinon."""
    declared = []
    for i, prof in enumerate(catalog.get("profils", [])):
        rx = prof.get("rx") or {}
        if FRAME_SYMBOLS_KEY not in rx or (band is not None and prof.get("band") != band):
            continue
        n = rx[FRAME_SYMBOLS_KEY]
        name = prof.get("nom", f"profil {i}")
        if not positive_int(n):
            raise ValueError(f"{name} : rx.{FRAME_SYMBOLS_KEY} doit etre un entier > 0 (lu {n!r})")
        declared.append((n, name))
    if not declared:
        where = f"sur la bande {band}" if band else ""
        raise ValueError(f"aucun profil ne declare rx.{FRAME_SYMBOLS_KEY} {where} : "
                         "la taille des descripteurs DMA de l'ecoute ne se deduirait de rien")
    return min(declared)


def decoder_macro(name):
    if not isinstance(name, str) or not re.fullmatch(r"[a-z0-9]+(-[a-z0-9]+)*", name):
        raise ValueError(f"rx.{DECODER_KEY} invalide : {name!r}")
    return "RX_DEC_" + name.upper().replace("-", "_")


def listen_plan(catalog, board):
    """Rend (decls, defaults, frame_min_r0).

    decls = [(radio, macro, khz, bw_khz, drate_baud, hyst, nom)] : un par profil recu dont la bande a
    une radio ; son reglage de demodulation (0 = celui d'origine de la puce).
    defaults = porteuse d'ecoute par defaut de chaque radio (0 = celle de la carte) : celle du profil
    rx.listen_default de sa bande, au plus un par bande.
    """
    bands = [r.get("band") for r in board.get("radios", [])]
    if not bands:
        raise ValueError("la carte ne declare aucune radio")
    decls, defaults = [], [0] * len(bands)
    for i, prof in enumerate(catalog.get("profils", [])):
        rx = prof.get("rx") or {}
        name = prof.get("nom", f"profil {i}")
        if DECODER_KEY not in rx:
            if FRAME_SYMBOLS_KEY in rx:
                raise ValueError(f"{name} : rx.{FRAME_SYMBOLS_KEY} sans rx.{DECODER_KEY}")
            if rx.get(LISTEN_DEFAULT_KEY):
                raise ValueError(f"{name} : rx.{LISTEN_DEFAULT_KEY} sans rx.{DECODER_KEY}")
            continue
        band = prof.get("band")
        if band not in bands:
            continue   # cette carte n'a pas de radio sur cette bande
        radio = bands.index(band)
        khz = prof.get("freq_khz")
        if not positive_int(khz):
            raise ValueError(f"{name} : freq_khz absente ou invalide, la porteuse d'ecoute ne se deduit de rien")
        bw = rx.get("bandwidth_khz") if positive_int(rx.get("bandwidth_khz")) else 0
        dr = rx.get("datarate_baud") if positive_int(rx.get("datarate_baud")) else 0
        decls.append((radio, decoder_macro(rx[DECODER_KEY]), khz, bw, dr, rx.get(AGC_HYST_KEY) is True, name))
        if rx.get(LISTEN_DEFAULT_KEY) is True:
            if defaults[radio] and defaults[radio] != khz:
                raise ValueError(f"{name} : deux porteuses d'ecoute par defaut sur la bande {band}")
            defaults[radio] = khz
    frame_min, frame_name = shortest_frame(catalog, bands[0])
    return decls, defaults, (frame_min, frame_name)


def main(argv):
    if len(argv) != 4:
        sys.exit(f"usage : {argv[0]} <profiles.json> <carte.json> <rx_frames.h>")
    with open(argv[1], encoding="utf-8") as f:
        catalog = json.load(f)
    with open(argv[2], encoding="utf-8") as f:
        board = json.load(f)
    try:
        decls, defaults, (n, name) = listen_plan(catalog, board)
    except ValueError as e:
        sys.exit(f"gen_rx_frames.py : {e}")
    L = ["/* ENGENDRE par tools/gen_rx_frames.py depuis profiles.json et la carte : ne pas modifier. */",
         "#pragma once",
         f"/* Plus courte trame que la radio 0 (capture DMA) doit capter, en symboles RMT : {name}. */",
         f"#define RX_FRAME_SYMBOLS_MIN {n}",
         "/* Radios de la carte, pour verifier l'accord avec board_pins.h (CC1101_COUNT). */",
         f"#define RX_LISTEN_RADIOS {len(defaults)}",
         "/* Ecoute permanente, par profil recu : (radio, decodeur, porteuse kHz, bande passante kHz,",
         " * debit baud, hysteresis AGC). 0 = reglage d'origine de la puce. Une radio ecoute sur SA porteuse",
         " * reglee ; la demodulation suit le profil dont la porteuse y correspond. */",
         f"#define RX_LISTEN_DECL_COUNT {len(decls)}",
         "#define RX_LISTEN_DECL_INIT { \\"]
    for radio, macro, khz, bw, dr, hyst, pname in decls:
        L.append(f"    {{ {radio}, {macro}, {khz}, {bw}, {dr}, {'true' if hyst else 'false'} }},   /* {pname} */ \\")
    L.append("}")
    L.append("/* Porteuse d'ecoute par defaut de chaque radio, tant que l'utilisateur n'en a pas regle une")
    L.append(" * (rx.listen_default) ; 0 = la porteuse declaree par la carte. */")
    L.append("#define RX_LISTEN_DEFAULT_KHZ_INIT { " + ", ".join(str(k) for k in defaults) + " }")
    with open(argv[3], "w", encoding="utf-8") as f:
        f.write("\n".join(L) + "\n")


if __name__ == "__main__":
    main(sys.argv)
