#!/usr/bin/env bash
# Harnais boîte noire pour `owl serve` — preuve empirique 
# (acceptance 5, sécurité du mode sessionCookie) :
#   1. Cookie TRAFIQUÉ (un octet modifié côté client) -> REJETÉ : le
#      serveur retombe sur une session FRAÎCHE (compteur reparti à 1),
#      jamais sur la donnée trafiquée.
#   2. Dépassement de la taille raisonnable d'un cookie (~4 Ko, ici on
#      pousse une charge de 5000 octets dans la session) -> ERREUR
#      RUNTIME CLAIRE (code d'état d'erreur HTTP), jamais une troncature
#      muette qui renverrait une taille tronquée sans le signaler.
#
# Fixture : tests/internal_fixtures/cli_session_securite_cookie/
# service_securite_cookie.owl -- GET /api/compteur (compteur simple) et
# GET /api/gonfle (écrit 5000 octets dans la session).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Statut attendu AUJOURD'HUI (avant impl ) : rouge -- surface
# SessionStructure/SessionParamètres inconnue. NON câblé dans
# scripts/run_all_checks.sh tant que  n'est pas implémenté.
#
# NOTE RECETTE MANUELLE (pas 100% automatisable headless) : la vérification
# "code d'erreur HTTP propre" dépend du code d'état exact choisi par
# l'implémentation (ex. 400 ou 413) -- ce script vérifie large (tout code
# >= 400, PAS 200 avec une taille tronquée silencieuse). Affiner le test
# une fois le code d'état figé par l'implementer.
#
# Exit code : 0 si les deux sous-cas matchent (vert attendu après impl), 1
# si rouge (bonne ou mauvaise raison), 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_session_securite_cookie"
FICHIER="service_securite_cookie.owl"
PORT="${OWL_SERVE_TEST_PORT:-19231}"

OUT="$(mktemp)"
JAR="$(mktemp)"

(cd "$FIXT_DIR" && "$OWL" serve "$FICHIER" --port "$PORT") > "$OUT" 2>&1 &
PID=$!

DEADLINE=$((SECONDS + 5))
STATE="timeout"
while [ $SECONDS -lt $DEADLINE ]; do
    if grep -qE "en écoute|en ecoute" "$OUT" 2>/dev/null; then STATE="monte"; break; fi
    if ! kill -0 "$PID" 2>/dev/null; then STATE="sorti"; break; fi
    sleep 0.2
done

RC=1
R1="" ; R_TAMPER="" ; CODE_GONFLE=""
if [ "$STATE" = "monte" ]; then
    URL_COMPTEUR="http://127.0.0.1:$PORT/api/compteur"
    URL_GONFLE="http://127.0.0.1:$PORT/api/gonfle"

    # Sous-cas 1 : trafiquage. On capture le cookie de session directement
    # dans l'en-tête Set-Cookie (le jar Netscape préfixe les cookies HttpOnly
    # par '#HttpOnly_', fragile à filtrer), puis on renvoie la requête avec un
    # cookie dont la signature est cassée (suffixe ajouté à la valeur).
    RESP1="$(curl -s -D - "$URL_COMPTEUR" 2>/dev/null)"
    R1="$(printf '%s' "$RESP1" | tail -1 | tr -d '\r')"
    COOKIE="$(printf '%s' "$RESP1" | grep -i '^set-cookie:' | sed -E 's/.*owlsession=([^;]+).*/\1/I' | tr -d '\r')"
    TAMPER="${COOKIE}TRAFIQUE"
    R_TAMPER="$(curl -s -H "Cookie: owlsession=$TAMPER" "$URL_COMPTEUR" 2>/dev/null | tr -d '\r')"

    # Sous-cas 2 : dépassement de taille -- code d'état HTTP de la réponse
    # (session fraîche ; la charge de 5000 octets fait dépasser ~4 Ko au cookie).
    CODE_GONFLE="$(curl -s -o /dev/null -w '%{http_code}' "$URL_GONFLE" 2>/dev/null)"
fi

CONTENU="$(cat "$OUT")"
rm -f "$OUT" "$JAR"

if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
    wait "$PID" 2>/dev/null
fi

echo "cli_session_securite_cookie: R1=$R1 R_tamper=$R_TAMPER code_gonfle=$CODE_GONFLE"

case "$STATE" in
    monte)
        TAMPER_OK=0
        if [ "$R1" = "1" ] && [ "$R_TAMPER" != "" ] && [ "$R_TAMPER" != "2" ]; then
            TAMPER_OK=1
        fi
        GONFLE_OK=0
        if [ -n "$CODE_GONFLE" ] && [ "$CODE_GONFLE" -ge 400 ] 2>/dev/null; then
            GONFLE_OK=1
        fi
        if [ "$TAMPER_OK" = "1" ] && [ "$GONFLE_OK" = "1" ]; then
            echo "cli_session_securite_cookie: RESULT: GREEN (tamper rejeté + dépassement de taille signalé)"
            RC=0
        else
            echo "cli_session_securite_cookie: RESULT: RED (tamper_ok=$TAMPER_OK gonfle_ok=$GONFLE_OK -- voir sortie 'owl serve' ci-dessous)"
            echo "--- sortie 'owl serve' ---"
            echo "$CONTENU"
            RC=1
        fi
        ;;
    sorti)
        if echo "$CONTENU" | grep -qi "SessionStructure" && echo "$CONTENU" | grep -qi "inconnue"; then
            echo "cli_session_securite_cookie: RESULT: RED (bonne raison -- SessionStructure inconnue, feat/2540 pas encore implémenté)"
        else
            echo "cli_session_securite_cookie: RESULT: RED (MAUVAISE raison -- sortie inattendue, cf ci-dessous)"
            echo "--- sortie 'owl serve' ---"
            echo "$CONTENU"
        fi
        RC=1
        ;;
    timeout)
        echo "cli_session_securite_cookie: RESULT: RED (timeout -- ni erreur de compilation ni montage détectés sous 5s)"
        RC=1
        ;;
esac

exit $RC
