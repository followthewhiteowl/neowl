#!/usr/bin/env bash
# Harnais boîte noire pour `owl dev` — injection dev-only du client de reload
#. Une page `text/html` servie sous `owl dev` doit contenir un
# petit `<script>` qui référence `/__owl_dev/reload` ; la MÊME page servie
# sous `owl serve` (prod) ne doit contenir AUCUNE injection. Une route
# `/texte` (texte brut, non-HTML) sert de non-régression : jamais d'injection
# hors `text/html`, dans aucun des deux modes.
#
# Les deux serveurs sont gardés VIVANTS pendant les curls, puis tués à la fin
# (le curl sur un serveur déjà mort est le piège que ce harnais évite). Avant
# impl, `owl dev` était une commande inconnue : le serveur dev ne montait pas,
# détecté comme rouge "bonne raison" (bannière d'usage).
#
# Fixture : tests/internal_fixtures/cli_dev/service_dev.owl (route GET /
# = page html/body complète, route GET /texte = texte brut).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si dev injecte et serve n'injecte jamais (vert), 1 si rouge,
# 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_dev"
FICHIER="service_dev.owl"
PORT_SERVE="${OWL_SERVE_TEST_PORT:-19821}"
PORT_DEV="${OWL_DEV_TEST_PORT:-19822}"

OUT_SERVE="$(mktemp)"
OUT_DEV="$(mktemp)"

# Lance les deux serveurs en fond (ils restent VIVANTS jusqu'au nettoyage final).
(cd "$FIXT_DIR" && "$OWL" serve "$FICHIER" --port "$PORT_SERVE") > "$OUT_SERVE" 2>&1 &
PID_SERVE=$!
(cd "$FIXT_DIR" && "$OWL" dev "$FICHIER" --port "$PORT_DEV") > "$OUT_DEV" 2>&1 &
PID_DEV=$!

# Attend le montage (ligne "en écoute") ou la mort d'un process, sous 6 s.
attend_etat() {
    local outfile="$1" pid="$2"
    local deadline=$((SECONDS + 6))
    while [ $SECONDS -lt $deadline ]; do
        if grep -qE "en écoute|en ecoute" "$outfile" 2>/dev/null; then echo "monte"; return; fi
        if ! kill -0 "$pid" 2>/dev/null; then echo "sorti"; return; fi
        sleep 0.2
    done
    echo "timeout"
}
STATE_SERVE="$(attend_etat "$OUT_SERVE" "$PID_SERVE")"
STATE_DEV="$(attend_etat "$OUT_DEV" "$PID_DEV")"

RC=1
RAISON=""

if [ "$STATE_DEV" != "monte" ]; then
    CONTENU_DEV="$(cat "$OUT_DEV")"
    if echo "$CONTENU_DEV" | grep -qi "Usage : owl <commande>"; then
        RAISON="BONNE raison -- 'owl dev' commande inconnue (bannière d'usage), feature pas encore implémentée"
    else
        RAISON="MAUVAISE raison -- 'owl dev' n'a pas monté : $CONTENU_DEV"
    fi
elif [ "$STATE_SERVE" != "monte" ]; then
    RAISON="MAUVAISE raison -- 'owl serve' (baseline censée fonctionner déjà) n'a pas démarré : $(cat "$OUT_SERVE")"
else
    # Les deux serveurs sont VIVANTS : on interroge le comportement réel.
    PAGE_SERVE="$(curl -s "http://127.0.0.1:$PORT_SERVE/" 2>/dev/null)"
    PAGE_DEV="$(curl -s "http://127.0.0.1:$PORT_DEV/" 2>/dev/null)"
    TEXTE_SERVE="$(curl -s "http://127.0.0.1:$PORT_SERVE/texte" 2>/dev/null)"
    TEXTE_DEV="$(curl -s "http://127.0.0.1:$PORT_DEV/texte" 2>/dev/null)"

    OK_SERVE_PAS_INJECTE=0
    OK_DEV_INJECTE=0
    OK_TEXTE_NON_INJECTE=0

    echo "$PAGE_SERVE" | grep -q "/__owl_dev/reload" || OK_SERVE_PAS_INJECTE=1
    echo "$PAGE_DEV"   | grep -q "/__owl_dev/reload" && OK_DEV_INJECTE=1
    if ! echo "$TEXTE_SERVE" | grep -q "/__owl_dev/reload" && ! echo "$TEXTE_DEV" | grep -q "/__owl_dev/reload"; then
        OK_TEXTE_NON_INJECTE=1
    fi

    if [ "$OK_SERVE_PAS_INJECTE" = "1" ] && [ "$OK_DEV_INJECTE" = "1" ] && [ "$OK_TEXTE_NON_INJECTE" = "1" ]; then
        RC=0
        RAISON="VERT -- owl dev injecte le client de reload en text/html, owl serve jamais, /texte jamais"
    else
        RAISON="ROUGE -- serve_pas_injecte=$OK_SERVE_PAS_INJECTE dev_injecte=$OK_DEV_INJECTE texte_non_injecte=$OK_TEXTE_NON_INJECTE"
    fi
fi

# Nettoyage systématique : tuer par PID ET par port (owl.exe peut survivre au
# kill du sous-shell sous Windows) — jamais de serveur de test orphelin.
kill "$PID_SERVE" "$PID_DEV" 2>/dev/null
wait "$PID_SERVE" 2>/dev/null
wait "$PID_DEV" 2>/dev/null
for P in "$PORT_SERVE" "$PORT_DEV"; do
    PID=$(netstat -ano 2>/dev/null | grep ":$P " | grep -i LISTENING | awk '{print $NF}' | head -1)
    [ -n "$PID" ] && taskkill //F //PID "$PID" >/dev/null 2>&1
done

echo "--- sortie 'owl dev' ---";   cat "$OUT_DEV"
echo "--- sortie 'owl serve' ---"; cat "$OUT_SERVE"
rm -f "$OUT_SERVE" "$OUT_DEV"

echo "--- état constaté : dev=$STATE_DEV serve=$STATE_SERVE ---"
echo "cli_dev_injection: RESULT: $([ "$RC" = "0" ] && echo GREEN || echo RED) ($RAISON)"
exit $RC
