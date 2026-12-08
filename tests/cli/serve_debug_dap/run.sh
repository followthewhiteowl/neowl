#!/usr/bin/env bash
# Harnais boîte noire pour `owl serve --debug` ( Lot 1) : un
# breakpoint posé dans le handler `surRequête` d'un ServiceREST doit être
# atteint quand une VRAIE requête HTTP arrive -- la VM pause, on inspecte,
# `continue` relâche le handler, la réponse part. Le serveur doit SURVIVRE
# (une 2e requête re-pause au même point), et `owl serve` SANS `--debug`
# doit rester inchangé (jamais de pause, jamais d'attente du protocole).
#
# AUJOURD'HUI (--debug non reconnu par `owl serve`) : le process sort
# immédiatement avec « owl serve : argument inconnu '--debug' » (exit 2).
# C'est le rouge attendu -- la feature n'existe pas encore (Lot 1 du
# ticket). Après impl : toute la séquence ci-dessous doit passer au vert.
#
# Protocole piloté : celui déjà livré par src/debug_stdio.c (« owl-debug-
# stdio » v0.1 -- JSON ligne-à-ligne SANS framing Content-Length, PAS le
# protocole DAP complet que parle owl-dap.exe). Évènement `hello` au
# démarrage, commandes `set_breakpoint` / `run` / `continue` / `get_locals`
# / `get_stack`, évènement asynchrone `stopped`. Voir spec_conflicts dans le
# rapport du ticket pour l'ambiguïté « DAP complet vs ce protocole » et le
# mélange logs humains / JSON sur le même flux stdout (démontré en
# prototype : une ligne Trace() peut s'intercaler entre deux messages
# JSON -- ce harnais filtre donc toute ligne qui ne commence pas par '{').
#
# Fixture : tests/cli/serve_debug_dap/{projet.owl, service.owl} -- calque
# de webservice_demarrage_run, route GET /api/ping dont le
# handler a une ligne de calcul isolée (service.owl:18, `message est une
# chaîne = "pong"`) pour y poser un point d'arrêt identifiable. Le
# breakpoint est posé SANS le champ "file" (wildcard owl_debug_set_breakpoint,
# cf. src/debug_api.c:bp_match) : ça évite de parier sur le format exact
# (absolu/relatif, slash) du chemin que le serveur-sous-projet enregistrera
# en interne -- forme indécidable sans l'impl, cf. spec_conflicts.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si toute la séquence passe (vert attendu après impl Lot 1),
# 1 si une étape échoue ou diverge (rouge, bonne ou mauvaise raison selon le
# message), 2 si owl.exe introuvable.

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

PORT="${OWL_SERVE_TEST_PORT:-19623}"
PORT2=$((PORT + 1))
BP_LINE=18   # service.owl:18 -- `message est une chaîne = "pong"`

DBG_PID=""
PLAIN_PID=""
ERR_LOG="$(mktemp)"

cleanup() {
    serve_teardown "$DBG_PID"
    serve_teardown "$PLAIN_PID"
    rm -f "$ERR_LOG" 2>/dev/null
}
trap cleanup EXIT

RC=1
STEP="init"
RAISON=""

fail() {
    STEP="$1"
    RAISON="$2"
}

