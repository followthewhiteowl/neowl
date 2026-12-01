#!/usr/bin/env bash
# Harnais boîte noire pour `owl serve` — preuve empirique 
# (acceptance 3) : au 1er appel d'un visiteur (aucun cookie de session
# encore posé), les champs de la session valent leurs défauts
# déterministes -- entier 0, chaîne "", booléen Faux -- jamais de null
# surprise.
#
# Fixture : tests/internal_fixtures/cli_session_defauts_premier_appel/
# service_defauts_session.owl -- le handler relit les 3 champs sans les
# modifier et les renvoie concaténés "nVisites|sPseudo|bAbonneLettre".
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Statut attendu AUJOURD'HUI (avant impl ) : rouge -- surface
# SessionStructure/MoiMême..Session inconnue. NON câblé dans
# scripts/run_all_checks.sh tant que  n'est pas implémenté.
#
# Exit code : 0 si la réponse vaut exactement "0||0" (coercion chaîne du
# booléen Faux par défaut = "0", cf. coercion déjà existante dans le
# langage -- vert attendu après impl), 1 si rouge (bonne ou mauvaise
# raison), 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_session_defauts_premier_appel"
FICHIER="service_defauts_session.owl"
PORT="${OWL_SERVE_TEST_PORT:-19212}"

OUT="$(mktemp)"
JAR="$(mktemp)"

(cd "$FIXT_DIR" && "$OWL" serve "$FICHIER" --port "$PORT") > "$OUT" 2>&1 &
PID=$!

DEADLINE=$((SECONDS + 5))
STATE="timeout"
while [ $SECONDS -lt $DEADLINE ]; do
    if grep -qE "en écoute|en ecoute" "$OUT" 2>/dev/null; then
        STATE="monte"
        break
    fi
    if ! kill -0 "$PID" 2>/dev/null; then
        STATE="sorti"
        break
    fi
    sleep 0.2
done

RC=1
REPONSE=""
if [ "$STATE" = "monte" ]; then
    REPONSE="$(curl -s -c "$JAR" -b "$JAR" "http://127.0.0.1:$PORT/api/profil" 2>/dev/null)"
fi

CONTENU="$(cat "$OUT")"
rm -f "$OUT" "$JAR"

if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
    wait "$PID" 2>/dev/null
fi

echo "cli_session_defauts_premier_appel: réponse observée = '$REPONSE'"

case "$STATE" in
    monte)
        if [ "$REPONSE" = "0||0" ]; then
            echo "cli_session_defauts_premier_appel: RESULT: GREEN (défauts déterministes confirmés)"
            RC=0
        else
            echo "cli_session_defauts_premier_appel: RESULT: RED (attendu '0||0' -- voir sortie 'owl serve' ci-dessous)"
            echo "--- sortie 'owl serve' ---"
            echo "$CONTENU"
            RC=1
        fi
        ;;
    sorti)
        if echo "$CONTENU" | grep -qi "SessionStructure" && echo "$CONTENU" | grep -qi "inconnue"; then
            echo "cli_session_defauts_premier_appel: RESULT: RED (bonne raison -- SessionStructure inconnue, feat/2540 pas encore implémenté)"
        else
            echo "cli_session_defauts_premier_appel: RESULT: RED (MAUVAISE raison -- sortie inattendue, cf ci-dessous)"
            echo "--- sortie 'owl serve' ---"
            echo "$CONTENU"
        fi
        RC=1
        ;;
    timeout)
        echo "cli_session_defauts_premier_appel: RESULT: RED (timeout -- ni erreur de compilation ni montage détectés sous 5s)"
        RC=1
        ;;
esac

exit $RC
