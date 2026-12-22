#!/usr/bin/env bash
# Harnais boite noire : FRONTIERE PROJET IMBRIQUEE AVALEE PAR LE PARENT
#, facette A (scan recursif d'execution) via `owl serve`.
#
# Repro : tests/internal_fixtures/cli_projet_imbrique/route_collision/
# parent/{projet.owl, host.owl} + parent/sub/{projet.owl, site.owl}.
# `host.owl` et `site.owl` declarent chacun un ServiceREST exposant GET /.
# `sub/` porte SON PROPRE `projet.owl` : c'est une frontiere de projet
# distincte, qui ne doit jamais etre avalee par le scan recursif du parent.
#
# `owl serve host.owl` lance depuis parent/ ne doit monter QUE le service du
# parent. Avant le fix, scan_directory() (src/project.c) descend dans TOUT
# sous-dossier sans jamais tester un marqueur projet.owl imbrique : site.owl
# est compile avec host.owl, et les deux ServiceREST collisionnent sur
# GET / (meme symptome que le repro dev-verbatim).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si SEUL le service du parent monte (vert attendu apres fix),
# 1 si la collision est reproduite ou si la sortie est inattendue, 2 si
# owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

# shellcheck source=tests/cli/serve/_lib.sh
. "$OWL_ROOT/tests/cli/serve/_lib.sh"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

PARENT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_projet_imbrique/route_collision/parent"
PORT="${OWL_SERVE_TEST_PORT:-18834}"

OUT="$(mktemp)"

(cd "$PARENT_DIR" && "$OWL" serve host.owl --port "$PORT") > "$OUT" 2>&1 &
PID=$!

serve_wait_mount "$OUT" "" "$PID"
case $? in
    0) STATE="monte"   ;;
    1) STATE="sorti"   ;;
    *) STATE="timeout" ;;
esac

serve_teardown "$PID"

CONTENU="$(cat "$OUT")"
rm -f "$OUT"

echo "--- sortie 'owl serve' ---"
echo "$CONTENU"
echo "--- état constaté : $STATE ---"

case "$STATE" in
    monte)
        echo "cli_projet_imbrique_serve: RESULT: GREEN (seul le service du parent est monte, sub/ reste une ile isolee)"
        exit 0
        ;;
    sorti)
        if echo "$CONTENU" | grep -qi "collision de route" && echo "$CONTENU" | grep -qi "ServiceSite"; then
            echo "cli_projet_imbrique_serve: RESULT: RED (bonne raison -- ServiceSite de sub/ a fui vers le parent, collision de route GET /, bug fix/2728 reproduit)"
        else
            echo "cli_projet_imbrique_serve: RESULT: RED (MAUVAISE raison -- sortie inattendue, cf ci-dessus)"
        fi
        exit 1
        ;;
    timeout)
        echo "cli_projet_imbrique_serve: RESULT: RED (timeout -- ni erreur ni montage detectes dans le budget)"
        exit 1
        ;;
esac
