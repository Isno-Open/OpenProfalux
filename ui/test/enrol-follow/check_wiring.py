#!/usr/bin/env python3
"""Les essais (src/lib/enrolFollow.test.ts) prouvent ce que l'ecran dirait. Ils ne prouvent pas que l'ecran
d'enrolement le DIT. Ce controle lit EnrolFlow.vue et refuse :
  - un enregistrement qui ne lit pas la decision du boitier (followView sur la reponse de pfxSave) ;
  - une session qui n'affiche pas la telecommande entendue (heardView sur pfx.heard), ou ne la relit pas ;
  - une ecoute permanente coupee qui n'est pas signalee ;
  - « Completer le suivi » ou un choix qui n'associent pas (attachRemote dans attachOriginal).

  python3 check_wiring.py [racine ui/src]      (par defaut : ../../src)
"""
import pathlib, re, sys

src = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent / "../../src")
vue = (src / "views/devices/EnrolFlow.vue").read_text(encoding="utf-8")
errors = []
if not re.search(r"const reply = await api\.pfxSave\(n\);[\s\S]{0,400}?follow\.value = followView\(reply, n, !!state\.status\?\.listening\);", vue):
    errors.append("l'enregistrement ne lit pas ce que le boitier a fait de la telecommande d'origine")
if not re.search(r"const heard = computed\(\(\) => heardView\(pfx\.value\?\.heard\)\);", vue) or not re.search(r"\{\{\s*heard\.text\s*\}\}", vue):
    errors.append("la session n'affiche pas la telecommande entendue")
if not re.search(r"async function attachOriginal\([\s\S]{0,400}?api\.attachRemote\(serial, device\)", vue):
    errors.append("completer ou choisir n'associe pas la telecommande")
if not re.search(r'@click="attachOriginal\(completeSerial\)"', vue) or not re.search(r'@click="attachOriginal\(c\.serial\)"', vue):
    errors.append("les boutons « Completer le suivi » et de choix n'appellent pas l'association")
if not re.search(r"watch\(\(\) => active\.value && countdown\.value === 0,[\s\S]{0,200}?setInterval\(\(\) => \{ if \(!state\.radioBusy\) read\(\); \}, HEARD_POLL_MS\)", vue):
    errors.append("l'etape d'enregistrement ne relit pas ce que le boitier entend")
if not re.search(r'<OpStatline v-if="follow\.listeningOff"', vue):
    errors.append("l'ecoute coupee n'est pas signalee apres l'enregistrement")
for e in errors:
    print("ECHEC :", e)
print("cablage de l'ecran d'enrolement : ok" if not errors else f"{len(errors)} erreur(s)")
sys.exit(1 if errors else 0)
