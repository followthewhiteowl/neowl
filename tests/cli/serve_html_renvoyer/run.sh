#!/usr/bin/env bash
# Harnais boite noire pour `owl serve` -- rendu implicite d'un HtmlNœud (ou d'un
# tableau de HtmlNœud = fragment) RENVOYÉ par un handler. Quand le
# handler fait `RENVOYER <HtmlNœud>`, le corps HTTP servi est l'arbre rendu,
# Content-Type par défaut text/html -- comme le chemin Corps (Lot B, ).
#
# Fixture : tests/internal_fixtures/cli_serve_html_renvoyer/service.owl
# 4 routes GET sous /api :
#   - /noeud    : RENVOYER {Balise = p, Enfants = ["x"]} -> <p>x</p>, text/html
#   - /fragment : RENVOYER [ {li a}, {li b} ] -> <li>a</li><li>b</li>, text/html
#   - /texte    : RENVOYER "brut" -> corps brut (non-régression)
#   - /json     : RENVOYER <structure> -> Content-Type application/json (non-rég)
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si tous les cas passent, 1 si le service ne monte pas ou si un
# cas diverge, 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_serve_html_renvoyer"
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
CT_NOEUD=""
CT_FRAG=""
CT_JSON=""
BODY_NOEUD=""
BODY_FRAG=""
BODY_TEXTE=""

if [ "$STATE" = "monte" ]; then
    BASE="http://127.0.0.1:$PORT/api"

    # 1) RENVOYER HtmlNœud -> arbre rendu byte-exact, Content-Type text/html
    BODY_NOEUD="$(curl -s "$BASE/noeud" 2>/dev/null)"
    CT_NOEUD="$(curl -s -o /dev/null -D - "$BASE/noeud" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    [ "$BODY_NOEUD" = "<p>x</p>" ] && [[ "$CT_NOEUD" == *"text/html"* ]] && OK[noeud]=1 || OK[noeud]=0

    # 2) RENVOYER tableau de HtmlNœud -> fragment concaténé (pas d'enveloppe)
    BODY_FRAG="$(curl -s "$BASE/fragment" 2>/dev/null)"
    CT_FRAG="$(curl -s -o /dev/null -D - "$BASE/fragment" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    [ "$BODY_FRAG" = "<li>a</li><li>b</li>" ] && [[ "$CT_FRAG" == *"text/html"* ]] && OK[fragment]=1 || OK[fragment]=0

    # 3) non-régression : RENVOYER chaine -> corps brut
    BODY_TEXTE="$(curl -s "$BASE/texte" 2>/dev/null)"
    [ "$BODY_TEXTE" = "brut" ] && OK[texte]=1 || OK[texte]=0

    # 4) non-régression : RENVOYER structure -> Content-Type application/json
    #    (on ne vérifie PAS le corps JSON byte-exact, juste le type)
    CT_JSON="$(curl -s -o /dev/null -D - "$BASE/json" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    [[ "$CT_JSON" == *"application/json"* ]] && OK[json]=1 || OK[json]=0
fi

CONTENU="$(cat "$OUT")"
rm -f "$OUT"

if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
    wait "$PID" 2>/dev/null
fi

case "$STATE" in
    monte)
        if [ "${OK[noeud]:-0}" = "1" ] && [ "${OK[fragment]:-0}" = "1" ] \
           && [ "${OK[texte]:-0}" = "1" ] && [ "${OK[json]:-0}" = "1" ]; then
            echo "cli_serve_html_renvoyer: RESULT: GREEN (RENVOYER HtmlNœud/fragment rendu en text/html, string et structure non-régressées)"
            RC=0
        else
            echo "cli_serve_html_renvoyer: RESULT: RED -- détail des cas ci-dessous"
            echo "  noeud=${OK[noeud]:-?} content-type=$CT_NOEUD body=[$BODY_NOEUD]"
            echo "  fragment=${OK[fragment]:-?} content-type=$CT_FRAG body=[$BODY_FRAG]"
            echo "  texte=${OK[texte]:-?} body=[$BODY_TEXTE]"
            echo "  json=${OK[json]:-?} content-type=$CT_JSON"
            RC=1
        fi
        ;;
    sorti)
        echo "cli_serve_html_renvoyer: RESULT: RED (le service est sorti avant de monter -- cf sortie ci-dessous)"
        echo "--- sortie 'owl serve' ---"
        echo "$CONTENU"
        RC=1
        ;;
    timeout)
        echo "cli_serve_html_renvoyer: RESULT: RED (timeout -- ni erreur de compilation ni montage détectés sous 5s)"
        RC=1
        ;;
esac

exit $RC
