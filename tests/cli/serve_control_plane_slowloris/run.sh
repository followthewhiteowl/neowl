#!/usr/bin/env bash
# Harnais boite noire pour `owl serve` -- slowloris sur le plan de controle
# (, finding securite F4). Cause : une requete classifiee plan de
# controle (/health, /sante, /v1/models -- owl_http_route_est_controle,
# http_server.c) est servie INLINE sur le thread reacteur mono-thread
# (reac_on_conn -> pool_sert_http -> owl_http_serveur_sert_connexion_acceptee
# -> conn_ka_avance), via un read BLOQUANT (owl_tcp_conn_lit) dont le budget
# va jusqu'a timeout_entetes_ms (5000 ms par defaut, http_server.c:984). Un
# client qui envoie la ligne de requete control puis TRICKLE le reste des
# en-tetes gele donc le thread reacteur pendant tout ce temps -- aucune autre
# connexion (accept, dispatch data-plane) ne peut progresser.
#
# Fixture : tests/internal_fixtures/cli_serve_control_plane_slowloris/
# service_control_plane_slowloris.owl declare un ServiceREST minimal avec un
# montage FichiersStatiques, zero dependance VM. Aucune route
# /health explicite n'est necessaire : la classification plan de controle se
# fait sur la ligne de requete (owl_http_route_est_controle), AVANT tout
# routage applicatif -- cf. http_server.c:1661 (reac_classe_http).
#
# Mecanique (modele : tests/cli/serve_keepalive_nonfamine/run.sh, ) :
#   1. Demarre `owl serve`, scrute "en ecoute".
#   2. SANITY : mesure un GET statique FRAIS SANS aucune connexion control en
#      cours -- doit etre rapide. Prouve que l'assertion CIBLE n'est pas
#      triviale (environnement pas casse au point que tout soit lent).
#   3. Ouvre UNE connexion vers /health (route plan de controle) : envoie
#      SEULEMENT la ligne de requete ("GET /health HTTP/1.1\r\n"), puis NE
#      RIEN envoyer pendant TRICKLE_HOLD_S secondes (le thread reacteur, s'il
#      sert cette requete inline avec un read bloquant, est gele pendant ce
#      temps), puis complete les en-tetes et ferme proprement.
#   4. Laisse un court delai pour que le reacteur ait classifie et commence a
#      lire la connexion control AVANT de lancer la mesure suivante.
#   5. CIBLE : pendant que la connexion control trickle, mesure un GET
#      statique FRAIS (nouvelle connexion curl) sur une AUTRE connexion.
#      Exige < SEUIL_MS. Sans le fix : le thread reacteur est bloque sur le
#      read control -> la fraiche attend, au minimum, le reste du trickle
#      (ROUGE, TRICKLE_HOLD_S secondes ou presque). Avec le fix (service
#      control non-bloquant/evenementiel, ou budget borne tres court avec
#      watchdog) : la fraiche est servie immediatement, independamment de
#      l'etat de la connexion control (VERT).
#   6. Teardown systematique (connexion control + serveur), succes ou echec.
#
# Discriminant volontairement large (TRICKLE_HOLD_S=3s vs SEUIL_MS=800ms,
# plancher reel ~5-90ms) : pas un seuil de latence serre a la , un
# ordre de grandeur qui ne peut etre franchi QUE par un gel reel du thread
# reacteur -- deterministe, pas un test de timing flaky.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si CIBLE + SANITY passent, 1 sinon (detail de la mauvaise
# raison), 2 si owl.exe introuvable.
#
# STATUT : ROUGE attendu avant le fix (le thread reacteur gele sur le read
# control bloquant) ; VERT attendu apres (service control non-bloquant ou
# budget borne court + watchdog). Pas cable dans scripts/run_all_checks.sh
# par ce commit -- a faire par l'implementer/coordinator une fois le fix
# livre (cf. ticket , cable comme serve_keepalive_nonfamine l'a ete
# pour ).

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

