#!/usr/bin/env bash
# Harnais boite noire pour `owl serve` -- famine du statique sous N flux SSE
#. Cause : les flux SSE occupent les threads de drain VM
# (OWL_VM_THREADS, defaut 4) toute leur duree ; AVANT le fix, le service
# statique est servi dans la MEME file d'execution (execute_service_job,
# http_exec.c) alors qu'il est 100% C, zero VM -- il est affame.
#
# Fixture : tests/internal_fixtures/cli_serve_famine_sse/
# service_famine_sse.owl declare un ServiceREST avec :
#   - une route GET /api/flux, Flux = fluxSSE, qui ecrit un premier morceau
#     puis retient le thread de drain plusieurs secondes (boucle occupee,
#     aucune native de pause n'existe cote script) avant de clore -- cela
#     maximise la retention du thread, a l'image d'un flux evenementiel qui
#     attend longtemps avant de pousser.
#   - un montage FichiersStatiques (PrefixeUrl: static, DossierSource: assets)
#     servant ./assets/rain.js, zero dependance VM.
#
# *** MESURE : temps HTTP reel, pas wall-clock du process curl ***
# `curl -w '%{time_total}'` mesure le round-trip HTTP (connexion -> dernier
# octet), HORS cout de spawn du process curl.exe. Sur ce poste, le spawn pur
# de curl.exe coute 124-148 ms (taxe antivirus par-process) -- un wall-clock
# `date; curl; date` autour du spawn est structurellement > 100 ms, QUEL QUE
# SOIT le fix. Mesurer `%{time_total}` isole le vrai temps de service.
#
# Scenario mesure dans ce script (CIBLE, seul critere d'acceptation e2e) :
#   CIBLE : OWL_VM_THREADS fixe a 4 (plafond deterministe), 4 flux SSE ouverts
#           concurremment -> un GET /static doit repondre en MOINS de 100 ms
#           de temps HTTP reel.
#
# NOTE (, retrait du contraste) : une version anterieure de ce script
# portait un second scenario CONTRASTE (route VM triviale /api/ping qui devait
# rester affamee sous les memes flux, pour prouver que seul le statique est
# desengorge). Retire : l'ordonnancement COOPERATIF de la VM (GIL, )
# ne permet pas d'affamer une route VM de facon fiable depuis un script OWL --
# la fixture n'avait qu'une boucle occupee de DUREE FINIE (~2,5 s), des que la
# boucle finit le thread se libere et /api/ping repond vite -> RED
# intermittent observe en batterie complete malgre des runs manuels verts.
# Le verrou RIGOUREUX de non-trivialite (statique desengorge vs route VM
# affamee, sous les memes N flux) reste couvert de maniere deterministe --
# PAS une boucle occupee mais des flux PARQUES au niveau C -- par le test
# interne http_service_flux_test.c::famille_5_anti_famine (F6). Ce script CLI
# est le smoke test e2e (vrai `owl serve`, vrai HTTP), pas le verrou de
# non-trivialite.
#
# Garanties annexes verifiees sur la reponse CIBLE : code 200, corps exact
# (cmp octet pour octet), entete `Connection: keep-alive`, et un 2e GET sur
# le MEME processus curl (reutilisation de connexion HTTP/1.1 par defaut) est
# servi 200 lui aussi -- non-regression du data-plane bufferise.
#
# Meme patron que tests/cli/serve_sse_evenements/run.sh : lance en tache de
# fond, scrute "en ecoute" avec une borne de temps courte, tue
# SYSTEMATIQUEMENT (serveur + flux SSE de fond) au teardown, succes ou echec.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si CIBLE passe, 1 sinon (avec detail de la mauvaise raison),
# 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL -- lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_serve_famine_sse"
FICHIER="service_famine_sse.owl"
ASSET="$FIXT_DIR/assets/rain.js"

SEUIL_MS=100
NB_FLUX=4

RC_GLOBAL=0

# Verifie qu'aucun processus de fond ne traine avant de sortir, quel que soit
# le chemin de sortie (succes ou echec).
SERVEUR_PID=""
SSE_PIDS=()

teardown() {
    for p in "${SSE_PIDS[@]:-}"; do
        [ -n "$p" ] && kill -9 "$p" 2>/dev/null
    done
    if [ -n "$SERVEUR_PID" ] && kill -0 "$SERVEUR_PID" 2>/dev/null; then
        kill -9 "$SERVEUR_PID" 2>/dev/null
    fi
    wait 2>/dev/null
}
trap teardown EXIT

# Convertit une sortie `%{time_total}` (secondes, point flottant) en
# millisecondes entieres, arrondi au plus proche.
secs_vers_ms() {
    awk -v s="$1" 'BEGIN { printf "%d", (s * 1000) + 0.5 }'
}

