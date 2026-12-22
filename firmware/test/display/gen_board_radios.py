#!/usr/bin/env python3
"""Engendre board_radios.h pour le banc de l'ecran : les radios d'une carte telles qu'elle les declare
(boards/<carte>.json), dans l'ordre de la declaration, avec la plage de bande que la carte autorise
pour chacune (bands_allowed_khz). Le banc ne recopie donc ni les bandes, ni leurs bornes, ni l'ordre
des radios : une declaration qui change change ce que le banc eprouve, et ses attentes ecrites
(etiquettes « 433 », « 868 ») echouent au lieu de valider une ancienne carte.

  python3 gen_board_radios.py <boards/carte.json> <board_radios.h>
"""
import json, re, sys

if len(sys.argv) != 3:
    sys.exit("usage : gen_board_radios.py <carte.json> <board_radios.h>")
d = json.load(open(sys.argv[1], encoding="utf-8"))
bands = {str(b["radio"]): b for b in d.get("bands_allowed_khz", [])}
rows, names = [], []
for i, r in enumerate(d.get("radios", [])):
    band = str(r.get("band", ""))
    if band not in bands:
        sys.exit("radio %d (%s) sans plage declaree dans bands_allowed_khz" % (i, band))
    if not re.fullmatch(r"\w+", band):
        sys.exit("bande %r : pas un nom de macro" % band)
    rows.append('    { "%s", %d, %d },' % (band, bands[band]["low"], bands[band]["high"]))
    names.append("#define RADIO_%s %d" % (band, i))
if not rows:
    sys.exit("aucune radio declaree dans %s" % sys.argv[1])
out = ["/* Engendre par gen_board_radios.py depuis %s : ne pas modifier a la main. */" % d.get("id", "?"),
       "#pragma once",
       '#include "display_view.h"',
       "static const display_radio_decl_t BOARD_RADIOS[] = {"] + rows + ["};",
       "#define BOARD_RADIO_COUNT %d" % len(rows)] + names
open(sys.argv[2], "w", encoding="utf-8").write("\n".join(out) + "\n")
