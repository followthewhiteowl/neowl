#!/usr/bin/env bash
# Harnais boîte noire : hint de guidage « point de démarrage manquant »
# (, support #451). Quand `owl <projet>` (= F9) se termine sans avoir
# rien lancé — ni FenêtreDémarrage ni WebserviceDémarrage déclarés — ALORS
# QU'une instance démarrable (Fenêtre / ServiceREST) existe dans le projet, owl
# doit émettre sur stderr un hint actionnable nommant l'instance candidate et la
# propriété à ajouter, au lieu de la sortie 0 muette observée côté support.
#
# Quatre cas :
#   - case_service_sans_demarrage : un ServiceREST déclaré, aucune propriété de
#       démarrage -> hint nommant le service + "WebserviceDémarrage".
#   - case_fenetre_sans_demarrage : une Fenêtre déclarée, aucune propriété de
#       démarrage -> hint nommant la fenêtre + "FenêtreDémarrage".
#   - case_script_sans_instance   : projet script légitime (top-level actif,
#       aucune instance démarrable) -> AUCUN hint.
#   - case_fenetre_cablee         : FenêtreDémarrage déclarée (fenêtre
#       auto-fermante) -> AUCUN hint (lancement normal).
#   - case_fenetre_top_level_actif: Fenêtre déclarée SANS démarrage MAIS
#       top-level produisant une sortie observable -> AUCUN hint ( :
#       le hint ne vise que la sortie 0 muette, pas un lancement qui produit
#       du visible).
#
# Le cas « WebserviceDémarrage déclaré -> pas de hint » n'est PAS rejoué ici :
# ce chemin part servir (bloquant) EN AMONT du hint, et il est déjà couvert par
# tests/cli/webservice_demarrage_run/run.sh.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les 4 cas matchent l'attendu, 1 sinon, 2 si owl.exe absent.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL_BIN="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"

if [ ! -x "$OWL_BIN" ]; then
    echo "projet_hint_demarrage: ERROR owl.exe introuvable: $OWL_BIN" >&2
    exit 2
fi

# Exécution offscreen : le cas câblé ouvre une vraie fenêtre Qt (auto-fermante).
export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}"

FAIL=0

# Lance `owl <dir>` depuis le dossier du projet (= ce que F9 déclenche) et
# capture stdout+stderr fusionnés.
run_case() {
    local dir="$1"
    (cd "$ROOT/$dir" && "$OWL_BIN" .) 2>&1
}

# --- case_service_sans_demarrage : hint nommant service + WebserviceDémarrage --
out="$(run_case case_service_sans_demarrage)"
if printf '%s' "$out" | grep -q "point de démarrage" \
    && printf '%s' "$out" | grep -q "ServiceDemo" \
    && printf '%s' "$out" | grep -q "WebserviceDémarrage"; then
    echo "projet_hint_demarrage_service: RESULT: GREEN (hint service émis)"
else
    echo "projet_hint_demarrage_service: RESULT: RED (hint service absent ou incomplet)"
    printf '%s\n' "$out" | sed 's/^/  /'
    FAIL=1
fi

# --- case_fenetre_sans_demarrage : hint nommant fenêtre + FenêtreDémarrage -----
out="$(run_case case_fenetre_sans_demarrage)"
if printf '%s' "$out" | grep -q "point de démarrage" \
    && printf '%s' "$out" | grep -q "FEN_Accueil" \
    && printf '%s' "$out" | grep -q "FenêtreDémarrage"; then
    echo "projet_hint_demarrage_fenetre: RESULT: GREEN (hint fenêtre émis)"
else
    echo "projet_hint_demarrage_fenetre: RESULT: RED (hint fenêtre absent ou incomplet)"
    printf '%s\n' "$out" | sed 's/^/  /'
    FAIL=1
fi

# --- case_script_sans_instance : aucun hint (script légitime) ------------------
out="$(run_case case_script_sans_instance)"
if ! printf '%s' "$out" | grep -q "point de démarrage"; then
    echo "projet_hint_demarrage_script: RESULT: GREEN (aucun hint pour un script)"
else
    echo "projet_hint_demarrage_script: RESULT: RED (hint émis à tort sur un script sans instance)"
    printf '%s\n' "$out" | sed 's/^/  /'
    FAIL=1
fi

# --- case_fenetre_cablee : aucun hint (FenêtreDémarrage déclarée) --------------
out="$(run_case case_fenetre_cablee)"
if ! printf '%s' "$out" | grep -q "point de démarrage"; then
    echo "projet_hint_demarrage_cablee: RESULT: GREEN (aucun hint quand câblé)"
else
    echo "projet_hint_demarrage_cablee: RESULT: RED (hint émis à tort alors que FenêtreDémarrage est déclarée)"
    printf '%s\n' "$out" | sed 's/^/  /'
    FAIL=1
fi

# --- case_fenetre_top_level_actif : aucun hint (top-level a produit du visible)
out="$(run_case case_fenetre_top_level_actif)"
if ! printf '%s' "$out" | grep -q "point de démarrage"; then
    echo "projet_hint_demarrage_top_level_actif: RESULT: GREEN (aucun hint quand le top-level produit du visible)"
else
    echo "projet_hint_demarrage_top_level_actif: RESULT: RED (hint émis à tort alors que le top-level a produit une sortie observable)"
    printf '%s\n' "$out" | sed 's/^/  /'
    FAIL=1
fi

exit $FAIL
