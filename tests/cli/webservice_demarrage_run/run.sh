#!/usr/bin/env bash
# Harnais boîte noire : LE CŒUR du ticket  -- `owl .` / `owl <dir>`
# (= ce que fait F9) sur un projet dont `WebserviceDémarrage` est renseigné
# doit DÉMARRER le service web (bloquant, défaut 127.0.0.1:8080 comme
# `owl serve`), pas sortir en 0.
#
# DIFFÉRENCE CLÉ avec tests/cli/serve/run.sh (, dont ce harnais est
# le calque) : on lance `owl <dossier>` (run projet), JAMAIS `owl serve`.
# C'est tout l'objet du ticket : F9 == `owl .` doit désormais servir de
# lui-même, sans commande explicite.
#
# Fixture : tests/cli/webservice_demarrage_run/{projet.owl, service.owl}.
# `service.owl` déclare un ServiceREST avec une route GET /api/ping ->
# "pong". On vérifie une VRAIE requête HTTP (pas juste la ligne "en
# écoute"), puis on tue le process proprement.
#
# PORT surchargeable par OWL_SERVE_TEST_PORT (--port passthrough sur `owl .`,
# meme grammaire qu'owl serve, livre par ) : parallel-safe sous
# l'ordonnanceur -jN de , pas de collision 8080 entre harnais concurrents.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si le service monte et répond 200 sur /api/ping (vert
# attendu après impl), 1 si le projet sort en 0 sans rien servir (bug
#  reproduit) ou si le résultat est inattendu, 2 si owl.exe
# introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

# shellcheck source=tests/cli/serve/_lib.sh
. "$ROOT/../serve/_lib.sh"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

# Port surchargeable via OWL_SERVE_TEST_PORT (parallel-safe sous l'ordonnanceur
# -jN de ) : `owl .` accepte desormais --port, meme grammaire qu'owl serve.
PORT="${OWL_SERVE_TEST_PORT:-8080}"

OUT="$(mktemp)"

# Lance `owl .` (run projet, PAS `owl serve`) en tâche de fond, CWD = dossier
# du projet -- exactement ce que F9 déclenche sur un fichier projet.owl
# ouvert dans l'éditeur.
(cd "$ROOT" && "$OWL" . --port "$PORT") > "$OUT" 2>&1 &
PID=$!

# Attente bornée : soit le process meurt vite (sortie 0 sans rien servir =
# bug reproduit, ou erreur de compilation -- rouge attendu aujourd'hui), soit
# il imprime la ligne de montage et reste vivant en attente de Ctrl-C (vert
# attendu après impl). Budget généreux par défaut (helper) pour absorber le
# cold-start Defender ; retour immédiat dès le montage.
serve_wait_mount "$OUT" "" "$PID"
case $? in
    0) STATE="monte"   ;;
    1) STATE="sorti"   ;;
    *) STATE="timeout" ;;
esac

RC=1
BODY=""
HTTP_CODE=""
if [ "$STATE" = "monte" ]; then
    BODY="$(curl -s "http://127.0.0.1:$PORT/api/ping" 2>/dev/null)"
    HTTP_CODE="$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT/api/ping" 2>/dev/null)"
fi

# Nettoyage systématique : jamais de serveur de test qui continue à tourner
# après ce script, quel que soit l'état constaté.
serve_teardown "$PID"

CONTENU="$(cat "$OUT")"
rm -f "$OUT"

echo "--- sortie 'owl .' ---"
echo "$CONTENU"
echo "--- état constaté : $STATE ---"

case "$STATE" in
    monte)
        if [ "$HTTP_CODE" = "200" ] && [ "$BODY" = "pong" ]; then
            echo "webservice_demarrage_run: RESULT: GREEN (owl . a démarré le service, GET /api/ping -> 200 pong)"
            RC=0
        else
            echo "webservice_demarrage_run: RESULT: RED (service monté mais requête inattendue : code=$HTTP_CODE body=[$BODY])"
            RC=1
        fi
        ;;
    sorti)
        echo "webservice_demarrage_run: RESULT: RED (le process est sorti sans servir -- cf sortie ci-dessus)"
        RC=1
        ;;
    timeout)
        echo "webservice_demarrage_run: RESULT: RED (timeout -- ni erreur de compilation ni montage détectés dans le budget)"
        RC=1
        ;;
esac

exit $RC
