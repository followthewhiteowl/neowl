#!/usr/bin/env bash
# Harnais boîte noire : le message d'erreur de résolution de frontière doit
# refléter la commande réellement appelée.
#
# `serve_resout_frontiere` est partagée entre `owl serve` et `owl dev`. Lancée
# dans un dossier sans `projet.owl` et sans argument, elle émet un message
# d'erreur « owl <cmd> : aucun projet.owl dans '.' — … ». Avant le fix, le
# préfixe était codé « owl serve » en dur, donc `owl dev` affichait un message
# mensonger « owl serve : … ».
#
# Ces deux invocations échouent vite (code 2, pas de serveur maintenu vivant) :
# on capture stderr et on vérifie le préfixe.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si chaque commande préfixe son propre nom, 1 si rouge,
# 2 si owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

# Dossier neuf garanti sans projet.owl (ni dans ses ancêtres de temp) : la
# résolution de frontière échoue sur « aucun projet.owl ».
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

OUT_DEV="$(cd "$TMP" && "$OWL" dev 2>&1)"
OUT_SERVE="$(cd "$TMP" && "$OWL" serve 2>&1)"

echo "--- sortie 'owl dev' ---";   echo "$OUT_DEV"
echo "--- sortie 'owl serve' ---"; echo "$OUT_SERVE"

RC=0

# `owl dev` doit préfixer « owl dev : » et JAMAIS « owl serve : ».
if echo "$OUT_DEV" | grep -q "owl dev :"; then
    echo "OK: 'owl dev' préfixe bien 'owl dev :'"
else
    echo "RED: 'owl dev' ne préfixe pas 'owl dev :'"
    RC=1
fi
if echo "$OUT_DEV" | grep -q "owl serve :"; then
    echo "RED: 'owl dev' affiche à tort le préfixe 'owl serve :'"
    RC=1
fi

# Non-régression : `owl serve` doit toujours préfixer « owl serve : ».
if echo "$OUT_SERVE" | grep -q "owl serve :"; then
    echo "OK: 'owl serve' préfixe bien 'owl serve :'"
else
    echo "RED: 'owl serve' ne préfixe plus 'owl serve :'"
    RC=1
fi

echo "cli_dev_prefixe_message: RESULT: $([ "$RC" = "0" ] && echo GREEN || echo RED)"
exit $RC
