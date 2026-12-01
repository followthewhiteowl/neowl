#!/usr/bin/env bash
# Harnais boîte noire pour `owl dev` — résilience à une erreur de compilation
# pendant le run. Pendant que `owl dev` tourne, si le `.owl`
# surveillé devient invalide, le serveur NE DOIT PAS tomber : l'ancienne
# version continue de répondre (code 200, ancien corps) et l'erreur de
# compile s'affiche en clair au terminal (stdout/stderr du process).
#
# Le fichier surveillé est une COPIE de la fixture (tests/internal_fixtures/
# cli_dev/service_dev.owl) dans un répertoire temporaire jetable : on ne
# mute jamais un fichier committé.
#
# `owl dev` n'existe pas encore : ce harnais est ROUGE AUJOURD'HUI pour la
# BONNE raison (commande inconnue -> bannière d'usage, exit rapide, jamais
# "en écoute" -- donc la mutation du fichier n'a même pas lieu d'être
# exercée contre un serveur vivant).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si le serveur survit à l'erreur de compile, sert toujours
# l'ancien contenu, et affiche l'erreur au terminal (vert — après impl), 1 si
# rouge pour la bonne raison (dev pas encore reconnu) OU divergence
# inattendue, 2 si owl.exe/fixture introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_SRC="$OWL_ROOT/tests/internal_fixtures/cli_dev/service_dev.owl"
if [ ! -f "$FIXT_SRC" ]; then
    echo "fixture introuvable: $FIXT_SRC"
    exit 2
fi

WORKDIR="$(mktemp -d)"
cleanup() {
    [ -n "${PID:-}" ] && kill -0 "$PID" 2>/dev/null && { kill "$PID" 2>/dev/null; wait "$PID" 2>/dev/null; }
    rm -rf "$WORKDIR"
}
trap cleanup EXIT

cp "$FIXT_SRC" "$WORKDIR/service_dev.owl"

PORT="${OWL_DEV_TEST_PORT:-19825}"
OUT="$(mktemp)"

(cd "$WORKDIR" && "$OWL" dev "service_dev.owl" --port "$PORT") > "$OUT" 2>&1 &
PID=$!

DEADLINE=$((SECONDS + 5))
STATE="timeout"
while [ $SECONDS -lt $DEADLINE ]; do
    if grep -qE "en écoute|en ecoute" "$OUT" 2>/dev/null; then
        STATE="monte"
        break
    fi
    if ! kill -0 "$PID" 2>/dev/null; then
        STATE="sorti"
        break
    fi
    sleep 0.2
done

RC=1
RAISON=""

if [ "$STATE" != "monte" ]; then
    CONTENU="$(cat "$OUT")"
    if echo "$CONTENU" | grep -qi "Usage : owl <commande>"; then
        RAISON="BONNE raison -- 'owl dev' commande inconnue (bannière d'usage), feature pas encore implémentée"
    else
        RAISON="MAUVAISE raison -- sortie inattendue sous 'owl dev' : $CONTENU"
    fi
else
    # owl dev existe désormais : on exerce la résilience.
    AVANT="$(curl -s --max-time 2 "http://127.0.0.1:$PORT/texte" 2>/dev/null)"

    # Casse le fichier surveillé : syntaxe invalide (parenthèse non fermée).
    cat >> "$WORKDIR/service_dev.owl" <<'EOF'
// mutation de test : casse volontairement la syntaxe
CASSE_INVALIDE est un entier = (1 +
EOF

    # Laisse le temps au polling mtime (~250 ms annoncé) de détecter + recompiler.
    sleep 2

    APRES="$(curl -s --max-time 2 "http://127.0.0.1:$PORT/texte" 2>/dev/null)"
    CONTENU_TERM="$(cat "$OUT")"

    OK_SURVIT=0
    OK_ANCIEN_CONTENU=0
    OK_ERREUR_AFFICHEE=0
    kill -0 "$PID" 2>/dev/null && OK_SURVIT=1
    [ "$APRES" = "$AVANT" ] && [ -n "$APRES" ] && OK_ANCIEN_CONTENU=1
    echo "$CONTENU_TERM" | grep -qiE "erreur|error" && OK_ERREUR_AFFICHEE=1

    if [ "$OK_SURVIT" = "1" ] && [ "$OK_ANCIEN_CONTENU" = "1" ] && [ "$OK_ERREUR_AFFICHEE" = "1" ]; then
        RC=0
        RAISON="VERT -- le serveur survit, sert l'ancien contenu, affiche l'erreur de compile au terminal"
    else
        RAISON="ROUGE (MAUVAISE raison après impl) -- survit=$OK_SURVIT ancien_contenu=$OK_ANCIEN_CONTENU erreur_affichee=$OK_ERREUR_AFFICHEE"
    fi
fi

echo "--- sortie 'owl dev' ---"
cat "$OUT"
rm -f "$OUT"

echo "--- état constaté : $STATE ---"
echo "cli_dev_resilience_compile_error: RESULT: $([ "$RC" = "0" ] && echo GREEN || echo RED) ($RAISON)"
exit $RC
