#!/usr/bin/env bash
# Harnais boite noire pour `owl serve` — montage statique MULTIPLE sur un
# ServiceREST : deux `FichiersStatiques` à préfixes DISJOINTS
# coexistent sur le même service.
#
# Fixture : tests/internal_fixtures/cli_serve_fichiers_statiques_multi/
# service_fichiers_statiques_multi.owl déclare deux montages sous
# UrlBase = ["api"] :
#   - PréfixeUrl: ["static"], DossierSource: "assets_static" -> /api/static/
#   - PréfixeUrl: ["media"],  DossierSource: "assets_media"  -> /api/media/
# ./assets_static contient app.css, ./assets_media contient photo.txt.
#
# Comportement vérifié : le service démarre avec les DEUX montages, chaque
# fichier est servi octet pour octet sous SON préfixe (vérifié par `cmp`),
# et un fichier d'un montage n'est PAS accessible sous le préfixe de
# l'autre montage (404 propre).
#
# AUJOURD'HUI (modèle singulier, garde "montage unique", ) : la
# compilation du service échoue dès la 2e déclaration FichiersStatiques ->
# le service ne démarre jamais. Rouge attendu, pour la BONNE raison
# (compilation en échec, pas un bug de routage).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les deux montages servent chacun leur fichier et
# s'étanchent mutuellement (vert attendu après impl), 1 si le service ne
# démarre pas ou si un des cas diverge, 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_serve_fichiers_statiques_multi"
FICHIER="service_fichiers_statiques_multi.owl"
PORT="${OWL_SERVE_TEST_PORT:-19317}"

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

if [ "$STATE" = "monte" ]; then
    BASE="http://127.0.0.1:$PORT/api"

    # 1) fichier du montage /static servi octet pour octet, bon Content-Type
    TMP_CSS="$(mktemp)"
    curl -s -o "$TMP_CSS" "$BASE/static/app.css" 2>/dev/null
    CT_CSS="$(curl -s -o /dev/null -D - "$BASE/static/app.css" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    cmp -s "$TMP_CSS" "$FIXT_DIR/assets_static/app.css" && [[ "$CT_CSS" == *"text/css"* ]] && OK[static]=1 || OK[static]=0

    # 2) fichier du montage /media servi octet pour octet, bon Content-Type
    TMP_TXT="$(mktemp)"
    curl -s -o "$TMP_TXT" "$BASE/media/photo.txt" 2>/dev/null
    CT_TXT="$(curl -s -o /dev/null -D - "$BASE/media/photo.txt" 2>/dev/null | grep -i '^content-type:' | tr -d '\r')"
    cmp -s "$TMP_TXT" "$FIXT_DIR/assets_media/photo.txt" && [[ "$CT_TXT" == *"text/plain"* ]] && OK[media]=1 || OK[media]=0

    # 3) étanchéité : le fichier de /static n'est pas servi sous /media, et
    #    réciproquement -> 404 propre dans les deux sens.
    CODE_CROSS1="$(curl -s -o /dev/null -w '%{http_code}' "$BASE/media/app.css" 2>/dev/null)"
    CODE_CROSS2="$(curl -s -o /dev/null -w '%{http_code}' "$BASE/static/photo.txt" 2>/dev/null)"
    [ "$CODE_CROSS1" = "404" ] && [ "$CODE_CROSS2" = "404" ] && OK[etanche]=1 || OK[etanche]=0

    rm -f "$TMP_CSS" "$TMP_TXT" 2>/dev/null
fi

CONTENU="$(cat "$OUT")"
rm -f "$OUT"

if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null
    wait "$PID" 2>/dev/null
fi

case "$STATE" in
    monte)
        if [ "${OK[static]:-0}" = "1" ] && [ "${OK[media]:-0}" = "1" ] && [ "${OK[etanche]:-0}" = "1" ]; then
            echo "cli_serve_fichiers_statiques_multi: RESULT: GREEN (static/media servis byte-exact, bon Content-Type, étanchéité croisée 404)"
            RC=0
        else
            echo "cli_serve_fichiers_statiques_multi: RESULT: RED (MAUVAISE raison -- détail des cas ci-dessous)"
            echo "  static=${OK[static]:-?} content-type=$CT_CSS"
            echo "  media=${OK[media]:-?} content-type=$CT_TXT"
            echo "  etanche=${OK[etanche]:-?} code_cross1=$CODE_CROSS1 code_cross2=$CODE_CROSS2"
            echo "--- sortie 'owl serve' ---"
            echo "$CONTENU"
            RC=1
        fi
        ;;
    sorti)
        echo "cli_serve_fichiers_statiques_multi: RESULT: RED (le service est sorti avant de monter -- attendu aujourd'hui, modèle singulier -- cf sortie ci-dessous)"
        echo "--- sortie 'owl serve' ---"
        echo "$CONTENU"
        RC=1
        ;;
    timeout)
        echo "cli_serve_fichiers_statiques_multi: RESULT: RED (timeout -- ni erreur de compilation ni montage détectés sous 5s)"
        RC=1
        ;;
esac

exit $RC
