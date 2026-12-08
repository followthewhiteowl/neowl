#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
# retry_link.sh — enveloppe une commande de link et la reessaie sur verrou
# transitoire du fichier de sortie.
#
# Sous Windows, lld-link ecrit le .exe directement : impossible de l'ecraser
# tant qu'un process le tient ouvert (antivirus scannant le binaire frais,
# zombie `owl serve`/`owl dev`, build concurrent). Resultat historique :
#   lld-link: error: failed to write output 'owl.exe': Permission denied
# -> build casse d'un coup alors qu'un verrou transitoire se resout en
# quelques secondes. Ce wrapper transforme ce verrou en courte attente.
#
# Branche via RULE_LAUNCH_LINK dans CMakeLists.txt : CMake prefixe CHAQUE
# commande de link par `bash <...>/retry_link.sh`, donc "$@" = la commande
# de link complete (zig-c++ + flags + @rsp). On la relance telle quelle,
# sans toucher au quoting.
#
# Scope strict : on ne reessaie QUE si la sortie trahit un verrou d'ecriture.
# Une vraie erreur de link (symbole non resolu, lib manquante) echoue
# immediatement — pas de 5 retries inutiles qui masquent le diagnostic.

set -u

if [ "$#" -eq 0 ]; then
    echo "retry_link: aucune commande de link fournie" >&2
    exit 2
fi

max_attempts=8
# 7 attentes entre 8 tentatives : backoff 0.5 -> 1 -> 2 -> 4 -> 8 -> 10 -> 15
# (total ~40.5s). Dimensionne pour SURVIVRE a un verrou soutenu, pas seulement
# transitoire : le scan Defender d'un binaire frais ~124 Mo tient le fichier
# 20-40s ; un rebuild dans cette fenetre butait avant (7.5s trop court).
delays=(0.5 1 2 4 8 10 15)

attempt=1
while : ; do
    # Capture la sortie combinee (le linker ecrit ses erreurs sur stderr) pour
    # pouvoir decider retry-vs-echec, puis on la re-emet telle quelle.
    out="$("$@" 2>&1)"
    rc=$?

    if [ -n "$out" ]; then
        printf '%s\n' "$out"
    fi

    if [ "$rc" -eq 0 ]; then
        exit 0
    fi

    # Retry UNIQUEMENT sur un verrou d'ecriture transitoire. Les formulations
    # possibles : lld-link "failed to write output ... Permission denied", et
    # le message Windows sous-jacent "used by another process".
    if printf '%s' "$out" | grep -qiE 'Permission denied|failed to write output|used by another process'; then
        if [ "$attempt" -ge "$max_attempts" ]; then
            echo "retry_link: abandon apres $max_attempts tentatives, sortie toujours verrouillee" >&2
            exit "$rc"
        fi
        d="${delays[$((attempt - 1))]}"
        echo "retry_link: sortie verrouillee, tentative $attempt/$max_attempts echouee, attente ${d}s" >&2
        sleep "$d"
        attempt=$((attempt + 1))
        continue
    fi

    # Vraie erreur de link -> echec immediat, on ne masque rien.
    exit "$rc"
done
