#!/usr/bin/env bash
# Harnais boite noire pour `owl serve` -- famine de worker par connexions
# keep-alive IDLE. Cause : le serveur lie un worker par
# connexion et, entre deux requetes keep-alive, le worker BLOQUE jusqu'a
# `timeout_inactivite_ms` (5000 ms, http_server.c:1316) en attente de la
# requete suivante. Le pool n'a que 4 workers (owl_serve.c:494). Si N >= 4
# connexions keep-alive sont tenues OUVERTES-IDLE (une requete servie, puis
# plus rien envoye), les 4 workers restent colles dessus -> une requete
# FRAICHE attend ~5 s qu'un worker se libere (timeout fixe = deterministe).
#
# Fixture : tests/internal_fixtures/cli_serve_keepalive_nonfamine/
# service_keepalive_nonfamine.owl declare un ServiceREST avec un montage
# FichiersStatiques servant ./assets/asset.txt, zero dependance
# VM -- pas besoin de SSE/flux pour reproduire ce bug, il est sur le
# keep-alive de base.
#
# Mecanique :
#   1. Demarre `owl serve`, scrute "en ecoute".
#   2. Ouvre NB_IDLE=8 connexions HTTP/1.1 keep-alive via /dev/tcp (bash) :
#      chacune envoie UN GET du statique, lit la reponse, puis GARDE la
#      socket ouverte sans rien envoyer (sleep) -- colle un worker chacune.
#   3. Mesure un GET statique FRAIS (nouvelle connexion curl) :
#      `curl -w '%{time_total}'`. Exige < SEUIL_MS=100ms.
#      AUJOURD'HUI (sans fix, 4 workers, 8 idle) : attendu ROUGE (~5s).
#   4. Sanity : le meme GET SANS connexions idle doit etre rapide
#      (< SEUIL_MS) -- prouve que l'assertion n'est pas triviale.
#   5. Teardown systematique (sous-shells idle + serveur), succes ou echec.
#
# *** MESURE : temps HTTP reel (%{time_total}), pas wall-clock du process
# curl -- le spawn pur de curl.exe coute ~124-148 ms sur ce poste (taxe
# antivirus par-process), donc on isole le vrai temps de service HTTP. ***
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si CIBLE + SANITY passent, 1 sinon (detail de la mauvaise
# raison), 2 si owl.exe introuvable.
#
# NOTE GATING : ce test est ROUGE tant que le fix (park/resume
# event-driven, ) n'est pas en place. NE PAS cabler dans
# scripts/run_all_checks.sh avant que l'implementer confirme le vert --
# sinon `make all` casse pour tout le monde.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL -- lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_serve_keepalive_nonfamine"
FICHIER="service_keepalive_nonfamine.owl"
ASSET="$FIXT_DIR/assets/asset.txt"

SEUIL_MS=100
# 8 connexions idle (marge au-dessus du pool de 4 workers) : garantit que
# les 4 workers sont colles, meme si l'etablissement des connexions n'est
# pas parfaitement simultane.
NB_IDLE=8
# Les connexions idle doivent tenir au moins le temps de la mesure, qui
# peut elle-meme atteindre ~5s (timeout_inactivite_ms) avant le fix.
IDLE_HOLD_S=15

RC_GLOBAL=0

SERVEUR_PID=""
IDLE_PIDS=()

teardown() {
    for p in "${IDLE_PIDS[@]:-}"; do
        [ -n "$p" ] && kill -9 "$p" 2>/dev/null
    done
    if [ -n "$SERVEUR_PID" ] && kill -0 "$SERVEUR_PID" 2>/dev/null; then
        kill -9 "$SERVEUR_PID" 2>/dev/null
    fi
    wait 2>/dev/null
}
trap teardown EXIT

secs_vers_ms() {
    awk -v s="$1" 'BEGIN { printf "%d", (s * 1000) + 0.5 }'
}

demarre_serveur() {
    local port="$1"

    SERVEUR_PID=""
    SERVEUR_ETAT="timeout"

    local out
    out="$(mktemp)"

    (cd "$FIXT_DIR" && "$OWL" serve "$FICHIER" --port "$port") > "$out" 2>&1 &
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
# Ouvre une connexion HTTP/1.1 keep-alive via /dev/tcp (bash), envoie UN
# GET sur le statique, consomme la reponse, puis GARDE la socket ouverte
# en dormant (sans rien envoyer -- connexion idle, worker colle). Tourne
# en sous-shell de fond ; la socket se ferme quand le sous-shell meurt.
#
# IMPORTANT : le sous-shell DOIT rediriger son stdout/stderr (ici vers
# /dev/null) avant le `&`. Sans ca, `pid="$(ouvre_connexion_idle ...)"`
# herite le pipe de capture de la substitution de commande -- bash
# bloque alors jusqu'a la fermeture du pipe, soit la fin du `sleep
# hold_s` du sous-shell. Resultat observe : chaque appel se bloquait
# ~hold_s secondes (au lieu d'etre instantane), et la connexion etait
# deja fermee au moment ou le script reprenait la main -- faux negatif
# (CIBLE passait GREEN car aucune connexion n'etait plus idle).
# ---------------------------------------------------------------
ouvre_connexion_idle() {
    local port="$1"
    local hold_s="$2"
    (
        exec 3<>"/dev/tcp/127.0.0.1/$port" || exit 1
        printf 'GET /api/static/asset.txt HTTP/1.1\r\nHost: 127.0.0.1:%s\r\nConnection: keep-alive\r\n\r\n' "$port" >&3
        # Draine un prefixe borne de la reponse (headers + debut du corps).
        head -c 150 <&3 > /dev/null 2>&1
        # Connexion tenue ouverte-idle : plus rien n'est envoye.
        sleep "$hold_s"
        exec 3<&- 3>&- 2>/dev/null
    ) < /dev/null > /dev/null 2>&1 &
    echo $!
}

mesure_get_frais() {
    local port="$1"
    local tmp_body
    tmp_body="$(mktemp)"
    local resp
    resp="$(curl -s -o "$tmp_body" --max-time 8 \
        -w '%{http_code}\n%{time_total}' "http://127.0.0.1:$port/api/static/asset.txt" 2>/dev/null)"
    local code ms_s corps_ok
    code="$(printf '%s\n' "$resp" | head -n1)"
    ms_s="$(printf '%s\n' "$resp" | tail -n1)"
    corps_ok="0"
    cmp -s "$tmp_body" "$ASSET" && corps_ok="1"
    rm -f "$tmp_body"
    echo "$code|$(secs_vers_ms "${ms_s:-0}")|$corps_ok"
}

PORT="${OWL_SERVE_TEST_PORT:-19712}"
demarre_serveur "$PORT"

if [ "$SERVEUR_ETAT" != "monte" ]; then
    echo "serve_keepalive_nonfamine: RED (serveur non monte, etat=$SERVEUR_ETAT)"
    echo "--- sortie 'owl serve' ---"
    echo "$SERVEUR_LOG"
    exit 1
fi

# --- SANITY (prealable) : GET frais SANS connexions idle -> doit etre vite,
# prouve que l'assertion CIBLE n'est pas triviale. ---
SANITY_RESULT="$(mesure_get_frais "$PORT")"
SANITY_CODE="${SANITY_RESULT%%|*}"
SANITY_REST="${SANITY_RESULT#*|}"
SANITY_MS="${SANITY_REST%%|*}"
SANITY_CORPS="${SANITY_REST##*|}"

SANITY_OK=0
if [ "$SANITY_CODE" = "200" ] && [ "$SANITY_CORPS" = "1" ] \
    && [ "$SANITY_MS" -ge 0 ] && [ "$SANITY_MS" -lt "$SEUIL_MS" ]; then
    SANITY_OK=1
fi

echo "serve_keepalive_nonfamine: SANITY (sans idle) code=$SANITY_CODE ms=$SANITY_MS corps=$SANITY_CORPS -> $([ "$SANITY_OK" = "1" ] && echo OK || echo KO)"

if [ "$SANITY_OK" != "1" ]; then
    echo "serve_keepalive_nonfamine: RED (sanity prealable deja en echec -- rien a prouver sur la famine, environnement casse)"
    arrete_serveur
    exit 1
fi

# --- Ouvre NB_IDLE connexions keep-alive tenues ouvertes-idle ---
for i in $(seq 1 "$NB_IDLE"); do
    pid="$(ouvre_connexion_idle "$PORT" "$IDLE_HOLD_S")"
    IDLE_PIDS+=("$pid")
done

# Laisse les connexions idle s'etablir et servir leur premiere requete
# avant de mesurer la requete fraiche.
sleep 2

# --- CIBLE : GET statique FRAIS pendant que NB_IDLE connexions idle
# collent les 4 workers. AUJOURD'HUI (sans fix) : attendu ROUGE (~5s). ---
CIBLE_RESULT="$(mesure_get_frais "$PORT")"
CIBLE_CODE="${CIBLE_RESULT%%|*}"
CIBLE_REST="${CIBLE_RESULT#*|}"
CIBLE_MS="${CIBLE_REST%%|*}"
CIBLE_CORPS="${CIBLE_REST##*|}"

for p in "${IDLE_PIDS[@]}"; do
    kill -9 "$p" 2>/dev/null
done
IDLE_PIDS=()

CIBLE_OK=0
if [ "$CIBLE_CODE" = "200" ] && [ "$CIBLE_CORPS" = "1" ] \
    && [ "$CIBLE_MS" -ge 0 ] && [ "$CIBLE_MS" -lt "$SEUIL_MS" ]; then
    CIBLE_OK=1
fi

if [ "$CIBLE_OK" = "1" ]; then
    echo "serve_keepalive_nonfamine: CIBLE GREEN (statique frais servi en ${CIBLE_MS}ms sous $NB_IDLE connexions keep-alive idle)"
else
    echo "serve_keepalive_nonfamine: CIBLE RED (code=$CIBLE_CODE ms=$CIBLE_MS corps=$CIBLE_CORPS seuil=${SEUIL_MS}ms sous $NB_IDLE connexions idle)"
    RC_GLOBAL=1
fi

arrete_serveur

exit $RC_GLOBAL
