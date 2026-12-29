#!/usr/bin/env bash
# Harnais boîte noire pour `owl serve` — preuve empirique 
# (acceptance 4) : les 3 backends de session (mémoire / fichier / cookie)
# marchent avec le MÊME handler, seul SessionParamètres..Mode change. Le
# comportement qui les distingue : un REDÉMARRAGE du process `owl serve`.
#   - sessionMémoire : stateful en RAM -> le compteur REPART à 1 (perdu).
#   - sessionFichier : stateful sur disque -> le compteur CONTINUE (3).
#   - sessionCookie  : stateless (donnée signée dans le cookie lui-même)
#     -> le compteur CONTINUE (3) même si le serveur ne gardait AUCUN état.
#
# Fixtures : tests/internal_fixtures/cli_session_modes_backend/{memoire,
# fichier,cookie}/service_compteur.owl -- une seule route GET
# /api/compteur par dossier (dossiers séparés pour éviter toute collision
# de route si `owl serve` scanne les voisins du répertoire).
#
# Séquence par mode : monte le serveur, 2 requêtes (attendu 1,2), tue le
# process, remonte le MÊME serveur sur le MÊME port avec le MÊME jar de
# cookie, 1 requête de plus (attendu 1 pour mémoire, 3 pour fichier/cookie).
#
# PORT DYNAMIQUE : le port n'est PAS codé en dur. Un port fixe est
# architecturalement incompatible avec la batterie dual-plateforme
# : la batterie Linux relance CE MÊME test, avec CES MÊMES ports,
# DANS WSL2 sur le MÊME hôte. La redirection localhost de WSL2 réserve
# côté Windows (127.0.0.1) tout port écouté par l'invité ; ces réservations
# fuitent et survivent à l'arrêt de la distro -- invisibles à netstat /
# Get-NetTCPConnection, absentes de `excludedportrange`, elles bloquent le
# bind avec WSAEADDRINUSE (10048) sur le TOUT PREMIER bind d'un process frais.
# Le test choisit donc dynamiquement un port libre (en sondant des candidats
# via owl lui-même : un port réservé fait sortir le process immédiatement) et
# RÉUTILISE ce port pour le redémarrage -- ce qui préserve la sémantique
# « même port au restart » sans jamais se coupler à un numéro fixe.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les 3 séquences matchent, 1 si au moins une rougit,
# 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

# Helpers partagés : montage fiable (budget généreux anti-cold-start Defender,
# là où l'ancien deadline 5 s en dur flakait) + teardown robuste.
# shellcheck source=../serve/_lib.sh
. "$OWL_ROOT/tests/cli/serve/_lib.sh"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

BASE_DIR="$OWL_ROOT/tests/internal_fixtures/cli_session_modes_backend"
FICHIER="service_compteur.owl"

RC_GLOBAL=0

# Lance un `owl serve` en tâche de fond sur $1=port, sortie dans $2=outfile.
# Pose la variable globale PID.
serve_start() {
    local port="$1" outfile="$2"
    (cd "$FIXT_DIR" && "$OWL" serve "$FICHIER" --port "$port") > "$outfile" 2>&1 &
    PID=$!
}

# Trouve un port libre et y monte le serveur. Sonde des candidats dans une
# bande stable (hors éphémère 49152+, hors les réservations WSL historiques) :
# un port réservé/pris fait sortir le process tout de suite, on passe au
# suivant. Pose PORT + PID en cas de succès. Retour 0 = monté, 1 = échec non
# lié au port (compile/démarrage -- l'appelant inspecte $OUT).
serve_pick_and_start() {
    local outfile="$1"
    local cand=$(( 20000 + (RANDOM % 18000) ))   # 20000-37999
    local tries=0
    while [ "$tries" -lt 25 ]; do
        : > "$outfile"
        serve_start "$cand" "$outfile"
        if serve_wait_mount "$outfile" "${OWL_SERVE_MOUNT_BUDGET:-30}" "$PID"; then
            PORT="$cand"
            return 0
        fi
        serve_teardown "$PID"
        # Sortie précoce avec un échec de bind -> port réservé/pris : candidat
        # suivant. Toute autre sortie précoce = vrai défaut (compile, etc.).
        if grep -qiE "bind|ecoute impossible|écoute impossible" "$outfile" 2>/dev/null; then
            cand=$((cand + 1))
            tries=$((tries + 1))
            continue
        fi
        return 1
    done
    return 1
}

