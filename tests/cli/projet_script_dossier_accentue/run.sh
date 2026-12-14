#!/usr/bin/env bash
# Harnais boite noire : LANCEMENT D'UN SCRIPT DEPUIS UN DOSSIER ACCENTUE
# CONTENANT projet.owl (, vague 1 frontiere OS, symptome #2).
#
# Repro : un dossier au nom accentue (ex. "dossier_café") contient a la fois
# un `projet.owl` (marqueur de frontiere) et un `script.owl`. Lancer
# `owl script.owl` depuis ce dossier doit executer le script normalement.
# Aujourd'hui, sur Windows, la resolution de frontiere (recherche du
# marqueur de projet + normalisation du chemin via `_fullpath` narrow)
# echoue des qu'un segment du chemin courant est accentue : le nom est
# tronque/mal decode ('?' en lieu et place des octets UTF-8), l'ouverture du
# dossier echoue et le process sort en erreur (code 65) avant meme de
# compiler le script.
#
# Windows-only : meme nature que #1 (project.c encore narrow sur ce point
# precis). Sur Linux la resolution est deja UTF-8 native -- ce harnais y est
# VERT des aujourd'hui, meme sans le fix. Normal : il verrouille le
# comportement Windows.
#
# Les fixtures sont creees A L'EXECUTION dans un dossier temp (mktemp -d) --
# jamais committees avec un nom accentue (portabilite git). Teardown
# systematique en fin de script.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si le script s'execute normalement (vert attendu apres fix),
# 1 si rouge (bonne ou mauvaise raison -- distingue dans le message), 2 si
# owl.exe introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

WORKDIR="$(mktemp -d)"
cleanup() { rm -rf "$WORKDIR" 2>/dev/null; }
trap cleanup EXIT

PROJ="$WORKDIR/dossier_café"
mkdir -p "$PROJ"

cat > "$PROJ/projet.owl" <<'EOF'
ProjScriptAccentue est un Projet
	PROPRIETES
		Langues = [langueFrançais]
	FIN
FIN
EOF

cat > "$PROJ/script.owl" <<'EOF'
Trace("bonjour-depuis-script-accentue")
EOF

OUT="$(cd "$PROJ" && "$OWL" script.owl 2>&1)"
RC=$?

if printf '%s' "$OUT" | grep -qF "bonjour-depuis-script-accentue"; then
    echo "cli_projet_script_dossier_accentue: RESULT: GREEN (script execute depuis le dossier accentue, rc=$RC)"
    exit 0
fi

if printf '%s' "$OUT" | grep -qF "cannot open directory" && [ "$RC" = "65" ]; then
    echo "cli_projet_script_dossier_accentue: RESULT: RED (bonne raison -- resolution de frontiere narrow echoue sur le dossier accentue (chemin tronque/mal decode), rc=$RC)"
    echo "--- sortie owl ---"
    printf '%s\n' "$OUT" | sed 's/^/  /'
    exit 1
fi

echo "cli_projet_script_dossier_accentue: RESULT: RED (MAUVAISE raison -- sortie inattendue, rc=$RC)"
echo "--- sortie owl ---"
printf '%s\n' "$OUT" | sed 's/^/  /'
exit 1
