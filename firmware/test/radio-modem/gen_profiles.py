#!/usr/bin/env python3
"""Engendre profiles.gen.h depuis main/web/profiles.json : la liste des profils que le boitier
gere, avec la modulation et la frequence qu'ils declarent. Le banc radio-modem la parcourt, donc un
profil ajoute demain est verifie sans toucher au test. Rien n'est recopie a la main."""
import json
import pathlib
import sys

src = pathlib.Path(sys.argv[1])
out = pathlib.Path(sys.argv[2])
doc = json.loads(src.read_text(encoding="utf-8"))


def c_string(text: str) -> str:
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


lines = [
    "/* ENGENDRE par gen_profiles.py depuis main/web/profiles.json. Ne pas modifier a la main. */",
    "typedef struct { const char *name, *modulation, *band; unsigned freq_khz; } profile_row_t;",
    "static const profile_row_t PROFILES[] = {",
]
for profile in doc["profils"]:
    lines.append(
        "    { %s, %s, %s, %d },"
        % (
            c_string(profile["nom"]),
            c_string(profile["modulation"]),
            c_string(profile["band"]),
            profile["freq_khz"],
        )
    )
lines.append("};")
lines.append("#define PROFILE_COUNT (sizeof(PROFILES) / sizeof(PROFILES[0]))")
out.write_text("\n".join(lines) + "\n", encoding="utf-8")