# shellcheck source=tests/cli/serve/_lib.sh
. "$ROOT/../serve/_lib.sh"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL -- lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_serve_control_plane_slowloris"
FICHIER="service_control_plane_slowloris.owl"
ASSET="$FIXT_DIR/assets/asset.txt"

SEUIL_MS=800
# Hold du trickle control : largement au-dessus du seuil, largement en
# dessous du budget d'en-tetes (timeout_entetes_ms=5000ms, http_server.c:984)
# pour ne jamais confondre le symptome mesure avec un simple timeout de
# connexion control.
TRICKLE_HOLD_S=3

RC_GLOBAL=0

SERVEUR_PID=""
CONTROL_PID=""

teardown() {
    [ -n "$CONTROL_PID" ] && kill -9 "$CONTROL_PID" 2>/dev/null
    if [ -n "$SERVEUR_PID" ] && kill -0 "$SERVEUR_PID" 2>/dev/null; then
        kill -9 "$SERVEUR_PID" 2>/dev/null
    fi
    # PAS de `wait` sans PID ici : au moment du teardown, le thread reacteur
    # du serveur peut etre EN TRAIN de sortir d'un recv() bloquant (c'est le
    # bug mesure par ce test) -- sous MSYS/Windows, `kill -9` sur un process
    # dans cet etat peut prendre un delai variable avant que bash ne le
    # considere sorti. Un `wait` generique bloquerait le teardown jusqu'a ce
    # delai, pouvant geler la batterie CI. On laisse les PID orphelins au
    # systeme plutot que de risquer un hang de teardown.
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

    serve_wait_mount "$out" "" "$SERVEUR_PID"
    case $? in
        0) SERVEUR_ETAT="monte"   ;;
        1) SERVEUR_ETAT="sorti"   ;;
        *) SERVEUR_ETAT="timeout" ;;
    esac

    SERVEUR_LOG="$(cat "$out")"
    rm -f "$out"
}

arrete_serveur() {
    if [ -n "$SERVEUR_PID" ] && kill -0 "$SERVEUR_PID" 2>/dev/null; then
        kill -9 "$SERVEUR_PID" 2>/dev/null
        # Poll BORNE plutot que `wait` : le thread reacteur peut etre en
        # train de sortir d'un recv() bloquant (c'est le bug mesure), et sous
        # MSYS/Windows `kill -9` + `wait` peut rester bloque un temps
        # variable sur ce genre de process. On attend au plus 5 s puis on
        # continue (le process orphelin, s'il reste, ne fausse pas la mesure
        # deja prise).
        local n=0
        while [ "$n" -lt 50 ] && kill -0 "$SERVEUR_PID" 2>/dev/null; do
            sleep 0.1
            n=$((n + 1))
        done
    fi
    SERVEUR_PID=""
}

