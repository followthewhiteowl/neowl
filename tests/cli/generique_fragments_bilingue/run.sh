#!/usr/bin/env bash
# Harnais boite noire : les FRAGMENTS substitues des messages d'erreur
# generiques ({clause}, {container}) doivent suivre la langue courante, pas
# rester figes en francais en mode anglais.
#
# Bug d'origine : les templates EN de owl_errors.def etaient corrects
# (`is incompatible with`, `constrained by`, `does not implement`), MAIS le
# compilateur (src/compiler.c) construisait les valeurs substituees
# {container} (`cTrieur de cProduit`) et {clause} (`T implemente iComparable`)
# avec les mots-cles FR `de` / `implemente` meme sous `--lang en`. Resultat :
# un message mi-anglais mi-francais, violation de l'invariant bilingue (n°3).
#
# Attendu apres fix :
#   --lang en -> « cTrieur of cProduit », « T implements iComparable »,
#                et AUCUN « de »/« implemente » FR dans le message.
#   --lang fr -> inchange : « cTrieur de cProduit », « T implemente iComparable ».
#
# Rouge AVANT fix = la sortie EN contient « de »/« implemente » (fragments FR).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si tous les cas passent, 1 si au moins un diverge.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL_BIN="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"

if [ ! -x "$OWL_BIN" ]; then
    echo "generique_fragments_bilingue: ERROR owl.exe introuvable: $OWL_BIN" >&2
    exit 1
fi

# Fixture : cTrieur de T contraint « T implemente iComparable », instancie sur
# cProduit qui ne l'implemente pas. Le message exerce a la fois {container}
# (`cTrieur ... cProduit`) et {clause} (`T ... iComparable`).
FIXTURE="$OWL_ROOT/tests/compile-error/generique_contrainte_interface_non_satisfaite/entree.owl"
FAIL=0

if [ ! -f "$FIXTURE" ]; then
    echo "generique_fragments_bilingue: ERROR fixture introuvable: $FIXTURE" >&2
    exit 1
fi

# $1 = nom du cas ; $2 = flag langue ; $3 = sous-chaine attendue (grep -F) ;
# $4 = sous-chaine INTERDITE (grep -F, vide = pas de controle).
run_case() {
    local name="$1" langflag="$2" expected="$3" forbidden="$4" out

    out="$("$OWL_BIN" $langflag --check "$FIXTURE" 2>&1)"

    if ! printf '%s' "$out" | grep -qF "$expected"; then
        echo "generique_fragments_bilingue_${name}: RESULT: RED (attendu absent : '$expected')"
        printf '%s\n' "$out" | sed 's/^/  /'
        FAIL=1
        return
    fi
    if [ -n "$forbidden" ] && printf '%s' "$out" | grep -qF "$forbidden"; then
        echo "generique_fragments_bilingue_${name}: RESULT: RED (fragment interdit present : '$forbidden')"
        printf '%s\n' "$out" | sed 's/^/  /'
        FAIL=1
        return
    fi
    echo "generique_fragments_bilingue_${name}: RESULT: GREEN"
}

# --- Mode anglais : fragments EN, zero fragment FR ---
run_case "en_container" "--lang en" "cTrieur of cProduit"       " de "
run_case "en_clause"    "--lang en" "T implements iComparable"  "implemente"

# --- Mode francais : temoin de non-regression (fragments FR intacts) ---
run_case "fr_container" "--lang fr" "cTrieur de cProduit"       ""
run_case "fr_clause"    "--lang fr" "T implemente iComparable"  ""

exit $FAIL
