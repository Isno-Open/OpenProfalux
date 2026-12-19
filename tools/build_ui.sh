#!/bin/sh
# Construit l'interface web du boitier (ui/, Vue 3 + Vite) dans ui/dist : index.html, app.js et style.css,
# que firmware/main/CMakeLists.txt compresse et embarque. A lancer avant idf.py, et apres chaque
# modification de ui/ ou de firmware/main/web/ (profiles.json, profiles.schema.json, pyramid-detect.js).
#
#   tools/build_ui.sh
#
# Prend npm s'il est installe (Node 22.18 ou plus recent : le generateur du catalogue est en TypeScript, lance tel quel), sinon Docker avec l'image figee ci-dessous :
# rien a installer sur le poste. Les versions des paquets sont figees par ui/package-lock.json (npm ci).
set -e
NODE_IMAGE=node:22.23.3-alpine
cd "$(dirname "$0")/.."
# Les composants communs (isno-ui) sont un sous-module git : un clone sans --recurse-submodules ne les a pas.
if [ ! -f ui/shared/src/kinds.ts ]; then
  echo "build_ui.sh : ui/shared (isno-ui) est vide. Recuperer le sous-module : git submodule update --init ui/shared" >&2
  exit 1
fi
# Present ne suffit pas : un sous-module reste sur un ancien commit apres un git pull ou un changement de branche,
# et l'interface se construit alors sans erreur avec d'autres composants que ceux que le depot epingle.
# git submodule status ecrit un espace en tete quand le commit est le bon, + quand il differe, - quand il manque,
# U en cas de conflit : tout ce qui n'est pas l'espace est refuse. Hors d'un depot git (archive), rien a comparer.
if command -v git >/dev/null 2>&1 && git rev-parse --git-dir >/dev/null 2>&1; then
  shared_status="$(git submodule status ui/shared)"
  case "$shared_status" in
    " "*) ;;
    *)
      echo "build_ui.sh : ui/shared (isno-ui) n'est pas au commit que le depot epingle ($shared_status)." >&2
      echo "Le remettre au bon commit : git submodule update --init ui/shared" >&2
      exit 1
      ;;
  esac
fi
if command -v npm >/dev/null 2>&1; then
  (cd ui && npm ci --no-audit --no-fund && npm run build)
elif command -v docker >/dev/null 2>&1; then
  # Tout le depot est monte : l'interface lit profiles.json et pyramid-detect.js dans firmware/main/web.
  docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD":/repo -w /repo/ui "$NODE_IMAGE" \
    sh -c "npm ci --no-audit --no-fund && npm run build"
else
  echo "build_ui.sh : ni npm ni Docker. Installe Node 22 (https://nodejs.org) ou Docker, puis relance." >&2
  exit 1
fi
echo "Interface construite dans ui/dist :"
ls -l ui/dist
