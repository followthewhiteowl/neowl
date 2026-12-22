#!/usr/bin/env bash
# Harnais boite noire : FRONTIERE PROJET IMBRIQUEE AVALEE PAR LE PARENT
#, facette A (scan recursif d'execution) via `owl --check` ET
# `owl openapi` -- deux commandes qui partagent le meme scan de frontiere
# (src/project.c::scan_directory) que `owl serve`.
#
# Repro : tests/internal_fixtures/cli_projet_imbrique/symbole_duplique/
# parent/{projet.owl, host.owl, ping.owl} + parent/sub/{projet.owl,
# helper.owl}. `host.owl` declare un ServiceREST qui appelle `Ping()`,
# fourni par le voisin `ping.owl` (collection du PARENT). `sub/helper.owl`
# declare SA PROPRE collection avec un `Ping` homonyme -- legitime tant que
# sub/ (qui porte son propre projet.owl) reste une frontiere isolee.
#
# Avant le fix, le scan recursif avale sub/helper.owl dans la compilation du
# parent : les deux `Ping` cohabitent dans le meme espace de noms global et
# la compilation echoue sur "Symbole ambigu" -- alors qu'aucun des deux
# fichiers ne devrait jamais voir l'autre.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les deux commandes compilent proprement (vert attendu
# apres fix, sub/ exclu), 1 si l'ambiguite est reproduite ou si une sortie
# est inattendue, 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

PARENT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_projet_imbrique/symbole_duplique/parent"

FAIL=0

# --- Cas 1 : owl --check ne doit pas voir sub/helper.owl -------------------
SORTIE_CHECK="$(cd "$PARENT_DIR" && "$OWL" --check host.owl 2>&1)"

if echo "$SORTIE_CHECK" | grep -qi "ambigu"; then
    echo "cli_projet_imbrique_check: RESULT: RED (bonne raison -- Ping de sub/helper.owl a fui vers le parent, symbole ambigu, bug fix/2728 reproduit)"
    echo "--- sortie --check ---"
    echo "$SORTIE_CHECK"
    FAIL=1
elif echo "$SORTIE_CHECK" | grep -q '"errors":\[\]'; then
    echo "cli_projet_imbrique_check: RESULT: GREEN (compilation propre, sub/ exclu)"
else
    echo "cli_projet_imbrique_check: RESULT: RED (MAUVAISE raison -- sortie --check inattendue)"
    echo "--- sortie --check ---"
    echo "$SORTIE_CHECK"
    FAIL=1
fi

# --- Cas 2 : owl openapi, meme pipeline de resolution de frontiere ---------
SORTIE_OPENAPI="$(cd "$PARENT_DIR" && "$OWL" openapi host.owl 2>&1)"

if echo "$SORTIE_OPENAPI" | grep -qi "ambigu"; then
    echo "cli_projet_imbrique_openapi: RESULT: RED (bonne raison -- Ping de sub/helper.owl a fui vers le parent, symbole ambigu, bug fix/2728 reproduit)"
    echo "--- sortie openapi ---"
    echo "$SORTIE_OPENAPI"
    FAIL=1
elif echo "$SORTIE_OPENAPI" | grep -q '"openapi"'; then
    echo "cli_projet_imbrique_openapi: RESULT: GREEN (document OpenAPI genere, sub/ exclu)"
else
    echo "cli_projet_imbrique_openapi: RESULT: RED (MAUVAISE raison -- pas de document OpenAPI en sortie)"
    echo "--- sortie openapi ---"
    echo "$SORTIE_OPENAPI"
    FAIL=1
fi

exit $FAIL
