#!/usr/bin/env bash
#  — verrou du durcissement du repertoire de cache d'extraction
# single-file (secure_cache_dir, src/payload_extract.c).
#
# Extrait le corps REEL de secure_cache_dir depuis src/payload_extract.c
# (bornage sur la signature exacte) et le compile a la volee avec test_main.c
# (driver + fixtures de systeme de fichiers synthetiques). Aucune
# reimplementation : on teste le code source du jour.
#
# POSIX uniquement : le vecteur reel est /tmp partage. Sur Windows %TEMP% est
# per-user (menace neutralisee) et la branche _WIN32 de secure_cache_dir tire
# windows.h, hors perimetre de ce harnais — SKIP explicite (exit 0 logge).
#
# Exit code : 0 vert (ou skip), 1 rouge, 2 erreur d'infrastructure (extraction
# ou compilation impossible — p.ex. fonction absente avant impl).
set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"
SRC_PAYLOAD_C="$OWL_ROOT/src/payload_extract.c"

case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        echo "payload_cache_secure: SKIP (Windows %TEMP% per-user, menace POSIX /tmp hors perimetre)"
        exit 0
        ;;
esac

if [ ! -f "$SRC_PAYLOAD_C" ]; then
    echo "payload_cache_secure: src/payload_extract.c introuvable ($SRC_PAYLOAD_C)"
    exit 2
fi

EXTRACTED="$ROOT/_extracted_secure.c"
awk '
/^static int secure_cache_dir\(/ { found=1 }
found {
    print
    n = gsub(/\{/, "{"); depth += n
    n = gsub(/\}/, "}"); depth -= n
    if (depth == 0 && NR > 1 && found_body) { exit }
    if (depth > 0) found_body=1
}
' "$SRC_PAYLOAD_C" > "$EXTRACTED"

if [ ! -s "$EXTRACTED" ]; then
    echo "payload_cache_secure: extraction de secure_cache_dir depuis src/payload_extract.c a echoue — signature introuvable (fonction absente ou marqueur casse ?)"
    rm -f "$EXTRACTED"
    exit 2
fi

FULL="$ROOT/_full_test.c"
cat "$ROOT/test_main.c" "$EXTRACTED" > "$FULL"

BIN="$ROOT/payload_cache_secure_test"
gcc -O0 -Wall -o "$BIN" "$FULL" 2> "$ROOT/_compile.log"
if [ $? -ne 0 ]; then
    echo "payload_cache_secure: echec compilation du harness"
    cat "$ROOT/_compile.log"
    rm -f "$EXTRACTED" "$FULL" "$ROOT/_compile.log"
    exit 2
fi
rm -f "$ROOT/_compile.log"

"$BIN"
rc=$?

rm -f "$EXTRACTED" "$FULL" "$BIN"
exit $rc
