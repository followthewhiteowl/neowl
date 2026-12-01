#!/usr/bin/env bash
# Harnais boite noire pour `owl serve` -- charset UTF-8 sur les Content-Type
# DÉDUITS des réponses texte. OWL stocke tout en UTF-8 : un
# text/html / text/plain déduit sans `; charset=utf-8` laisse le navigateur
# deviner Latin-1 -> mojibake sur les accents ("Version 1 â€” edite").
#
# Fixture : tests/internal_fixtures/cli_serve_charset_utf8/service_charset.owl
# 4 routes GET sous /api :
#   - /html            : RENVOYER HtmlNœud accentué -> text/html; charset=utf-8
#   - /texte           : RENVOYER chaîne accentuée  -> text/plain; charset=utf-8
#   - /json            : RENVOYER structure         -> application/json (SANS charset)
#   - /type-explicite  : TypeContenu = "text/html"  -> respecté tel quel (SANS charset)
#
# Le serveur reste VIVANT pendant tous les curl (pas de kill-before-curl).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les 4 cas sont conformes, 1 si le service ne monte pas ou
# si un cas diverge, 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_serve_charset_utf8"
FICHIER="service_charset.owl"
PORT="${OWL_SERVE_TEST_PORT:-19347}"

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
CT_HTML=""
CT_TEXTE=""
CT_JSON=""
CT_EXPL=""

ct_of() {
    # Lit l'en-tête Content-Type (minuscule, \r retiré), serveur gardé vivant.
    curl -s -o /dev/null -D - "$1" 2>/dev/null \
        | grep -i '^content-type:' | tr -d '\r' | tr '[:upper:]' '[:lower:]'
}

if [ "$STATE" = "monte" ]; then
    BASE="http://127.0.0.1:$PORT/api"

    # 1) HtmlNœud déduit -> text/html; charset=utf-8
    CT_HTML="$(ct_of "$BASE/html")"
    [[ "$CT_HTML" == *"text/html"* && "$CT_HTML" == *"charset=utf-8"* ]] && OK[html]=1 || OK[html]=0

    # 2) chaîne déduite -> text/plain; charset=utf-8
    CT_TEXTE="$(ct_of "$BASE/texte")"
    [[ "$CT_TEXTE" == *"text/plain"* && "$CT_TEXTE" == *"charset=utf-8"* ]] && OK[texte]=1 || OK[texte]=0

    # 3) structure -> application/json SANS charset (UTF-8 par spec)
    CT_JSON="$(ct_of "$BASE/json")"
    [[ "$CT_JSON" == *"application/json"* && "$CT_JSON" != *"charset"* ]] && OK[json]=1 || OK[json]=0

    # 4) TypeContenu explicite -> respecté tel quel, pas de charset injecté
    CT_EXPL="$(ct_of "$BASE/type-explicite")"
    [[ "$CT_EXPL" == *"text/html"* && "$CT_EXPL" != *"charset"* ]] && OK[explicite]=1 || OK[explicite]=0
fi

CONTENU="$(cat "$OUT")"
rm -f "$OUT"

if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
    wait "$PID" 2>/dev/null
fi

case "$STATE" in
    monte)
        if [ "${OK[html]:-0}" = "1" ] && [ "${OK[texte]:-0}" = "1" ] && \
           [ "${OK[json]:-0}" = "1" ] && [ "${OK[explicite]:-0}" = "1" ]; then
            echo "cli_serve_charset_utf8: RESULT: GREEN (text/* déduit porte charset=utf-8, json/explicite inchangés)"
            RC=0
        else
            echo "cli_serve_charset_utf8: RESULT: RED -- détail des cas ci-dessous"
            echo "  html=${OK[html]:-?} content-type=[$CT_HTML]"
            echo "  texte=${OK[texte]:-?} content-type=[$CT_TEXTE]"
            echo "  json=${OK[json]:-?} content-type=[$CT_JSON]"
            echo "  explicite=${OK[explicite]:-?} content-type=[$CT_EXPL]"
            RC=1
        fi
        ;;
    sorti)
        echo "cli_serve_charset_utf8: RESULT: RED (le service est sorti avant de monter -- cf sortie ci-dessous)"
        echo "--- sortie 'owl serve' ---"
        echo "$CONTENU"
        RC=1
        ;;
    timeout)
        echo "cli_serve_charset_utf8: RESULT: RED (timeout -- ni erreur de compilation ni montage détectés sous 5s)"
        RC=1
        ;;
esac

exit $RC
