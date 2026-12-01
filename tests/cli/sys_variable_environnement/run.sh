#!/usr/bin/env bash
#  — verrou : SysVariableEnvironnement lit une variable d'environnement
# REELLEMENT posee (match exact, valeur seule). Le scenario natives couvre le cas
# absent/defaut sans env ; ce harnais pose des variables dans l'environnement du
# processus owl.exe avant de lancer le fichier, cas impossible a exercer depuis un
# scenario auto-decouvert (le walk global le lancerait sans env).
#
# Usage :
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les assertions passent, 1 si une assertion echoue, 2 si owl.exe
# est introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"
OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"

if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

# owl.exe est natif Windows : les variables d'env ne subissent pas la conversion
# de chemin MSYS. Des valeurs simples (ASCII) passent telles quelles.
export OWL_TEST_MYVAR="hello"
export OWL_TEST_NOM_LONG="x"
unset OWL_TEST_NOM 2>/dev/null || true

"$OWL" test "$ROOT/env_pose.owl"
exit $?
