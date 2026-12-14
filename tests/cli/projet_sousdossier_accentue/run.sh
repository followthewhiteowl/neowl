#!/usr/bin/env bash
# Harnais boite noire : garde de SCAN DES SOUS-DOSSIERS SOUS UN PARENT
# ACCENTUE (, vague 1 frontiere OS, symptome #1).
#
# Repro : un projet (`projet.owl` à sa racine) qui possede un sous-dossier
# au nom accentue (ex. "sousdossier_été") contenant un compagnon `.owl` qui
# declare un bloc DSL `CollectionDeProcédures` (seule forme qui PARTICIPE au
# projet et se fait compiler -- un compagnon PLAT, PROCEDURE nue sans bloc
# DSL, est un script prive jamais compile en mode projet, ). Le
# top-level de `projet.owl` appelle la procedure de la collection par nom nu
# (symbole unique, pas de collision). Aujourd'hui, sur Windows, le scan
# recursif des compagnons de projet passe par une API narrow
# (opendir/FindFirstFileA) qui ne sait pas lire un nom de sous-dossier
# contenant des octets UTF-8 multi-byte : le sous-dossier est tout simplement
# rate, son compagnon n'est jamais compile, et l'appel a la procedure echoue
# a la resolution ("fonction/procedure inconnue").
#
# Windows-only : fondation `owl_os` deja migree sur l'ouverture
# UTF-8 ailleurs ; ce point precis (project.c, scan compagnons) reste narrow.
# Sur Linux le scan est deja natif UTF-8 -- ce harnais y est VERT des
# aujourd'hui, meme sans le fix. Normal : il verrouille le comportement
# Windows, pas une regression cross-platform.
#
# Les fixtures sont creees A L'EXECUTION dans un dossier temp (mktemp -d) --
# jamais committees avec un nom accentue (portabilite git). Teardown
# systematique en fin de script.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si la procedure du sous-dossier accentue est resolue (vert
# attendu apres fix), 1 si rouge (bonne ou mauvaise raison -- distingue dans
# le message), 2 si owl.exe introuvable.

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

PROJ="$WORKDIR/projet_racine"
SOUS="$PROJ/sousdossier_été"
mkdir -p "$SOUS"

cat > "$PROJ/projet.owl" <<'EOF'
ProjSousDossierAccentue est un Projet
	PROPRIETES
		Langues = [langueFrançais]
	FIN

	Trace("résultat=" + CalculeDepuisSousDossier())
FIN
EOF

cat > "$SOUS/outil.owl" <<'EOF'
COL_Outil est une CollectionDeProcédures
	PROCEDURE CalculeDepuisSousDossier()
		RENVOYER "ok-sous-dossier"
	FIN
FIN
EOF

OUT="$(cd "$PROJ" && "$OWL" . 2>&1)"
RC=$?

if printf '%s' "$OUT" | grep -qF "résultat=ok-sous-dossier"; then
    echo "cli_projet_sousdossier_accentue: RESULT: GREEN (procedure du sous-dossier accentue resolue, rc=$RC)"
    exit 0
fi

if printf '%s' "$OUT" | grep -qF "fonction/procedure inconnue"; then
    echo "cli_projet_sousdossier_accentue: RESULT: RED (bonne raison -- scan narrow rate le sous-dossier accentue, la procedure du compagnon n'est jamais compilee, rc=$RC)"
    echo "--- sortie owl ---"
    printf '%s\n' "$OUT" | sed 's/^/  /'
    exit 1
fi

echo "cli_projet_sousdossier_accentue: RESULT: RED (MAUVAISE raison -- sortie inattendue, rc=$RC)"
echo "--- sortie owl ---"
printf '%s\n' "$OUT" | sed 's/^/  /'
exit 1
