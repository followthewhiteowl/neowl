#!/usr/bin/env bash
# Harnais boite noire : cascade `..` sur une propriete COMPOSITE du bloc
# PROPRIETES d'un Projet. Le mecanisme de cascade declarative
# `Racine..champ = expr` existe pour les widgets (bloc PROPRIETES d'une
# Fenetre/d'un Controle) ;  l'etend au bloc PROPRIETES du Projet,
# en plus du litteral groupe `Télémétrie = { ... }`.
#
# Trois cas, tous VERT attendus post-impl (chaque projet.owl porte ses
# propres dbgVérifie* ; le harnais exige exit 0, aucun FAIL, et les PASS
# attendus) :
#
#   - case_cascade_simple               : cascade pure sur Télémétrie,
#       equivalente a la forme litterale verrouillee par
#       tests/cli/projet_telemetrie_declarative/case_active (memes valeurs,
#       demontre l'equivalence cascade / litteral).
#   - case_melange_litteral_puis_cascade : littéral complet PUIS cascade sur
#       le meme champ racine -> la cascade (posterieure) gagne sur le champ
#       qu'elle cascade, les AUTRES champs du littéral survivent (la cascade
#       MUTE l'instance en place).
#   - case_melange_cascade_puis_litteral : cascade PUIS littéral sur le meme
#       champ racine -> le littéral (posterieur) RECLONE une instance fraiche
#       et efface TOUT ce que la cascade precedente avait pose, y compris les
#       champs qu'il ne redeclare pas.
#
# Le refus du point SIMPLE (`Télémétrie.Serveur`, invariant 6) est verrouille
# a part dans tests/compile-error/projet_propriete_composite_point_simple.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les 3 cas sont VERT avec les PASS attendus ; 1 sinon
# (garde anti-regression : toute cassure future de la cascade projet, de la
# semantique de mélange, ou de l'equivalence cascade/litteral fait rougir ce
# harnais) ; 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL_BIN="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL_BIN" ]; then
    echo "projet_cascade_proprietes_composites: ERROR owl.exe introuvable: $OWL_BIN" >&2
    exit 2
fi

FAIL=0

# Verifie qu'un projet.owl compile+s'execute (exit 0), ne produit AUCUN FAIL,
# et imprime chaque PASS attendu passe en argument.
check_case_vert() {
    local nom="$1" dir="$2"; shift 2
    local out rc
    out="$("$OWL_BIN" "$dir" 2>&1)"
    rc=$?
    local ok=1
    [ "$rc" = "0" ] || ok=0
    if printf '%s' "$out" | grep -q "FAIL:"; then ok=0; fi
    local pass
    for pass in "$@"; do
        printf '%s' "$out" | grep -qF "PASS: $pass" || ok=0
    done
    if [ "$ok" = "1" ]; then
        echo "projet_cascade_${nom}: RESULT: GREEN"
        return 0
    fi
    echo "projet_cascade_${nom}: RESULT: RED (rc=$rc, attendu=0 avec les PASS, aucun FAIL)"
    echo "  --- sortie ---"
    printf '%s\n' "$out" | sed 's/^/  /'
    return 1
}

check_case_vert "simple" "$ROOT/case_cascade_simple" \
    "la cascade Télémétrie..Activée = Vrai active la télémétrie sans appel natif" \
    "Serveur écrit en cascade est lisible en cascade" \
    "Service écrit en cascade est lisible en cascade" \
    || FAIL=1

check_case_vert "melange_litteral_puis_cascade" "$ROOT/case_melange_litteral_puis_cascade" \
    "la cascade postérieure au littéral gagne sur le champ qu'elle cascade" \
    "un champ non touché par la cascade survit depuis le littéral" \
    || FAIL=1

check_case_vert "melange_cascade_puis_litteral" "$ROOT/case_melange_cascade_puis_litteral" \
    "le littéral postérieur gagne sur le champ qu'il redéclare" \
    "le littéral postérieur efface un champ posé par la cascade précédente, même non redéclaré" \
    || FAIL=1

exit $FAIL