# Redémarre le serveur sur le MÊME port (qu'on vient de libérer). Un rebind
# immédiat peut rarement perdre au sprint contre une réaffectation du port :
# on retente brièvement sur le même port avant d'abandonner. Pose PID.
# Retour 0 = remonté, 2 = jamais remonté.
serve_restart_same_port() {
    local port="$1" outfile="$2"
    local tries=0
    while [ "$tries" -lt 5 ]; do
        : > "$outfile"
        serve_start "$port" "$outfile"
        if serve_wait_mount "$outfile" "${OWL_SERVE_MOUNT_BUDGET:-30}" "$PID"; then
            return 0
        fi
        serve_teardown "$PID"
        sleep 0.3
        tries=$((tries + 1))
    done
    return 2
}

test_mode() {
    local MODE_NOM="$1" ATTENDU_APRES_REDEMARRAGE="$2"
    FIXT_DIR="$BASE_DIR/$MODE_NOM"
    local OUT JAR SNAPSHOT_AVANT SNAPSHOT_APRES
    local R1 R2 R3 STATE STATE2

    SNAPSHOT_AVANT="$(find "$FIXT_DIR" -type f | sort)"

    OUT="$(mktemp)"
    JAR="$(mktemp)"

    PORT=""
    if serve_pick_and_start "$OUT"; then
        STATE="monte"
    else
        STATE="echec"
    fi

    R1="" ; R2="" ; R3=""
    if [ "$STATE" = "monte" ]; then
        R1="$(curl -s -c "$JAR" -b "$JAR" "http://127.0.0.1:$PORT/api/compteur" 2>/dev/null)"
        R2="$(curl -s -c "$JAR" -b "$JAR" "http://127.0.0.1:$PORT/api/compteur" 2>/dev/null)"
    fi
    local CONTENU1="$(cat "$OUT")"

    serve_teardown "$PID"

    STATE2="jamais_tente"
    if [ "$STATE" = "monte" ]; then
        if serve_restart_same_port "$PORT" "$OUT"; then
            STATE2="monte"
            R3="$(curl -s -c "$JAR" -b "$JAR" "http://127.0.0.1:$PORT/api/compteur" 2>/dev/null)"
        else
            STATE2="sorti"
        fi
        serve_teardown "$PID"
    fi

    local CONTENU2="$(cat "$OUT")"
    rm -f "$OUT" "$JAR"

    # Nettoyage des fichiers éventuellement créés par le backend fichier.
    SNAPSHOT_APRES="$(find "$FIXT_DIR" -type f | sort)"
    comm -13 <(echo "$SNAPSHOT_AVANT") <(echo "$SNAPSHOT_APRES") | while read -r f; do
        [ -n "$f" ] && rm -f "$f"
    done

    echo "cli_session_modes_backend[$MODE_NOM]: port=$PORT avant_redémarrage=($R1,$R2) après_redémarrage=$R3 (attendu $ATTENDU_APRES_REDEMARRAGE)"

    if [ "$STATE" != "monte" ]; then
        echo "cli_session_modes_backend[$MODE_NOM]: RESULT: RED (le serveur n'a pas monté -- $CONTENU1)"
        return 1
    fi
    if [ "$STATE2" != "monte" ]; then
        echo "cli_session_modes_backend[$MODE_NOM]: RESULT: RED (le redémarrage n'a pas remonté -- $CONTENU2)"
        return 1
    fi
    if [ "$R1" = "1" ] && [ "$R2" = "2" ] && [ "$R3" = "$ATTENDU_APRES_REDEMARRAGE" ]; then
        echo "cli_session_modes_backend[$MODE_NOM]: RESULT: GREEN"
        return 0
    fi
    echo "cli_session_modes_backend[$MODE_NOM]: RESULT: RED (séquence inattendue)"
    return 1
}

test_mode memoire 1  || RC_GLOBAL=1
test_mode fichier 3  || RC_GLOBAL=1
test_mode cookie  3  || RC_GLOBAL=1

exit $RC_GLOBAL
