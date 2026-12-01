#!/usr/bin/env bash
# Harnais boite noire : DSL `Polices`/`Fonts` dans le bloc PROPRIETES de
# projet.owl (, follow-up  native PoliceCharge/FontLoad).
#
# Perimetre testable sans GUI (decision coordinator, cf. ticket) : le PARSE
# de la DSL + l'OBSERVABILITE d'erreur. Le rendu effectif dans un widget Qt
# est hors-scope agent (validation dev a l'oeil).
#
# Trois cas :
#   - case_valide    : `Polices = ["fonts/custom.ttf"]` (forme FR) sur un
#                       fichier EXISTANT -> `owl --check` doit rendre 0 erreur
#                       (rc=0, aucune entree "errors":[{...} dans le JSON --
#                       `owl --check` emet TOUJOURS son rapport JSON sur
#                       stdout, meme pour un projet propre, donc le critere
#                       n'est jamais "sortie vide").
#   - case_bilingue   : meme chose en forme EN (`Fonts = [...]`), invariant
#                       bilingue FR<->EN (CLAUDE.md regle 6.3).
#   - case_absente    : `Polices = ["fonts/inexistante.ttf"]` (chemin qui
#                       n'existe pas) -> erreur CLAIRE au demarrage pointant
#                       le chemin, pas un echec silencieux. Verifie via
#                       lancement complet (le chargement a lieu AVANT le
#                       top-level, donc au demarrage du projet, pas au seul
#                       --check statique).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les 3 cas matchent l'attendu, 1 sinon.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL_BIN="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"

if [ ! -x "$OWL_BIN" ]; then
    echo "projet_polices_dsl: ERROR owl.exe introuvable: $OWL_BIN" >&2
    exit 1
fi

FAIL=0

# --- case_valide : Polices = [...] (FR) sur fichier existant -> 0 erreur ---
# NB : `owl --check` emet TOUJOURS son rapport JSON {"files":[...]} sur
# stdout (contrat LSP), meme pour un projet 100% propre. Le critere n'est
# donc pas "sortie vide" mais "rc=0 ET aucune entree errors non-vide dans
# le JSON" (un fichier clean rend "errors":[] ; un fichier en erreur rend
# "errors":[{...).
out_valide="$("$OWL_BIN" --check "$ROOT/case_valide" 2>&1)"
rc_valide=$?
if [ "$rc_valide" = "0" ] && ! printf '%s' "$out_valide" | grep -q '"errors":\[{'; then
    echo "projet_polices_dsl_valide: RESULT: GREEN (rc=0, aucune erreur dans le JSON)"
else
    echo "projet_polices_dsl_valide: RESULT: RED (rc=$rc_valide, attendu=0 sans erreur)"
    echo "  --- sortie ---"
    printf '%s\n' "$out_valide" | sed 's/^/  /'
    FAIL=1
fi

# --- case_bilingue : Fonts = [...] (EN) sur fichier existant -> 0 erreur ---
out_bilingue="$("$OWL_BIN" --check "$ROOT/case_bilingue" 2>&1)"
rc_bilingue=$?
if [ "$rc_bilingue" = "0" ] && ! printf '%s' "$out_bilingue" | grep -q '"errors":\[{'; then
    echo "projet_polices_dsl_bilingue: RESULT: GREEN (rc=0, aucune erreur dans le JSON)"
else
    echo "projet_polices_dsl_bilingue: RESULT: RED (rc=$rc_bilingue, attendu=0 sans erreur)"
    echo "  --- sortie ---"
    printf '%s\n' "$out_bilingue" | sed 's/^/  /'
    FAIL=1
fi

# --- case_absente : chemin inexistant -> erreur CLAIRE pointant le chemin -
# Lancement complet (pas seul --check) : le chargement des polices a lieu au
# demarrage du projet, avant le top-level.
out_absente="$("$OWL_BIN" "$ROOT/case_absente" 2>&1)"
rc_absente=$?
if [ "$rc_absente" != "0" ] && printf '%s' "$out_absente" | grep -q "fonts/inexistante.ttf"; then
    echo "projet_polices_dsl_absente: RESULT: GREEN (rc=$rc_absente, chemin pointé dans le message)"
else
    echo "projet_polices_dsl_absente: RESULT: RED (rc=$rc_absente, chemin NON pointé dans le message)"
    echo "  --- sortie ---"
    printf '%s\n' "$out_absente" | sed 's/^/  /'
    FAIL=1
fi

exit $FAIL
