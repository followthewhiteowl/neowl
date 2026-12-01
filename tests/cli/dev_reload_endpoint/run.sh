#!/usr/bin/env bash
# Harnais boîte noire pour `owl dev` — endpoint SSE `/__owl_dev/reload`
#. `GET /__owl_dev/reload` sous `owl dev` doit répondre en
# `Content-Type: text/event-stream` (flux tenu par le wrapper dev, pas par
# l'exécuteur VM). Sous `owl serve` (prod), l'endpoint n'existe PAS (404).
#
# Les deux serveurs sont gardés VIVANTS pendant les curls, puis tués à la fin
# (curler un serveur déjà mort est le piège que ce harnais évite).
#
# Fixture : tests/internal_fixtures/cli_dev/service_dev.owl.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si dev sert /__owl_dev/reload en text/event-stream ET serve
# ne le sert pas (404), 1 si rouge, 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_dev"
FICHIER="service_dev.owl"
PORT_SERVE="${OWL_SERVE_TEST_PORT:-19823}"
PORT_DEV="${OWL_DEV_TEST_PORT:-19824}"

OUT_SERVE="$(mktemp)"
OUT_DEV="$(mktemp)"

(cd "$FIXT_DIR" && "$OWL" serve "$FICHIER" --port "$PORT_SERVE") > "$OUT_SERVE" 2>&1 &
PID_SERVE=$!
(cd "$FIXT_DIR" && "$OWL" dev "$FICHIER" --port "$PORT_DEV") > "$OUT_DEV" 2>&1 &
PID_DEV=$!

attend_etat() {
    local outfile="$1" pid="$2"
    local deadline=$((SECONDS + 6))
    while [ $SECONDS -lt $deadline ]; do
        if grep -qE "en écoute|en ecoute" "$outfile" 2>/dev/null; then echo "monte"; return; fi
        if ! kill -0 "$pid" 2>/dev/null; then echo "sorti"; return; fi
        sleep 0.2
    done
    echo "timeout"
}
STATE_SERVE="$(attend_etat "$OUT_SERVE" "$PID_SERVE")"
STATE_DEV="$(attend_etat "$OUT_DEV" "$PID_DEV")"

RC=1
RAISON=""

if [ "$STATE_DEV" != "monte" ]; then
    CONTENU_DEV="$(cat "$OUT_DEV")"
    if echo "$CONTENU_DEV" | grep -qi "Usage : owl <commande>"; then
        RAISON="BONNE raison -- 'owl dev' commande inconnue (bannière d'usage), feature pas encore implémentée"
    else
        RAISON="MAUVAISE raison -- 'owl dev' n'a pas monté : $CONTENU_DEV"
    fi
elif [ "$STATE_SERVE" != "monte" ]; then
    RAISON="MAUVAISE raison -- 'owl serve' (baseline censée fonctionner déjà) n'a pas démarré : $(cat "$OUT_SERVE")"
else
    # --max-time : l'endpoint dev est un flux tenu ouvert ; on ne lit que les en-têtes.
    CT_DEV="$(curl -s -o /dev/null -D - --max-time 2 "http://127.0.0.1:$PORT_DEV/__owl_dev/reload" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    CODE_SERVE="$(curl -s -o /dev/null -w '%{http_code}' --max-time 2 "http://127.0.0.1:$PORT_SERVE/__owl_dev/reload" 2>/dev/null)"

    OK_DEV_SSE=0
    OK_SERVE_ABSENT=0
    [[ "$CT_DEV" == *"text/event-stream"* ]] && OK_DEV_SSE=1
    [ "$CODE_SERVE" = "404" ] && OK_SERVE_ABSENT=1

    if [ "$OK_DEV_SSE" = "1" ] && [ "$OK_SERVE_ABSENT" = "1" ]; then
        RC=0
        RAISON="VERT -- /__owl_dev/reload sert du text/event-stream sous dev, absent (404) sous serve"
    else
        RAISON="ROUGE -- dev_sse=$OK_DEV_SSE (Content-Type='$CT_DEV') serve_absent=$OK_SERVE_ABSENT (code=$CODE_SERVE)"
    fi
fi

kill "$PID_SERVE" "$PID_DEV" 2>/dev/null
wait "$PID_SERVE" 2>/dev/null
wait "$PID_DEV" 2>/dev/null
for P in "$PORT_SERVE" "$PORT_DEV"; do
    PID=$(netstat -ano 2>/dev/null | grep ":$P " | grep -i LISTENING | awk '{print $NF}' | head -1)
    [ -n "$PID" ] && taskkill //F //PID "$PID" >/dev/null 2>&1
done

echo "--- sortie 'owl dev' ---";   cat "$OUT_DEV"
echo "--- sortie 'owl serve' ---"; cat "$OUT_SERVE"
rm -f "$OUT_SERVE" "$OUT_DEV"

echo "--- état constaté : dev=$STATE_DEV serve=$STATE_SERVE ---"
echo "cli_dev_reload_endpoint: RESULT: $([ "$RC" = "0" ] && echo GREEN || echo RED) ($RAISON)"
exit $RC
