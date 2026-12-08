#!/usr/bin/env bash
# Helpers partagés des harnais boîte noire `owl serve` / `owl dev`.
#
# Sourcé par les run.sh qui lancent un serveur natif en tâche de fond et
# doivent (1) attendre son montage de façon fiable, (2) le tuer proprement.
#
# Les deux fonctions existaient copiées-collées dans chaque harnais, avec un
# deadline de montage à 5 s EN DUR. Trop court sous la taxe Defender cold-start
# (owl.exe frais = ~124 Mo re-scannés >5 s au 1er spawn) : le serveur monte
# RÉELLEMENT mais imprime "en écoute" après le deadline -> RED par faux timeout
# (flake non déterministe). Le budget par défaut est donc généreux, avec retour
# immédiat dès le montage (rapide quand le binaire est chaud).
#
# Chaque harnais garde SA propre logique de verdict (GREEN/RED selon ce qu'il
# attend) : ces helpers ne font QUE la détection de montage et le teardown.

# serve_wait_mount <outfile> [budget_s] [pid]
#
#   Poll (sleep 0.2) la sortie <outfile> jusqu'à l'un de :
#     - le serveur imprime sa ligne de montage ("en écoute" / "en ecoute")
#     - le process <pid> (s'il est fourni) meurt avant de monter
#       (échec de compilation / démarrage -- l'appelant inspecte le contenu)
#     - le budget est écoulé
#
#   Budget : arg 2 s'il est non vide, sinon $OWL_SERVE_MOUNT_BUDGET, sinon 30 s.
#   Généreux par défaut pour absorber un cold-start ; retour immédiat dès le
#   montage, donc quasi gratuit quand le binaire est chaud.
#
#   Code retour :
#     0  monté ("en écoute" détecté)
#     1  le process est sorti avant de monter (erreur compile/démarrage probable)
#     2  budget écoulé sans montage ni sortie du process
serve_wait_mount() {
    local outfile="$1"
    local budget="${2:-${OWL_SERVE_MOUNT_BUDGET:-30}}"
    local pid="${3:-}"
    local mount_re='en écoute|en ecoute'
    local deadline=$((SECONDS + budget))

    while [ "$SECONDS" -lt "$deadline" ]; do
        if grep -qE "$mount_re" "$outfile" 2>/dev/null; then
            return 0
        fi
        if [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null; then
            # Process sorti : il a pu imprimer la ligne de montage juste avant
            # de mourir -- on re-teste avant de conclure à l'échec.
            grep -qE "$mount_re" "$outfile" 2>/dev/null && return 0
            return 1
        fi
        sleep 0.2
    done
    return 2
}

# serve_teardown <pid>
#
#   Tue le serveur natif de façon robuste et idempotente : SIGTERM, courte
#   attente de sortie propre, puis SIGKILL si récalcitrant. Sans effet si <pid>
#   est vide ou déjà mort -- appelable par un `trap` ET en fin normale sans
#   double-kill nuisible.
serve_teardown() {
    local pid="${1:-}"
    [ -n "$pid" ] || return 0

    if kill -0 "$pid" 2>/dev/null; then
        kill "$pid" 2>/dev/null
        local n=0
        while [ "$n" -lt 10 ] && kill -0 "$pid" 2>/dev/null; do
            sleep 0.1
            n=$((n + 1))
        done
        kill -9 "$pid" 2>/dev/null
        wait "$pid" 2>/dev/null
    fi
    return 0
}
