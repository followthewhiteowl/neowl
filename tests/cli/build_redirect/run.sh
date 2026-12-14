#!/usr/bin/env bash
# Harnais boite noire : `owl build` redirige vers l'outil de packaging dedie
# (, support #458).
#
# Avant le fix : owl.exe est runtime-only (la commande build a ete deplacee
# dans owl-build) ; `owl build` n'etait pas intercepte et tombait sur le
# fallback « lance le dossier/fichier » -> « owl: aucun point d'entree : nomme
# un fichier ... ou cree un projet.owl dans 'build' » avec EXIT 0. Trompeur
# pour qui cherche a packager : message hors-sujet, code de succes.
#
# Apres le fix : `owl build` imprime un message actionnable sur stderr qui
# renvoie vers l'outil dedie `owl-build` et la fiche `owl learn packaging`,
# et sort en 64 (code d'usage-error CLI d'owl, aligne sur les autres).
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
    echo "build_redirect: ERROR owl.exe introuvable: $OWL_BIN" >&2
    exit 1
fi

FAIL=0

out="$("$OWL_BIN" build 2>&1)"
rc=$?
ok=1

# 1. Code de sortie = 64 (usage-error CLI d'owl), PAS 0 (ancien fallback).
if [ "$rc" != 64 ]; then
    echo "build_redirect_exit: RESULT: RED (exit $rc, attendu 64)"; ok=0
fi

# 2. Le message renvoie vers l'outil dedie et la fiche packaging.
if ! printf '%s' "$out" | grep -qF "owl-build"; then
    echo "build_redirect_outil: RESULT: RED (le message ne cite pas l'outil owl-build)"; ok=0
fi
if ! printf '%s' "$out" | grep -qF "owl learn packaging"; then
    echo "build_redirect_piste: RESULT: RED (le message ne renvoie pas vers 'owl learn packaging')"; ok=0
fi

# 3. Le fallback trompeur « aucun point d'entree ... 'build' » a disparu.
if printf '%s' "$out" | grep -qF "aucun point"; then
    echo "build_redirect_fallback: RESULT: RED (fallback 'aucun point d'entree' encore atteint)"; ok=0
fi

if [ "$ok" = 1 ]; then
    echo "build_redirect: RESULT: GREEN (exit 64, renvoi owl-build + owl learn packaging)"
else
    echo "  --- sortie owl build ---"
    printf '%s\n' "$out" | sed 's/^/  /'
    FAIL=1
fi

exit $FAIL