# ---------------------------------------------------------------
# Ouvre une connexion vers la route plan de controle /health, envoie
# SEULEMENT la ligne de requete, puis TRICKLE : tient la socket ouverte sans
# rien envoyer pendant hold_s secondes (le thread reacteur, s'il sert cette
# requete inline via un read bloquant, est gele pendant cette attente), puis
# complete les en-tetes (Connection: close) et ferme proprement. Tourne en
# sous-shell de fond ; la socket se ferme quand le sous-shell meurt.
#
# IMPORTANT : le sous-shell DOIT rediriger son stdout/stderr vers /dev/null
# AVANT le `&` -- meme piege que ouvre_connexion_idle (serve_keepalive_non
# famine/run.sh) : sans ca, `pid="$(ouvre_connexion_control ...)"` herite le
# pipe de capture et bash bloque jusqu'a la fin du sous-shell.
# ---------------------------------------------------------------
ouvre_connexion_control() {
    local port="$1"
    local hold_s="$2"
    (
        exec 3<>"/dev/tcp/127.0.0.1/$port" || exit 1
        # Ligne de requete SEULE : aucun en-tete envoye encore. La
        # classification plan de controle du reacteur se fait sur cette seule
        # ligne (reac_classe_http, http_server.c) -- elle suffit a declencher
        # le service inline AVANT que les en-tetes ne soient completes.
        printf 'GET /health HTTP/1.1\r\n' >&3
        sleep "$hold_s"
        printf 'Host: 127.0.0.1:%s\r\nConnection: close\r\n\r\n' "$port" >&3
        # Draine ce qui vient (peu importe le code -- 200/404/autre : seul le
        # TIMING du GET frais concurrent nous interesse), puis ferme.
        head -c 512 <&3 > /dev/null 2>&1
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

PORT="${OWL_SERVE_TEST_PORT:-19713}"
demarre_serveur "$PORT"

if [ "$SERVEUR_ETAT" != "monte" ]; then
    echo "serve_control_plane_slowloris: RED (serveur non monte, etat=$SERVEUR_ETAT)"
    echo "--- sortie 'owl serve' ---"
    echo "$SERVEUR_LOG"
    exit 1
fi

# --- SANITY (prealable) : GET frais SANS connexion control en trickle ->
# doit etre vite, prouve que l'assertion CIBLE n'est pas triviale. ---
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

echo "serve_control_plane_slowloris: SANITY (sans trickle control) code=$SANITY_CODE ms=$SANITY_MS corps=$SANITY_CORPS -> $([ "$SANITY_OK" = "1" ] && echo OK || echo KO)"

if [ "$SANITY_OK" != "1" ]; then
    echo "serve_control_plane_slowloris: RED (sanity prealable deja en echec -- rien a prouver sur le slowloris, environnement casse)"
    arrete_serveur
    exit 1
fi

# --- Ouvre la connexion control en trickle ---
CONTROL_PID="$(ouvre_connexion_control "$PORT" "$TRICKLE_HOLD_S")"

# Laisse le reacteur classifier et commencer a lire (bloquer, pre-fix) la
# connexion control AVANT de lancer la mesure de la fraiche -- court pour
# garder la quasi-totalite du TRICKLE_HOLD_S devant la mesure.
sleep 0.15

# --- CIBLE : GET statique FRAIS pendant que la connexion control trickle ses
# en-tetes. Sans le fix : le thread reacteur mono-thread est gele sur son
# read bloquant control -> la fraiche attend (ROUGE, proche de TRICKLE_HOLD_S
# - 0.3s). Avec le fix : servie immediatement (VERT). ---
CIBLE_RESULT="$(mesure_get_frais "$PORT")"
CIBLE_CODE="${CIBLE_RESULT%%|*}"
CIBLE_REST="${CIBLE_RESULT#*|}"
CIBLE_MS="${CIBLE_REST%%|*}"
CIBLE_CORPS="${CIBLE_REST##*|}"

kill -9 "$CONTROL_PID" 2>/dev/null
n=0
while [ "$n" -lt 20 ] && kill -0 "$CONTROL_PID" 2>/dev/null; do
    sleep 0.1
    n=$((n + 1))
done
CONTROL_PID=""

CIBLE_OK=0
if [ "$CIBLE_CODE" = "200" ] && [ "$CIBLE_CORPS" = "1" ] \
    && [ "$CIBLE_MS" -ge 0 ] && [ "$CIBLE_MS" -lt "$SEUIL_MS" ]; then
    CIBLE_OK=1
fi

if [ "$CIBLE_OK" = "1" ]; then
    echo "serve_control_plane_slowloris: CIBLE GREEN (statique frais servi en ${CIBLE_MS}ms pendant trickle control de ${TRICKLE_HOLD_S}s sur /health)"
else
    echo "serve_control_plane_slowloris: CIBLE RED (code=$CIBLE_CODE ms=$CIBLE_MS corps=$CIBLE_CORPS seuil=${SEUIL_MS}ms pendant trickle control de ${TRICKLE_HOLD_S}s)"
    RC_GLOBAL=1
fi

arrete_serveur

exit $RC_GLOBAL
