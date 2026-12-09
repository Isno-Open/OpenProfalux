#!/usr/bin/env python3
"""Verifie que l'interface du boitier refuse les moteurs de recherche (firmware/main/web_ui.c).

Pourquoi : le 2026-12-09, un boitier publie derriere un reverse-proxy sortait dans les resultats
d'un moteur de recherche. Deux barrieres doivent tenir, et chacune peut disparaitre sans qu'aucune
compilation ne le dise :
  - send_asset (tous les fichiers de l'interface) pose l'en-tete NOINDEX_HEADER ;
  - /robots.txt est enregistre en route OUVERTE (un robot n'a pas de session) et interdit tout.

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
if "Disallow: /\\n" not in (define("ROBOTS_TXT") or ""):
    errors.append("ROBOTS_TXT doit interdire tout le site (Disallow: /)")
if "ROBOTS_TXT" not in body("h_robots"):
    errors.append("h_robots n'envoie pas ROBOTS_TXT")
if not re.search(r'^\s+reg_open\(s, "/robots\.txt",\s*HTTP_GET, h_robots\)', src, re.M):
    errors.append('/robots.txt n\'est pas enregistre par reg_open (route ouverte)')

for e in errors:
    print("::error::" + e)
if errors:
    sys.exit(1)
print("interface hors des moteurs de recherche : en-tete X-Robots-Tag et robots.txt en place")