# Lit une ligne JSON sur le fd de lecture du coproc en ignorant toute ligne
# qui ne commence pas par '{' (logs humains interleaved -- "en écoute",
# Trace(), ...). Timeout cumulatif $1 secondes. Résultat dans $REPLY_JSON.
read_json_line() {
    local budget="$1"
    local deadline=$(( $(date +%s) + budget ))
    REPLY_JSON=""
    # Si le process est deja mort (sortie quasi-immediate -- ex. "--debug" non
    # reconnu AUJOURD'HUI), bash a deja reape le coprocess et desalloue le
    # tableau OWLDBG -- sous `set -u`, le referencer leverait "unbound
    # variable" au lieu de laisser l'appelant diagnostiquer la mort du
    # process. On traite ca comme un EOF immediat (return 1).
    if [ -z "${OWLDBG[0]+x}" ]; then return 1; fi
    while :; do
        local now=$(date +%s)
        if [ "$now" -ge "$deadline" ]; then return 1; fi
        if [ -z "${OWLDBG[0]+x}" ]; then return 1; fi
        if ! IFS= read -r -t 1 -u "${OWLDBG[0]}" line; then
            # timeout de la lecture elementaire (1s) : re-boucle si budget restant,
            # EOF (process mort) : read renverra aussi >0 en continu -> on sort
            # sur deadline ou sur detection de process mort par l'appelant.
            continue
        fi
        case "$line" in
            \{*) REPLY_JSON="$line"; return 0 ;;
            *) : ;;  # ligne non-JSON (log humain), ignoree
        esac
    done
}

# --- Phase 1 : `owl serve --debug` piloté en protocole stdio -------------

coproc OWLDBG { "$OWL" serve --debug "$ROOT" --port "$PORT" 2>"$ERR_LOG"; }
DBG_PID="$OWLDBG_PID"

if ! read_json_line 5; then
    sleep 0.3
    if kill -0 "$DBG_PID" 2>/dev/null; then
        fail "hello" "timeout en attendant l'event hello, process toujours vivant -- --debug reconnu mais protocole stdio absent du mode serve ?"
    else
        ERRTXT="$(cat "$ERR_LOG" 2>/dev/null)"
        if echo "$ERRTXT" | grep -q "argument inconnu '--debug'"; then
            fail "hello" "RED ATTENDU AUJOURD'HUI -- '--debug' non reconnu par 'owl serve' : $ERRTXT"
        else
            fail "hello" "process sorti avant le hello, raison inattendue : $ERRTXT"
        fi
    fi
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi
HELLO="$REPLY_JSON"
case "$HELLO" in
    *'"event":"hello"'*) : ;;
    *) fail "hello" "ligne recue n'est pas l'event hello attendu : $HELLO"
       echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
       exit 1
       ;;
esac

# Pose le breakpoint SANS "file" (wildcard, cf. commentaire d'en-tete).
printf '{"id":1,"cmd":"set_breakpoint","args":{"line":%d}}\n' "$BP_LINE" >&"${OWLDBG[1]}"
if ! read_json_line 4; then
    fail "set_breakpoint" "pas de reponse a set_breakpoint"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi
case "$REPLY_JSON" in
    *'"id":1'*'"ok":true'*) : ;;
    *) fail "set_breakpoint" "reponse inattendue : $REPLY_JSON"
       echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
       exit 1
       ;;
esac

# Libere le gate de demarrage (debug_stdio_wait_for_run cote runtime).
printf '{"id":2,"cmd":"run"}\n' >&"${OWLDBG[1]}"
if ! read_json_line 4; then
    fail "run" "pas de reponse a run"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi
case "$REPLY_JSON" in
    *'"id":2'*'"ok":true'*) : ;;
    *) fail "run" "reponse inattendue : $REPLY_JSON"
       echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
       exit 1
       ;;
esac

# Laisse le serveur finir son montage (bind socket) avant de taper dessus.
sleep 0.5

# --- Requete HTTP n'1 : doit mettre la VM en pause sur le breakpoint -----

BODY1="$(mktemp)"
CODE1_FILE="$(mktemp)"
( curl -s -o "$BODY1" -w '%{http_code}' "http://127.0.0.1:$PORT/api/ping" > "$CODE1_FILE" 2>/dev/null ) &
CURL1_PID=$!

if ! read_json_line 8; then
    fail "stopped_1" "aucun event recu sous 8s apres la requete HTTP n'1 (pas de pause -- breakpoint non atteint ?)"
    kill "$CURL1_PID" 2>/dev/null; wait "$CURL1_PID" 2>/dev/null
    rm -f "$BODY1" "$CODE1_FILE"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi
STOPPED1="$REPLY_JSON"
case "$STOPPED1" in
    *'"event":"stopped"'*'"reason":"breakpoint"'*"\"line\":$BP_LINE}"*) : ;;
    *) fail "stopped_1" "event recu n'est pas le StoppedEvent attendu (reason=breakpoint, line=$BP_LINE) : $STOPPED1"
       kill "$CURL1_PID" 2>/dev/null; wait "$CURL1_PID" 2>/dev/null
       rm -f "$BODY1" "$CODE1_FILE"
       echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
       exit 1
       ;;
esac

# Pendant la pause, la requete HTTP DOIT rester en attente (pas de reponse
# tant qu'on n'a pas fait continue) -- c'est le coeur du contrat serveur.
if ! kill -0 "$CURL1_PID" 2>/dev/null; then
    fail "stopped_1_pending" "la requete HTTP n'1 s'est terminee AVANT le continue -- le handler n'a pas vraiment pause (ou la pause ne bloque pas la reponse)"
    rm -f "$BODY1" "$CODE1_FILE"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi

# Inspection en pause (souhaitable, non bloquant pour le verdict global) :
# stack + locals via l'API debug existante. Un echec ici est journalise
# mais ne fait pas echouer le harnais (cf. spec_conflicts du rapport --
# la forme exacte de la frame handler n'est pas cadree par ce ticket).
printf '{"id":3,"cmd":"get_stack"}\n' >&"${OWLDBG[1]}"
if read_json_line 3; then
    echo "serve_debug_dap: INFO get_stack en pause : $REPLY_JSON"
else
    echo "serve_debug_dap: INFO get_stack sans reponse sous 3s (non bloquant)"
fi
printf '{"id":4,"cmd":"get_locals","args":{"frame":0}}\n' >&"${OWLDBG[1]}"
if read_json_line 3; then
    echo "serve_debug_dap: INFO get_locals en pause : $REPLY_JSON"
else
    echo "serve_debug_dap: INFO get_locals sans reponse sous 3s (non bloquant)"
fi

# --- continue -> le handler reprend, la reponse HTTP doit partir --------

printf '{"id":5,"cmd":"continue"}\n' >&"${OWLDBG[1]}"
if ! read_json_line 4; then
    fail "continue_1" "pas de reponse a continue"
    kill "$CURL1_PID" 2>/dev/null; wait "$CURL1_PID" 2>/dev/null
    rm -f "$BODY1" "$CODE1_FILE"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi
case "$REPLY_JSON" in
    *'"id":5'*'"ok":true'*) : ;;
    *) fail "continue_1" "reponse inattendue : $REPLY_JSON"
       kill "$CURL1_PID" 2>/dev/null; wait "$CURL1_PID" 2>/dev/null
       rm -f "$BODY1" "$CODE1_FILE"
       echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
       exit 1
       ;;
esac

wait "$CURL1_PID" 2>/dev/null
CODE1="$(cat "$CODE1_FILE" 2>/dev/null)"
BODY1_TXT="$(cat "$BODY1" 2>/dev/null)"
rm -f "$BODY1" "$CODE1_FILE"

if [ "$CODE1" != "200" ] || [ "$BODY1_TXT" != "pong" ]; then
    fail "response_1" "reponse HTTP n'1 inattendue apres continue : code=$CODE1 body=[$BODY1_TXT]"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi

# --- Requete HTTP n'2 : le serveur doit SURVIVRE et re-pauser -----------

BODY2="$(mktemp)"
CODE2_FILE="$(mktemp)"
( curl -s -o "$BODY2" -w '%{http_code}' "http://127.0.0.1:$PORT/api/ping" > "$CODE2_FILE" 2>/dev/null ) &
CURL2_PID=$!

if ! read_json_line 8; then
    fail "stopped_2" "aucun event recu sous 8s apres la requete HTTP n'2 -- le serveur n'a pas survecu / ne re-pause pas (mode one-shot ?)"
    kill "$CURL2_PID" 2>/dev/null; wait "$CURL2_PID" 2>/dev/null
    rm -f "$BODY2" "$CODE2_FILE"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi
