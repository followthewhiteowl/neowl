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
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Statut attendu AUJOURD'HUI (avant impl ) : rouge -- surface
# SessionStructure/SessionParamètres inconnue. NON câblé dans
# scripts/run_all_checks.sh tant que  n'est pas implémenté.
#
# NOTE implementer : le mode sessionFichier écrit potentiellement des
# fichiers de session sur disque dans le dossier de la fixture (chemin de
# stockage non spécifié par le ticket, laissé à l'implémentation). Ce
# script fait un snapshot du contenu du dossier AVANT/APRÈS pour nettoyer
# tout fichier créé en cours de route -- si le mécanisme réel stocke
# ailleurs (hors du dossier fixture), ce nettoyage est un no-op inoffensif,
# mais il faudra alors ajouter le nettoyage réel au bon endroit.
#
# Exit code : 0 si les 3 séquences matchent (vert attendu après impl), 1
# si au moins une rougit (bonne ou mauvaise raison -- voir sortie), 2 si
# owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

BASE_DIR="$OWL_ROOT/tests/internal_fixtures/cli_session_modes_backend"
FICHIER="service_compteur.owl"

RC_GLOBAL=0

test_mode() {
    local MODE_NOM="$1" PORT="$2" ATTENDU_APRES_REDEMARRAGE="$3"
    local FIXT_DIR="$BASE_DIR/$MODE_NOM"
    local OUT JAR SNAPSHOT_AVANT SNAPSHOT_APRES PID STATE DEADLINE
    local R1 R2 R3

    SNAPSHOT_AVANT="$(find "$FIXT_DIR" -type f | sort)"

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

    R1="" ; R2="" ; R3=""
    if [ "$STATE" = "monte" ]; then
        R1="$(curl -s -c "$JAR" -b "$JAR" "http://127.0.0.1:$PORT/api/compteur" 2>/dev/null)"
        R2="$(curl -s -c "$JAR" -b "$JAR" "http://127.0.0.1:$PORT/api/compteur" 2>/dev/null)"
    fi
    local CONTENU1="$(cat "$OUT")"

    if kill -0 "$PID" 2>/dev/null; then
        kill "$PID" 2>/dev/null
        wait "$PID" 2>/dev/null
    fi

    local STATE2="jamais_tente"
    if [ "$STATE" = "monte" ]; then
        : > "$OUT"
        (cd "$FIXT_DIR" && "$OWL" serve "$FICHIER" --port "$PORT") > "$OUT" 2>&1 &
        PID=$!
        DEADLINE=$((SECONDS + 5))
        STATE2="timeout"
        while [ $SECONDS -lt $DEADLINE ]; do
            if grep -qE "en écoute|en ecoute" "$OUT" 2>/dev/null; then STATE2="monte"; break; fi
            if ! kill -0 "$PID" 2>/dev/null; then STATE2="sorti"; break; fi
            sleep 0.2
        done
        if [ "$STATE2" = "monte" ]; then
            R3="$(curl -s -c "$JAR" -b "$JAR" "http://127.0.0.1:$PORT/api/compteur" 2>/dev/null)"
        fi
        if kill -0 "$PID" 2>/dev/null; then
            kill "$PID" 2>/dev/null
            wait "$PID" 2>/dev/null
        fi
    fi

    local CONTENU2="$(cat "$OUT")"
    rm -f "$OUT" "$JAR"

    # Nettoyage des fichiers éventuellement créés par le backend fichier.
    SNAPSHOT_APRES="$(find "$FIXT_DIR" -type f | sort)"
    comm -13 <(echo "$SNAPSHOT_AVANT") <(echo "$SNAPSHOT_APRES") | while read -r f; do
        [ -n "$f" ] && rm -f "$f"
    done

    echo "cli_session_modes_backend[$MODE_NOM]: avant_redémarrage=($R1,$R2) après_redémarrage=$R3 (attendu $ATTENDU_APRES_REDEMARRAGE)"

    if [ "$STATE" != "monte" ]; then
        if echo "$CONTENU1" | grep -qi "SessionStructure" && echo "$CONTENU1" | grep -qi "inconnue"; then
            echo "cli_session_modes_backend[$MODE_NOM]: RESULT: RED (bonne raison -- SessionStructure inconnue, feat/2540 pas encore implémenté)"
        else
            echo "cli_session_modes_backend[$MODE_NOM]: RESULT: RED (MAUVAISE raison -- $CONTENU1)"
        fi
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

test_mode memoire 19221 1  || RC_GLOBAL=1
test_mode fichier 19222 3  || RC_GLOBAL=1
test_mode cookie  19223 3  || RC_GLOBAL=1

exit $RC_GLOBAL
