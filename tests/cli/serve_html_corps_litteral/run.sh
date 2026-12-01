#!/usr/bin/env bash
# Harnais boite noire pour `owl serve` -- affectation d'un littéral `{...}`
# HtmlNœud NU (sans variable typée intermédiaire) à `MoiMême..Réponse..Corps`
# (, Lot B). Aujourd'hui ce littéral échoue à la compilation
# (« Littéral { ... } sans type cible », Corps n'a pas de type déclaré) : le
# service ne monte pas et ce harnais sort RED. Une fois le Lot B implémenté,
# le littéral doit compiler et le corps HTTP servi doit être la chaîne rendue
# (`<h1>Oracle IT</h1>`), Content-Type text/html.
#
# Fixture : tests/internal_fixtures/cli_serve_html_corps_litteral/service.owl
# -- 1 route GET /api/page qui fait :
#   MoiMême..Réponse..Corps = {Balise = h1, Enfants = ["Oracle IT"]}
#
# Dossier ISOLÉ (ne réutilise pas tests/internal_fixtures/cli_serve_html_implicite/
# qui reste vert avec une variable typée intermédiaire) pour ne pas régresser
# ce cas déjà couvert.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si /page est rendu byte-exact `<h1>Oracle IT</h1>` avec
# Content-Type text/html, 1 si le service ne monte pas (RED attendu tant que
# le Lot B n'est pas implémenté) ou si le corps diverge, 2 si owl.exe
# introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_serve_html_corps_litteral"
FICHIER="service.owl"
PORT="${OWL_SERVE_TEST_PORT:-19313}"

OUT="$(mktemp)"

(cd "$FIXT_DIR" && "$OWL" serve "$FICHIER" --port "$PORT") > "$OUT" 2>&1 &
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
declare -A OK
CT_PAGE=""
BODY_PAGE=""

if [ "$STATE" = "monte" ]; then
    BASE="http://127.0.0.1:$PORT/api"

    BODY_PAGE="$(curl -s "$BASE/page" 2>/dev/null)"
    CT_PAGE="$(curl -s -o /dev/null -D - "$BASE/page" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    [ "$BODY_PAGE" = "<h1>Oracle IT</h1>" ] && [[ "$CT_PAGE" == *"text/html"* ]] && OK[page]=1 || OK[page]=0
fi

CONTENU="$(cat "$OUT")"
rm -f "$OUT"

if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
    wait "$PID" 2>/dev/null
fi

case "$STATE" in
    monte)
        if [ "${OK[page]:-0}" = "1" ]; then
            echo "cli_serve_html_corps_litteral: RESULT: GREEN (littéral HtmlNœud nu en Corps rendu implicitement, text/html)"
            RC=0
        else
            echo "cli_serve_html_corps_litteral: RESULT: RED -- détail du cas ci-dessous"
            echo "  page=${OK[page]:-?} content-type=$CT_PAGE body=[$BODY_PAGE]"
            RC=1
        fi
        ;;
    sorti)
        echo "cli_serve_html_corps_litteral: RESULT: RED (le service est sorti avant de monter -- cf sortie ci-dessous)"
        echo "--- sortie 'owl serve' ---"
        echo "$CONTENU"
        RC=1
        ;;
    timeout)
        echo "cli_serve_html_corps_litteral: RESULT: RED (timeout -- ni erreur de compilation ni montage détectés sous 5s)"
        RC=1
        ;;
esac

exit $RC
