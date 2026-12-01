#!/usr/bin/env bash
# Harnais boite noire pour `owl serve` -- rendu implicite d'un HtmlNœud assigné
# à `MoiMême..Réponse..Corps` (, Lot B). Quand le handler pose un
# HtmlNœud en Corps, le corps HTTP servi est la chaîne rendue
# (`HtmlNœudVersChaîne` implicite), Content-Type par défaut text/html.
#
# Fixture : tests/internal_fixtures/cli_serve_html_implicite/
# service_html_implicite.owl -- 3 routes GET sous /api :
#   - /liste      : HtmlNœud (<ul><li>a</li><li>b</li></ul>) posé en Corps
#   - /dangereux  : HtmlNœud avec un enfant texte "<b>" (échappement)
#   - /texte      : une chaîne normale posée en Corps (non-régression)
#
# /liste et /dangereux sont rendus en text/html (l'échappement des enfants
# texte traverse le rendu implicite). /texte, chaîne brute en Corps, reste
# servi tel quel : le rendu implicite ne concerne que les HtmlNœud.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si /liste et /dangereux sont rendus byte-exact avec
# Content-Type text/html ET /texte reste servi tel quel, 1 si le service ne
# monte pas ou si un cas diverge, 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_serve_html_implicite"
FICHIER="service_html_implicite.owl"
PORT="${OWL_SERVE_TEST_PORT:-19312}"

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
CT_LISTE=""
CT_DANGER=""
CT_TEXTE=""
BODY_LISTE=""
BODY_DANGER=""
BODY_TEXTE=""

if [ "$STATE" = "monte" ]; then
    BASE="http://127.0.0.1:$PORT/api"

    # 1) nominal : HtmlNœud rendu, byte-exact, Content-Type text/html
    BODY_LISTE="$(curl -s "$BASE/liste" 2>/dev/null)"
    CT_LISTE="$(curl -s -o /dev/null -D - "$BASE/liste" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    [ "$BODY_LISTE" = "<ul><li>a</li><li>b</li></ul>" ] && [[ "$CT_LISTE" == *"text/html"* ]] && OK[liste]=1 || OK[liste]=0

    # 2) échappement préservé à travers le rendu implicite
    BODY_DANGER="$(curl -s "$BASE/dangereux" 2>/dev/null)"
    CT_DANGER="$(curl -s -o /dev/null -D - "$BASE/dangereux" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    [ "$BODY_DANGER" = "<p>&lt;b&gt;</p>" ] && [[ "$CT_DANGER" == *"text/html"* ]] && OK[dangereux]=1 || OK[dangereux]=0

    # 3) non-régression : une chaîne normale en Corps n'est pas touchée
    BODY_TEXTE="$(curl -s "$BASE/texte" 2>/dev/null)"
    CT_TEXTE="$(curl -s -o /dev/null -D - "$BASE/texte" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    [ "$BODY_TEXTE" = "brut" ] && OK[texte]=1 || OK[texte]=0
fi

CONTENU="$(cat "$OUT")"
rm -f "$OUT"

if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
    wait "$PID" 2>/dev/null
fi

case "$STATE" in
    monte)
        if [ "${OK[liste]:-0}" = "1" ] && [ "${OK[dangereux]:-0}" = "1" ] && [ "${OK[texte]:-0}" = "1" ]; then
            echo "cli_serve_html_implicite: RESULT: GREEN (HtmlNœud rendu implicitement en Corps, text/html, échappement préservé, string non-régressée)"
            RC=0
        else
            echo "cli_serve_html_implicite: RESULT: RED -- détail des cas ci-dessous"
            echo "  liste=${OK[liste]:-?} content-type=$CT_LISTE body=[$BODY_LISTE]"
            echo "  dangereux=${OK[dangereux]:-?} content-type=$CT_DANGER body=[$BODY_DANGER]"
            echo "  texte=${OK[texte]:-?} body=[$BODY_TEXTE]"
            RC=1
        fi
        ;;
    sorti)
        echo "cli_serve_html_implicite: RESULT: RED (le service est sorti avant de monter -- cf sortie ci-dessous)"
        echo "--- sortie 'owl serve' ---"
        echo "$CONTENU"
        RC=1
        ;;
    timeout)
        echo "cli_serve_html_implicite: RESULT: RED (timeout -- ni erreur de compilation ni montage détectés sous 5s)"
        RC=1
        ;;
esac

exit $RC
