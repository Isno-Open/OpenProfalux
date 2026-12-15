#!/usr/bin/env python3
"""Verifie que l'interface du boitier refuse les moteurs de recherche (firmware/main/web_ui.c).

Pourquoi : le 2026-12-09, un boitier publie derriere un reverse-proxy sortait dans les resultats
d'un moteur de recherche. Deux regles doivent tenir, et chacune peut casser sans qu'aucune
compilation ne le dise :
  - send_asset (tous les fichiers de l'interface) pose l'en-tete NOINDEX_HEADER ;
  - aucun robots.txt n'interdit l'exploration : un robot qui ne lit plus la page ne voit plus
    l'en-tete, et une adresse deja indexee reste dans les resultats (revue Codex de la PR #179).

    python3 tools/check_noindex.py [chemin/vers/web_ui.c]
"""
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "..", "firmware", "main", "web_ui.c")
src = open(path, encoding="utf-8").read()


def body(name):
    """Corps de la fonction C name, ou chaine vide."""
    m = re.search(r"^static esp_err_t %s\(httpd_req_t \*r[^)]*\)\s*\{" % name, src, re.M)
    if not m:
        return ""
    depth, i = 1, m.end()
    while depth and i < len(src):
        depth += {"{": 1, "}": -1}.get(src[i], 0)
        i += 1
    return src[m.end():i]


def define(name):
    m = re.search(r'^#define\s+%s\s+"([^"]*)"' % name, src, re.M)
    return m.group(1) if m else None


errors = []
if define("NOINDEX_HEADER") != "X-Robots-Tag":
    errors.append("NOINDEX_HEADER doit valoir X-Robots-Tag")
if "noindex" not in (define("NOINDEX_VALUE") or ""):
    errors.append("NOINDEX_VALUE doit contenir noindex")
if "NOINDEX_HEADER" not in body("send_asset"):
    errors.append("send_asset ne pose plus l'en-tete NOINDEX_HEADER")
if re.search(r"Disallow:\s*/", src):
    errors.append("web_ui.c contient un Disallow : le robot ne lirait plus l'en-tete noindex")

for e in errors:
    print("::error::" + e)
if errors:
    sys.exit(1)
print("interface hors des moteurs de recherche : en-tete X-Robots-Tag en place, exploration permise")
