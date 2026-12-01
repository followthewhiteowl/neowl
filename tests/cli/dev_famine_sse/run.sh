#!/usr/bin/env bash
# Harnais boite noire pour `owl dev` -- famine du statique sous N flux SSE
#. Cause : `owl_dev.c` monte son pool SANS la couche 2 (handoff
# async des routes flux, ) -- `owl serve` l'a, `owl dev` non. Sous
# `owl dev`, une route flux qui boucle AVANT son 1er `FluxÉcrit` tient donc
# un worker de transport dans `attend` toute la duree de la boucle ; avec
# OWL_VM_THREADS=4 et 4 flux SSE ouverts, les 4 workers sont tenus -> le
# montage statique (100% C, zero VM) ne peut plus etre servi tant qu'un
# worker ne se libere pas.
#
# Fixture : tests/internal_fixtures/cli_dev_famine/
# service_famine_dev.owl declare un ServiceREST avec :
#   - une route GET /api/flux, Flux = fluxSSE, qui BOUCLE avant le 1er
#     FluxÉcrit (le worker reste tenu dans `attend`, jamais relache a
#     mi-chemin -- retention deterministe, pas une course).
#   - un montage FichiersStatiques (PréfixeUrl: static, DossierSource: assets)
#     servant ./assets/rain.js, zero dependance VM.
#
# *** MESURE : temps HTTP reel, pas wall-clock du process curl ***
# `curl -w '%{time_total}'` mesure le round-trip HTTP (connexion -> dernier
# octet), HORS cout de spawn du process curl.exe (taxe antivirus ~125-150 ms
# par spawn sur ce poste, cf.  -- un wall-clock autour du spawn
# fausserait la mesure quel que soit le fix).
#
# Scenario mesure (CIBLE, seul critere d'acceptation e2e, cf. ) :
#   OWL_VM_THREADS fixe a 4 (plafond deterministe), 4 flux SSE ouverts
#   concurremment sous `owl dev` -> un GET /static doit repondre en MOINS de
#   100 ms de temps HTTP reel. Aujourd'hui (couche 2 absente) : timeout.
#
# NOTE (parite  retrait du contraste) : pas de scenario "contraste"
# route-VM ici -- l'ordonnancement cooperatif de la VM ne permet
# pas d'affamer une route VM de facon fiable depuis un script bash (boucle de
# duree finie). Le verrou RIGOUREUX (swap d'executeur pendant jeton async en
# vol) est l'affaire du test interne C de l'implementer
# (src/internal_tests/http_service_flux_test.c). Ce script est le smoke e2e
# (vrai `owl dev`, vrai HTTP).
#
# Garanties annexes verifiees sur la reponse CIBLE : code 200, corps exact
# (cmp octet pour octet), entete `Connection: keep-alive`, et un 2e GET sur
# le MEME processus curl (reutilisation de connexion HTTP/1.1 par defaut) est
# servi 200 lui aussi.
#
# Meme patron que tests/cli/serve_famine_sse/run.sh (couche 2 sous owl serve)
# et tests/cli/dev_reload_endpoint/run.sh (lancement owl dev, scrutation
# "en ecoute", teardown systematique).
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

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_dev_famine"
FICHIER="service_famine_dev.owl"
ASSET="$FIXT_DIR/assets/rain.js"

