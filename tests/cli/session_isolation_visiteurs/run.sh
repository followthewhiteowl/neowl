#!/usr/bin/env bash
# Harnais boîte noire pour `owl serve` — preuve empirique de la session
# typée par visiteur (, acceptance 1+2) :
#   1. Isolation : deux clients distincts (deux cookie jars curl) hors
#      pair n'importe pas leur compteur -- chacun a LE SIEN.
#   2. Cookie automatique : la 1re réponse pose un cookie de session (le
#      framework le fait, le handler n'écrit jamais `Set-Cookie`) ; les
#      requêtes suivantes AVEC ce cookie relisent la MÊME session.
#
# Fixture : tests/internal_fixtures/cli_session_isolation_visiteurs/
# service_compteur_session.owl -- route GET /api/compteur, handler qui
# incrémente MoiMême..Session.nVues (un champ typé par visiteur) et le
# renvoie.
#
# Le serveur reste VIVANT pendant toute la séquence de curls (pas de
# pattern kill-before-curl) -- calqué sur tests/cli/serve_etat_persistant/
# run.sh, adapté avec deux jars de cookies distincts pour simuler deux
# visiteurs qui consultent le même service en parallèle.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Statut attendu AUJOURD'HUI (avant impl ) : la surface
# SessionStructure/MoiMême..Session n'existe pas -- `owl serve` échoue à
# la compilation. Exit code 1 avec RESULT: RED (bonne raison). Après
# impl : le service monte, la séquence de curls doit confirmer
# l'isolation + le cookie auto -- RESULT: GREEN, exit 0.
#
# NON câblé dans scripts/run_all_checks.sh tant que  n'est pas
# implémenté (romprait `make all`). L'implementer le câble une fois vert.
#
# Exit code : 0 si isolation + cookie auto confirmés (vert attendu après
# impl), 1 si rouge (bonne ou mauvaise raison -- voir sortie), 2 si
# owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_session_isolation_visiteurs"
FICHIER="service_compteur_session.owl"
PORT="${OWL_SERVE_TEST_PORT:-19211}"

OUT="$(mktemp)"
JAR_A="$(mktemp)"
JAR_B="$(mktemp)"
HDR_A1="$(mktemp)"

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
A1="" ; A2="" ; A3="" ; B1="" ; B2=""
SETCOOKIE_VU="non"
if [ "$STATE" = "monte" ]; then
    URL="http://127.0.0.1:$PORT/api/compteur"
    # Visiteur A : 1re requête capture les entêtes pour vérifier Set-Cookie.
    A1="$(curl -s -D "$HDR_A1" -c "$JAR_A" -b "$JAR_A" "$URL" 2>/dev/null)"
    if grep -qi "^Set-Cookie:" "$HDR_A1" 2>/dev/null; then
        SETCOOKIE_VU="oui"
    fi
    A2="$(curl -s -c "$JAR_A" -b "$JAR_A" "$URL" 2>/dev/null)"
    # Visiteur B : jar indépendant, entrelacé avec A pour prouver
    # qu'aucun état n'est partagé entre clients.
    B1="$(curl -s -c "$JAR_B" -b "$JAR_B" "$URL" 2>/dev/null)"
    A3="$(curl -s -c "$JAR_A" -b "$JAR_A" "$URL" 2>/dev/null)"
    B2="$(curl -s -c "$JAR_B" -b "$JAR_B" "$URL" 2>/dev/null)"
fi

CONTENU="$(cat "$OUT")"
rm -f "$OUT" "$JAR_A" "$JAR_B" "$HDR_A1"

if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
    wait "$PID" 2>/dev/null
fi

echo "cli_session_isolation_visiteurs: A=(${A1},${A2},${A3}) B=(${B1},${B2}) Set-Cookie vu sur A1: $SETCOOKIE_VU"

case "$STATE" in
    monte)
        if [ "$A1" = "1" ] && [ "$A2" = "2" ] && [ "$A3" = "3" ] \
           && [ "$B1" = "1" ] && [ "$B2" = "2" ] \
           && [ "$SETCOOKIE_VU" = "oui" ]; then
            echo "cli_session_isolation_visiteurs: RESULT: GREEN (isolation par visiteur + cookie auto confirmés)"
            RC=0
        else
            echo "cli_session_isolation_visiteurs: RESULT: RED (séquence attendue A=1,2,3 B=1,2 + Set-Cookie sur A1 -- non confirmé, voir sortie 'owl serve' ci-dessous)"
            echo "--- sortie 'owl serve' ---"
            echo "$CONTENU"
            RC=1
        fi
        ;;
    sorti)
        if echo "$CONTENU" | grep -qi "SessionStructure" && echo "$CONTENU" | grep -qi "inconnue"; then
            echo "cli_session_isolation_visiteurs: RESULT: RED (bonne raison -- SessionStructure inconnue, feat/2540 pas encore implémenté)"
        else
            echo "cli_session_isolation_visiteurs: RESULT: RED (MAUVAISE raison -- sortie inattendue, cf ci-dessus)"
            echo "--- sortie 'owl serve' ---"
            echo "$CONTENU"
        fi
        RC=1
        ;;
    timeout)
        echo "cli_session_isolation_visiteurs: RESULT: RED (timeout -- ni erreur de compilation ni montage détectés sous 5s)"
        RC=1
        ;;
esac

exit $RC
