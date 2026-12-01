#!/usr/bin/env bash
# Harnais boite noire pour `owl openapi <service.owl>` --
# requestBody application/x-www-form-urlencoded derive d'un champ
# `Formulaire`. Meme patron que tests/cli/openapi/run.sh.
#
# Usage:
#   ./run.sh                 # utilise ./build/owl.exe (racine repo)
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si le scanner passe, 1 sinon, 2 si owl.exe introuvable ou
# echec de compilation du scanner.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

BIN="$ROOT/openapi_formulaire_scan.exe"
gcc -O0 -Wall -o "$BIN" "$ROOT/openapi_formulaire_scan.c" || {
    echo "cli_openapi_formulaire: echec compilation openapi_formulaire_scan.c"
    exit 2
}

(cd "$OWL_ROOT" && "$BIN" "$OWL")
rc=$?

rm -f "$BIN"
exit $rc