SEUIL_MS=100
NB_FLUX=4
PORT="${OWL_DEV_TEST_PORT:-19826}"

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
# Demarre `owl dev` avec OWL_VM_THREADS=$1 sur le port $2, attend la montee.
# Remplit SERVEUR_PID, SERVEUR_ETAT ("monte"|"sorti"|"timeout"), SERVEUR_LOG.
# ---------------------------------------------------------------
demarre_dev() {
    local nb_threads="$1"
    local port="$2"

    SERVEUR_PID=""
    SERVEUR_ETAT="timeout"

    local out
    out="$(mktemp)"

    (cd "$FIXT_DIR" && OWL_VM_THREADS="$nb_threads" "$OWL" dev "$FICHIER" --port "$port") > "$out" 2>&1 &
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
# Scenario CIBLE : OWL_VM_THREADS=4, 4 flux SSE de fond sous owl dev.
# ---------------------------------------------------------------
demarre_dev 4 "$PORT"

if [ "$SERVEUR_ETAT" != "monte" ]; then
    CONTENU="$SERVEUR_LOG"
    if echo "$CONTENU" | grep -qi "Usage : owl <commande>"; then
        echo "dev_famine_sse: CIBLE RED (BONNE raison -- 'owl dev' commande inconnue, pas encore implementee)"
    else
        echo "dev_famine_sse: CIBLE RED (serveur non monte, etat=$SERVEUR_ETAT)"
    fi
    echo "--- sortie 'owl dev' ---"
    echo "$CONTENU"
    exit 1
fi

BASE="http://127.0.0.1:$PORT"

# Ouvre NB_FLUX connexions SSE de fond, qui restent vivantes (boucle occupee
# cote handler, AVANT le 1er FluxÉcrit) le temps de la mesure.
for i in $(seq 1 "$NB_FLUX"); do
    curl -s -N --max-time 20 "$BASE/api/flux" > /dev/null 2>&1 &
    SSE_PIDS+=("$!")
done

# Laisse les flux demarrer et occuper leurs threads de drain avant de mesurer.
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

# --- Sanity : le statique SANS SSE de fond doit rester rapide (pas de faux
# positif -- si meme le cas sans concurrence est lent, le seuil ne prouverait
# rien sur la famine specifiquement).
for p in "${SSE_PIDS[@]}"; do
    kill -9 "$p" 2>/dev/null
done
SSE_PIDS=()
# Les workers tenus par les flux tues cote client ne se liberent qu'au bout
# de leur boucle (le SIGKILL du client curl n'interrompt pas le worker, qui
# le decouvre seulement en tentant son FluxÉcrit final) -- laisse le temps a
# la boucle (~2,5 s) de se terminer avant la mesure de sanity sans SSE.
sleep 3

SANITY_TIME_TOTAL="$(curl -s -o /dev/null --max-time 3 -w '%{time_total}' "$BASE/api/static/rain.js" 2>/dev/null)"
SANITY_MS="$(secs_vers_ms "${SANITY_TIME_TOTAL:-0}")"
SANITY_OK=0
[ "$SANITY_MS" -ge 0 ] && [ "$SANITY_MS" -lt "$SEUIL_MS" ] && SANITY_OK=1

CIBLE_OK=0
if [ "$CIBLE_CODE" = "200" ] && [ "$CIBLE_CORPS" = "1" ] \
    && [ "$CIBLE_KEEPALIVE" = "1" ] && [ "$CIBLE_2E_GET" = "1" ] \
    && [ "$CIBLE_MS" -ge 0 ] && [ "$CIBLE_MS" -lt "$SEUIL_MS" ]; then
    CIBLE_OK=1
fi

if [ "$CIBLE_OK" = "1" ] && [ "$SANITY_OK" = "1" ]; then
    echo "dev_famine_sse: CIBLE GREEN (statique servi en ${CIBLE_MS}ms temps HTTP reel sous $NB_FLUX flux SSE, OWL_VM_THREADS=4, keep-alive + 2e GET OK ; sanity sans SSE = ${SANITY_MS}ms)"
else
    echo "dev_famine_sse: CIBLE RED (code=$CIBLE_CODE ms=$CIBLE_MS corps=$CIBLE_CORPS keepalive=$CIBLE_KEEPALIVE 2e_get=$CIBLE_2E_GET seuil=${SEUIL_MS}ms sanity_ms=$SANITY_MS sanity_ok=$SANITY_OK)"
    RC_GLOBAL=1
fi

arrete_serveur

exit $RC_GLOBAL
