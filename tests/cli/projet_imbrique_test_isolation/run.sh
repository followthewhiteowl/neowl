#!/usr/bin/env bash
# Harnais boite noire : FRONTIERE PROJET IMBRIQUEE AVALEE PAR LE PARENT
#, facette B (runner de test, src/testing.c::collect_companions)
# -- distincte de la facette A (scan d'execution, serve/openapi/check,
# cf. tests/cli/projet_imbrique_serve/ et tests/cli/projet_imbrique_openapi/).
#
# Fixture : tests/internal_fixtures/cli_projet_imbrique/decouverte_test/
# parent/{projet.owl, outil.owl (COL_Parent.ProcParent), test_isolation.owl}
# + parent/sub/{projet.owl, outil.owl (COL_Sub.ProcSub), test_sub_scope.owl}.
#
# Deux proprietes distinctes verrouillees ici :
#
#   (1) ISOLATION -- `test_isolation.owl`, lance DEPUIS parent/, ne doit
#       JAMAIS pouvoir resoudre `ProcSub` (compagnon de sub/, frontiere
#       etrangere). Avant le fix, collect_companions() scope le compagnon
#       par simple appartenance au sous-arbre du projet (path_under_root),
#       sans verifier que sub/ porte SA PROPRE frontiere -- ProcSub() se
#       resout et l'assertion censee echouer PASSE a tort (vert inattendu,
#       bug reproduit). Apres le fix, la compilation de ce fichier doit
#       echouer sur 'ProcSub' introuvable (CRASH compile, pas un echec
#       d'assertion).
#
#   (2) NON-REGRESSION -- `owl test .` lance depuis parent/ doit TOUJOURS
#       decouvrir ET executer `sub/test_sub_scope.owl`, dans le contexte de
#       SA PROPRE frontiere (ProcSub resoluble). Cette propriete est deja
#       correcte aujourd'hui (resolve_project_root remonte depuis le test
#       lui-meme) : elle doit rester verte avant ET apres le fix -- la
#       digue test-first ne doit jamais etre cassee par la correction de (1).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si (1) l'isolation est respectee (compile-error attendue sur
# ProcSub) ET (2) la decouverte+execution de sub/ tient toujours, 1 sinon,
# 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

PARENT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_projet_imbrique/decouverte_test/parent"

FAIL=0

# --- Cas 1 : isolation -- ProcSub ne doit pas se resoudre depuis parent/ ---
SORTIE_ISOLATION="$(cd "$PARENT_DIR" && "$OWL" test test_isolation.owl -vv 2>&1)"

if echo "$SORTIE_ISOLATION" | grep -q "PASS: ProcSub ne devrait jamais"; then
    echo "cli_projet_imbrique_test_isolation: RESULT: RED (bonne raison -- ProcSub de sub/ s'est resolu depuis le test du parent, la frontiere a fui, bug fix/2728 reproduit)"
    echo "--- sortie owl test test_isolation.owl ---"
    echo "$SORTIE_ISOLATION"
    FAIL=1
elif echo "$SORTIE_ISOLATION" | grep -qi "ProcSub" && echo "$SORTIE_ISOLATION" | grep -qi "inconnue\|inaccessible\|introuvable"; then
    echo "cli_projet_imbrique_test_isolation: RESULT: GREEN (ProcSub non resoluble depuis le parent, isolation respectee)"
else
    echo "cli_projet_imbrique_test_isolation: RESULT: RED (MAUVAISE raison -- sortie inattendue)"
    echo "--- sortie owl test test_isolation.owl ---"
    echo "$SORTIE_ISOLATION"
    FAIL=1
fi

# --- Cas 2 : non-regression -- decouverte + execution de sub/ depuis parent/
SORTIE_DECOUVERTE="$(cd "$PARENT_DIR" && "$OWL" test . -vv 2>&1)"

if echo "$SORTIE_DECOUVERTE" | grep -q "PASS: le compagnon de sub/ reste résoluble"; then
    echo "cli_projet_imbrique_test_decouverte: RESULT: GREEN (owl test depuis parent/ trouve et execute sub/test_sub_scope.owl dans sa propre frontiere)"
else
    echo "cli_projet_imbrique_test_decouverte: RESULT: RED (REGRESSION -- sub/test_sub_scope.owl non trouve ou non execute dans sa frontiere)"
    echo "--- sortie owl test . ---"
    echo "$SORTIE_DECOUVERTE"
    FAIL=1
fi

exit $FAIL
