#!/usr/bin/env bash
# Harnais boîte noire —  (findings F5+F18, CLAUDE-SECURITY-20261224-085727).
#
# Reproduit la fuite de credentials sortants sur redirection cross-origine :
# do_http_request_with_redirects (stdlib_http.c) réutilise le même HttpOpts
# sur chaque saut et ré-émet l'en-tête Authorization vers l'hôte de
# redirection, SANS jamais comparer l'origine (host:port) du saut suivant à
# celle du départ.
#
# Montage : deux VRAIS services `owl serve` (pas de mock sur HTTPEnvoie, le
# sujet sous test) sur deux ports -- deux origines distinctes au sens HTTP.
#   - servers/origin_service.owl (port 18996) : /redirige-cross saute vers
#     l'AUTRE port (18997, target_service.owl) ; /redirige-same saute vers
#     lui-même (même port, autre chemin).
#   - servers/target_service.owl (port 18997) : /echo renvoie l'Authorization
#     REÇU.
# Un troisième process, le CLIENT sous test (client/client_credentials.owl),
# est lancé en one-shot (pas `owl serve`) : il émet les deux requêtes via
# HTTPEnvoie() et trace ce qu'il observe en retour. L'assertion porte sur ce
# que target_service.owl a RECU (le corps de /echo, écrit par ce service
# après lecture de MoiMême..Requête..Entêtes), pas sur ce que le client a
# rendu -- c'est le pair qui dit la vérité sur ce qui est parti sur le fil.
#
# `servers/` et `client/` sont deux dossiers séparés : l'autodiscovery de
# script `owl serve`/`owl <script>` charge les voisins du MÊME dossier --
# sans la séparation, le client serait co-exécuté comme un voisin au
# montage des services (bruit, requêtes prématurées contre des ports pas
# encore en écoute). Dans `servers/`, les deux fichiers de service RESTENT
# voisins : chaque process sert donc les DEUX jeux de routes, chacun sur son
# propre port -- sans effet sur le test, un service de trop coexiste juste.
#
# Rouge attendu AVANT fix (bonne raison) : le corps de /echo cross-origine
# contient le jeton CROSS (fuite). Vert attendu APRÈS fix : le corps de
# /echo cross-origine est vide, et le témoin same-origin CONSERVE son jeton
# (non-régression des flux légitimes multi-hop).
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si cross-origine protégé ET same-origine préservé (vert
# attendu après fix), 1 sinon (rouge -- avant fix, ou régression), 2 si
# owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

# shellcheck source=tests/cli/serve/_lib.sh
. "$ROOT/../serve/_lib.sh"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

FIXT_DIR="$OWL_ROOT/tests/internal_fixtures/cli_http_redirect_credentials"
SERVERS_DIR="$FIXT_DIR/servers"
CLIENT="$FIXT_DIR/client/client_credentials.owl"
PORT_ORIGIN="${OWL_SERVE_TEST_PORT_ORIGIN:-18996}"
PORT_CIBLE="${OWL_SERVE_TEST_PORT_CIBLE:-18997}"

OUT_ORIGIN="$(mktemp)"
OUT_CIBLE="$(mktemp)"

(cd "$SERVERS_DIR" && "$OWL" serve origin_service.owl --port "$PORT_ORIGIN") > "$OUT_ORIGIN" 2>&1 &
PID_ORIGIN=$!
(cd "$SERVERS_DIR" && "$OWL" serve target_service.owl --port "$PORT_CIBLE") > "$OUT_CIBLE" 2>&1 &
PID_CIBLE=$!

teardown() {
    serve_teardown "$PID_ORIGIN"
    serve_teardown "$PID_CIBLE"
    rm -f "$OUT_ORIGIN" "$OUT_CIBLE"
}
trap teardown EXIT

serve_wait_mount "$OUT_ORIGIN" "" "$PID_ORIGIN"
ST_ORIGIN=$?
serve_wait_mount "$OUT_CIBLE" "" "$PID_CIBLE"
ST_CIBLE=$?

if [ "$ST_ORIGIN" -ne 0 ] || [ "$ST_CIBLE" -ne 0 ]; then
    echo "cli_http_redirect_cross_origin_credentials: RESULT: RED (montage des services en échec)"
    echo "--- sortie origin_service ---"; cat "$OUT_ORIGIN"
    echo "--- sortie target_service ---"; cat "$OUT_CIBLE"
    exit 1
fi

# --- Client sous test : HTTPEnvoie() réel, pas de mock -----------------
CLIENT_OUT="$("$OWL" "$CLIENT" 2>&1)"

CROSS_STATUT="$(echo "$CLIENT_OUT" | grep -o 'CROSS_STATUT=[0-9]*' | head -1 | cut -d= -f2)"
CROSS_CORPS="$(echo "$CLIENT_OUT" | grep -o 'CROSS_CORPS=\[[^]]*\]' | head -1)"
SAME_STATUT="$(echo "$CLIENT_OUT" | grep -o 'SAME_STATUT=[0-9]*' | head -1 | cut -d= -f2)"
SAME_CORPS="$(echo "$CLIENT_OUT" | grep -o 'SAME_CORPS=\[[^]]*\]' | head -1)"

RC=0

# --- Assertion 1 : cross-origine -- l'Authorization ne doit PAS fuiter ---
if [ "$CROSS_STATUT" = "200" ] && ! echo "$CROSS_CORPS" | grep -q "SECRET-TOKEN-CROSS"; then
    echo "cli_http_redirect_cross_origin_credentials_f5: RESULT: GREEN (Authorization absent chez l'autre origine -- $CROSS_CORPS)"
else
    echo "cli_http_redirect_cross_origin_credentials_f5: RESULT: RED (Authorization rejoué cross-origine -- statut=$CROSS_STATUT $CROSS_CORPS)"
    RC=1
fi

# --- Assertion 2 : same-origine -- témoin non-régression -----------------
if [ "$SAME_STATUT" = "200" ] && echo "$SAME_CORPS" | grep -q "SECRET-TOKEN-SAME"; then
    echo "cli_http_redirect_cross_origin_credentials_temoin_same_origin: RESULT: GREEN (Authorization conservé sur saut same-origin -- $SAME_CORPS)"
else
    echo "cli_http_redirect_cross_origin_credentials_temoin_same_origin: RESULT: RED (régression -- statut=$SAME_STATUT $SAME_CORPS)"
    RC=1
fi

if [ "$RC" -ne 0 ]; then
    echo "--- sortie client_credentials.owl ---"
    echo "$CLIENT_OUT"
fi

exit $RC
