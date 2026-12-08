#!/usr/bin/env bash
# Harnais boîte noire : DSL `WebserviceDémarrage`/`StartupWebservice` dans le
# bloc PROPRIETES de projet.owl -- référence typée (sans
# guillemets) vers une instance `est un ServiceREST` d'un compagnon, miroir
# exact de `FenêtreDémarrage`.
#
# Périmètre testable sans serveur réel (décision coordinator, cf. ticket) :
# le PARSE de la DSL + les gardes compile-time (exclusion mutuelle,
# référence invalide). Le démarrage effectif du serveur via `owl .` est
# couvert à part dans tests/cli/webservice_demarrage_run/.
#
# Cinq cas :
#   - case_valide_fr   : `WebserviceDémarrage = ServiceDemo` (forme FR) sur
#                         un compagnon ServiceREST existant -> `owl --check`
#                         doit rendre 0 erreur.
#   - case_valide_en   : même chose en forme EN (`StartupWebservice`),
#                         invariant bilingue FR<->EN (CLAUDE.md règle 6.3).
#   - case_exclusion   : `FenêtreDémarrage` ET `WebserviceDémarrage`
#                         renseignés ensemble -> erreur de compilation CLAIRE
#                         nommant les deux champs (pas juste "champ
#                         inconnu" -- un projet est lourd OU web, pas les
#                         deux).
#   - case_ref_inexistante      : `WebserviceDémarrage` pointe une instance
#                                  qui n'existe dans aucun compagnon ->
#                                  erreur CLAIRE nommant l'identifiant.
#   - case_ref_type_incompatible : `WebserviceDémarrage` pointe une instance
#                                   qui N'EST PAS un ServiceREST -> erreur
#                                   CLAIRE nommant le type incompatible.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les 5 cas matchent l'attendu, 1 sinon.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL_BIN="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"

if [ ! -x "$OWL_BIN" ]; then
    echo "webservice_demarrage_dsl: ERROR owl.exe introuvable: $OWL_BIN" >&2
    exit 1
fi

FAIL=0

# --- case_valide_fr : WebserviceDémarrage = ... (FR) -> 0 erreur ---
# NB : `owl --check` émet TOUJOURS son rapport JSON {"files":[...]} sur
# stdout (contrat LSP), même pour un projet propre. Le critère n'est donc
# pas "sortie vide" mais "rc=0 ET aucune entrée errors non-vide".
out_fr="$("$OWL_BIN" --check "$ROOT/case_valide_fr" 2>&1)"
rc_fr=$?
if [ "$rc_fr" = "0" ] && ! printf '%s' "$out_fr" | grep -q '"errors":\[{'; then
    echo "webservice_demarrage_dsl_valide_fr: RESULT: GREEN (rc=0, aucune erreur)"
else
    echo "webservice_demarrage_dsl_valide_fr: RESULT: RED (rc=$rc_fr, attendu=0 sans erreur)"
    printf '%s\n' "$out_fr" | sed 's/^/  /'
    FAIL=1
fi

# --- case_valide_en : StartupWebservice = ... (EN) -> 0 erreur ---
out_en="$("$OWL_BIN" --check "$ROOT/case_valide_en" 2>&1)"
rc_en=$?
if [ "$rc_en" = "0" ] && ! printf '%s' "$out_en" | grep -q '"errors":\[{'; then
    echo "webservice_demarrage_dsl_valide_en: RESULT: GREEN (rc=0, aucune erreur)"
else
    echo "webservice_demarrage_dsl_valide_en: RESULT: RED (rc=$rc_en, attendu=0 sans erreur)"
    printf '%s\n' "$out_en" | sed 's/^/  /'
    FAIL=1
fi

# --- case_exclusion : FenêtreDémarrage + WebserviceDémarrage ensemble ---
# Message CLAIR attendu : rejet ET nomme les deux champs, sans se contenter
# du message générique "champ inconnu sur type Projet" (qui mentionnerait
# FenêtreDémarrage par coïncidence dans sa liste "Champs disponibles" sans
# qu'aucune garde d'exclusion n'ait réellement tourné -- piège coïncidence,
# cf. test-writing-pitfalls section 3 cas B).
out_excl="$("$OWL_BIN" --check "$ROOT/case_exclusion" 2>&1)"
rc_excl=$?
if [ "$rc_excl" != "0" ] \
    && printf '%s' "$out_excl" | grep -q "FenêtreDémarrage" \
    && printf '%s' "$out_excl" | grep -q "WebserviceDémarrage" \
    && ! printf '%s' "$out_excl" | grep -q "inconnu sur type Projet"; then
    echo "webservice_demarrage_dsl_exclusion: RESULT: GREEN (rejet nommant les deux champs)"
else
    echo "webservice_demarrage_dsl_exclusion: RESULT: RED (rc=$rc_excl, message pas encore spécifique à l'exclusion)"
    printf '%s\n' "$out_excl" | sed 's/^/  /'
    FAIL=1
fi

# --- case_ref_inexistante : référence vers une instance absente ---
out_abs="$("$OWL_BIN" --check "$ROOT/case_ref_inexistante" 2>&1)"
rc_abs=$?
if [ "$rc_abs" != "0" ] \
    && printf '%s' "$out_abs" | grep -q "ServiceInexistant" \
    && ! printf '%s' "$out_abs" | grep -q "inconnu sur type Projet"; then
    echo "webservice_demarrage_dsl_ref_inexistante: RESULT: GREEN (rejet nommant l'identifiant absent)"
else
    echo "webservice_demarrage_dsl_ref_inexistante: RESULT: RED (rc=$rc_abs, identifiant absent non pointé)"
    printf '%s\n' "$out_abs" | sed 's/^/  /'
    FAIL=1
fi

# --- case_ref_type_incompatible : référence vers un type non-ServiceREST ---
out_incompat="$("$OWL_BIN" --check "$ROOT/case_ref_type_incompatible" 2>&1)"
rc_incompat=$?
if [ "$rc_incompat" != "0" ] \
    && printf '%s' "$out_incompat" | grep -q "styleBouton" \
    && ! printf '%s' "$out_incompat" | grep -q "inconnu sur type Projet"; then
    echo "webservice_demarrage_dsl_ref_type_incompatible: RESULT: GREEN (rejet nommant le type incompatible)"
else
    echo "webservice_demarrage_dsl_ref_type_incompatible: RESULT: RED (rc=$rc_incompat, type incompatible non pointé)"
    printf '%s\n' "$out_incompat" | sed 's/^/  /'
    FAIL=1
fi

exit $FAIL