STOPPED2="$REPLY_JSON"
case "$STOPPED2" in
    *'"event":"stopped"'*'"reason":"breakpoint"'*"\"line\":$BP_LINE}"*) : ;;
    *) fail "stopped_2" "event recu n'est pas le StoppedEvent attendu (2e requete) : $STOPPED2"
       kill "$CURL2_PID" 2>/dev/null; wait "$CURL2_PID" 2>/dev/null
       rm -f "$BODY2" "$CODE2_FILE"
       echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
       exit 1
       ;;
esac

printf '{"id":6,"cmd":"continue"}\n' >&"${OWLDBG[1]}"
if ! read_json_line 4; then
    fail "continue_2" "pas de reponse au 2e continue"
    kill "$CURL2_PID" 2>/dev/null; wait "$CURL2_PID" 2>/dev/null
    rm -f "$BODY2" "$CODE2_FILE"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi
case "$REPLY_JSON" in
    *'"id":6'*'"ok":true'*) : ;;
    *) fail "continue_2" "reponse inattendue : $REPLY_JSON"
       kill "$CURL2_PID" 2>/dev/null; wait "$CURL2_PID" 2>/dev/null
       rm -f "$BODY2" "$CODE2_FILE"
       echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
       exit 1
       ;;
esac

wait "$CURL2_PID" 2>/dev/null
CODE2="$(cat "$CODE2_FILE" 2>/dev/null)"
BODY2_TXT="$(cat "$BODY2" 2>/dev/null)"
rm -f "$BODY2" "$CODE2_FILE"

if [ "$CODE2" != "200" ] || [ "$BODY2_TXT" != "pong" ]; then
    fail "response_2" "reponse HTTP n'2 inattendue apres le 2e continue : code=$CODE2 body=[$BODY2_TXT]"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi

# Fin propre du process debug (teardown robuste, meme patron que les autres
# harnais cli/serve -- pas de commande "quit" exposee par le protocole).
serve_teardown "$DBG_PID"
DBG_PID=""

# --- Phase 2 : non-regression -- `owl serve` SANS --debug inchange ------

PLAIN_OUT="$(mktemp)"
PORT2_LOG="$PLAIN_OUT"
( "$OWL" serve "$ROOT" --port "$PORT2" > "$PLAIN_OUT" 2>&1 ) &
PLAIN_PID=$!

serve_wait_mount "$PLAIN_OUT" "" "$PLAIN_PID"
case $? in
    0) PLAIN_STATE="monte"   ;;
    1) PLAIN_STATE="sorti"   ;;
    *) PLAIN_STATE="timeout" ;;
esac

PLAIN_OK=0
if [ "$PLAIN_STATE" = "monte" ]; then
    CODE3="$(curl -s -m 3 -o /dev/null -w '%{http_code}' "http://127.0.0.1:$PORT2/api/ping" 2>/dev/null)"
    BODY3="$(curl -s -m 3 "http://127.0.0.1:$PORT2/api/ping" 2>/dev/null)"
    if [ "$CODE3" = "200" ] && [ "$BODY3" = "pong" ]; then
        PLAIN_OK=1
    fi
fi

PLAIN_CONTENU="$(cat "$PLAIN_OUT" 2>/dev/null)"
rm -f "$PLAIN_OUT"
serve_teardown "$PLAIN_PID"
PLAIN_PID=""

if [ "$PLAIN_OK" != "1" ]; then
    fail "non_regression" "'owl serve' (sans --debug) ne repond pas 200/pong immediatement -- etat=$PLAIN_STATE, sortie : $PLAIN_CONTENU"
    echo "serve_debug_dap: RESULT: RED ($STEP -- $RAISON)"
    exit 1
fi

echo "serve_debug_dap: RESULT: GREEN (breakpoint atteint sur requete HTTP, pause+inspection+continue, survie a une 2e requete, owl serve sans --debug inchange)"
exit 0
