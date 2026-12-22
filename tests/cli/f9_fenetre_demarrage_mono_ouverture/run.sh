#!/usr/bin/env bash
# Harnais boite noire : F9 (lancement FICHIER d'un fichier-fenetre pur,
# `owl <FEN>`) ouvre la fenetre EXACTEMENT une fois, meme quand un projet.owl
# voisin la designe comme FenetreDemarrage. Chaque cas est joue en SOUS-PROCESS
# (le harnais `owl test` in-process mele les flux et ne distingue pas un
# lancement CLI reel).
#
# Mecanisme du bug : `owl FEN_X.owl` sur un fichier-fenetre pur
# declenche le GO-mode auto-open (main.c, go_local_postrun). Quand le dossier
# contient un projet.owl avec `FenetreDemarrage = FEN_X`, le lancement est
# resolu en mode projet (projet.owl ancetre) et project_run ouvre EN PLUS la
# fenetre de demarrage -> double ouverture (ouvre #1, ferme, ouvre #2). Le fix
# reserve l'ouverture de la FenetreDemarrage au lancement PROJET reel (entree =
# projet.owl, `owl <dossier>` / Ctrl+F9), pas au lancement fichier-isole F9.
#
# Mesure (independante du blocage GUI) : la fenetre se referme elle-meme depuis
# FinInitialisation (Ferme()) et trace "OUVERTURE_MARQUEUR" a chaque ouverture.
# On compte les marqueurs dans la sortie. Execution GUI reelle
# (TestModeHeadless(Faux) cote projet, defaut reel cote script) sous
# QT_QPA_PLATFORM=offscreen, bornee par timeout (meme pattern que
# tests/cli/renvoyer_exit_code/run.sh case_projet_fenetre_fermeture).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si tous les cas matchent le compte attendu, 1 sinon.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL_BIN="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"

if [ ! -x "$OWL_BIN" ]; then
    echo "f9_fenetre_demarrage_mono_ouverture: ERROR owl.exe introuvable: $OWL_BIN" >&2
    exit 1
fi

FAIL=0

# $1 = nom du cas, $2 = cible (fichier .owl ou dossier), $3 = nb d'ouvertures attendu
run_case() {
    local name="$1" target="$2" expected="$3"
    local out count
    out="$(QT_QPA_PLATFORM=offscreen timeout 20 "$OWL_BIN" "$ROOT/$target" 2>&1)"
    count="$(printf '%s\n' "$out" | grep -c 'OUVERTURE_MARQUEUR')"

    if [ "$count" = "$expected" ]; then
        echo "f9_mono_ouverture_${name}: RESULT: GREEN (ouvertures=$count, attendu=$expected)"
    else
        echo "f9_mono_ouverture_${name}: RESULT: RED (ouvertures=$count, attendu=$expected)"
        echo "  --- sortie ---"
        printf '%s\n' "$out" | sed 's/^/  /'
        FAIL=1
    fi
}

# Mode FICHIER (F9) avec projet.owl voisin designant la FEN : UNE ouverture.
# C'est le cas du bug (ouvrait 2x avant ).
run_case "fichier_avec_projet" "case_fichier_avec_projet/FEN_X.owl" 1

# Mode PROJET (Ctrl+F9) : la FenetreDemarrage ouvre une fois (inchange).
run_case "projet" "case_projet" 1

# Mode FICHIER sans projet.owl (GO-mode seul) : une ouverture (non-regression).
run_case "fichier_sans_projet" "case_fichier_sans_projet/FEN_X.owl" 1

exit $FAIL
