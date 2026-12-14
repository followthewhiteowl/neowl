#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
# Self-test de la garde a cliquet scripts/lint_narrow_io.sh.
#
# Trois proprietes verifiees :
#   1. ZERO FAUX POSITIF : la garde est VERTE sur l'arbre de production reel
#      (sinon elle casserait la batterie des maintenant -- le cliquet doit
#      n'attraper que les NOUVELLES violations).
#   2. DETECTION : un fichier narrow (fopen/getenv/Reg...A/_getcwd...) hors
#      allowlist fait ROUGIR la garde.
#   3. ANNOTATION & WRAPPERS : un fichier n'utilisant que les wrappers owl_* ou
#      des lignes annotees /* narrow-ok */ reste VERT (pas de confusion
#      owl_getcwd vs _getcwd).

set -u
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
LINT="$REPO/scripts/lint_narrow_io.sh"
fails=0

note() { printf '  %s\n' "$1"; }

# --- 1. Arbre de production reel : doit etre vert ---------------------------
if bash "$LINT" >/dev/null 2>&1; then
    note "OK   arbre de production vert (zero faux positif)"
else
    note "FAIL la garde rougit sur l'arbre de production reel"
    fails=$((fails + 1))
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# --- 2. Fichier narrow : doit rougir ---------------------------------------
cat > "$tmp/viol.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
void bad(void) {
    FILE* f = fopen("x.txt", "rb");
    const char* t = getenv("TEMP");
    (void)f; (void)t;
}
EOF
if OWL_LINT_NARROW_FILES="$tmp/viol.c" bash "$LINT" >/dev/null 2>&1; then
    note "FAIL violation narrow NON detectee (fopen/getenv)"
    fails=$((fails + 1))
else
    note "OK   violation narrow detectee"
fi

# --- 2bis. Registre narrow (Reg...A) : doit rougir -------------------------
cat > "$tmp/viol_reg.c" <<'EOF'
void bad(void) {
    RegOpenKeyExA(0, "k", 0, 0, 0);
}
EOF
if OWL_LINT_NARROW_FILES="$tmp/viol_reg.c" bash "$LINT" >/dev/null 2>&1; then
    note "FAIL violation registre narrow NON detectee (Reg...A)"
    fails=$((fails + 1))
else
    note "OK   violation registre narrow detectee"
fi

# --- 3. Wrappers owl_* + narrow-ok : doit rester vert -----------------------
cat > "$tmp/clean.c" <<'EOF'
#include "owl_os.h"
void good(void) {
    char buf[64];
    owl_getcwd(buf, sizeof(buf));
    const char* t = owl_getenv("TEMP");
    FILE* f = fopen("x", "rb"); /* narrow-ok */
    (void)t; (void)f;
}
EOF
if OWL_LINT_NARROW_FILES="$tmp/clean.c" bash "$LINT" >/dev/null 2>&1; then
    note "OK   wrappers owl_* + /* narrow-ok */ acceptes"
else
    note "FAIL faux positif sur owl_getcwd/owl_getenv ou ligne narrow-ok"
    fails=$((fails + 1))
fi

if [ "$fails" -ne 0 ]; then
    echo "lint_narrow_io_selftest : $fails echec(s)." >&2
    exit 1
fi
echo "lint_narrow_io_selftest : OK"
exit 0