# ---------------------------------------------------------------
# Demarre `owl serve` avec OWL_VM_THREADS=$1 sur le port $2, attend la montee.
# Remplit SERVEUR_PID, SERVEUR_ETAT ("monte"|"sorti"|"timeout"), SERVEUR_LOG.
# ---------------------------------------------------------------
demarre_serveur() {
    local nb_threads="$1"
    local port="$2"

    SERVEUR_PID=""
    SERVEUR_ETAT="timeout"

    local out
    out="$(mktemp)"

    (cd "$FIXT_DIR" && OWL_VM_THREADS="$nb_threads" "$OWL" serve "$FICHIER" --port "$port") > "$out" 2>&1 &
    SERVEUR_PID=$!

    local deadline=$((SECONDS + 5))
    while [ $SECONDS -lt $deadline ]; do
        if grep -qE "en écoute|en ecoute" "$out" 2>/dev/null; then
            SERVEUR_ETAT="monte"
            break
        fi
        if ! kill -0 "$SERVEUR_PID" 2>/dev/null; then
            SERVEUR_ETAT="sorti"
            break
        fi
        sleep 0.2
    done

    SERVEUR_LOG="$(cat "$out")"
    rm -f "$out"
}

arrete_serveur() {
    if [ -n "$SERVEUR_PID" ] && kill -0 "$SERVEUR_PID" 2>/dev/null; then
        kill -9 "$SERVEUR_PID" 2>/dev/null
        wait "$SERVEUR_PID" 2>/dev/null
    fi
    SERVEUR_PID=""
}

# ---------------------------------------------------------------
# Scenario CIBLE : OWL_VM_THREADS=4, 4 flux SSE de fond.
# ---------------------------------------------------------------
PORT="${OWL_SERVE_TEST_PORT:-19711}"
demarre_serveur 4 "$PORT"

if [ "$SERVEUR_ETAT" != "monte" ]; then
    echo "serve_famine_sse: CIBLE RED (serveur non monte, etat=$SERVEUR_ETAT)"
    echo "--- sortie 'owl serve' ---"
    echo "$SERVEUR_LOG"
    exit 1
fi

BASE="http://127.0.0.1:$PORT"

# Ouvre NB_FLUX connexions SSE de fond, qui restent vivantes (boucle occupee
# cote handler) le temps de la mesure.
for i in $(seq 1 "$NB_FLUX"); do
    curl -s -N --max-time 20 "$BASE/api/flux" > /dev/null 2>&1 &
    SSE_PIDS+=("$!")
done

# Laisse les flux demarrer et occuper leurs threads de drain avant de mesurer
# (meme discipline que http_service_flux_test.c::famine_joue).
sleep 0.5

# --- CIBLE : le statique doit rester sous le seuil de temps HTTP reel ---
tmp_body="$(mktemp)"
resp="$(curl -s -o "$tmp_body" -D "$tmp_body.hdr" --max-time 3 \
    -w '%{http_code}\n%{time_total}' "$BASE/api/static/rain.js" 2>/dev/null)"
CIBLE_CODE="$(printf '%s\n' "$resp" | head -n1)"
CIBLE_TIME_TOTAL="$(printf '%s\n' "$resp" | tail -n1)"
CIBLE_MS="$(secs_vers_ms "${CIBLE_TIME_TOTAL:-0}")"

CIBLE_CORPS="0"
cmp -s "$tmp_body" "$ASSET" && CIBLE_CORPS="1"
CIBLE_KEEPALIVE="0"
grep -qi '^Connection: keep-alive' "$tmp_body.hdr" 2>/dev/null && CIBLE_KEEPALIVE="1"

# 2e GET sur le MEME processus curl (reutilisation de connexion HTTP/1.1 par
# defaut, aucune 2e connexion ouverte explicitement ici).
code2="$(curl -s -o /dev/null -D /dev/null --max-time 3 -w '%{http_code}' \
    "$BASE/api/static/rain.js" -o /dev/null "$BASE/api/static/rain.js" 2>/dev/null | tail -c 3)"
CIBLE_2E_GET="0"
[ "$code2" = "200" ] && CIBLE_2E_GET="1"

rm -f "$tmp_body" "$tmp_body.hdr"

CIBLE_OK=0
if [ "$CIBLE_CODE" = "200" ] && [ "$CIBLE_CORPS" = "1" ] \
    && [ "$CIBLE_KEEPALIVE" = "1" ] && [ "$CIBLE_2E_GET" = "1" ] \
    && [ "$CIBLE_MS" -ge 0 ] && [ "$CIBLE_MS" -lt "$SEUIL_MS" ]; then
    CIBLE_OK=1
fi

if [ "$CIBLE_OK" = "1" ]; then
    echo "serve_famine_sse: CIBLE GREEN (statique servi en ${CIBLE_MS}ms temps HTTP reel sous $NB_FLUX flux SSE, OWL_VM_THREADS=4, keep-alive + 2e GET OK)"
else
    echo "serve_famine_sse: CIBLE RED (code=$CIBLE_CODE ms=$CIBLE_MS corps=$CIBLE_CORPS keepalive=$CIBLE_KEEPALIVE 2e_get=$CIBLE_2E_GET seuil=${SEUIL_MS}ms)"
    RC_GLOBAL=1
fi

for p in "${SSE_PIDS[@]}"; do
    kill -9 "$p" 2>/dev/null
done
SSE_PIDS=()

arrete_serveur

exit $RC_GLOBAL
