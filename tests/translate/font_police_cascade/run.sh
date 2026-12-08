#!/usr/bin/env bash
# Harnais boite noire sur la cascade inline Police/Font de `owl translate`
# (support #455,  — reprise maison du correctif invite, approche
# validee correcte par le reviewer mais sans tests).
#
# Contrat verrouille ici :
#   A. FR->EN : receveur indexe/non resolu `..Police..<sousprop>` doit rendre
#      `..Font..<sousprop EN>` — LE TOP SEGMENT *ET* la sous-propriete.
#      Mesure avant impl : seul le top segment (Police->Font) est traduit,
#      la sous-propriete (Nom) reste verbatim -> `..Font..Nom` (rouge).
#   B. EN->FR : receveur indexe/non resolu `..Font..<sousprop EN>` doit rendre
#      `..Police..<sousprop FR>` — cas EXACT du support #455.
#   B'. Meme defaut sur un second receveur indexe (Calendrier..Police..Taille)
#      et une autre sous-propriete, pour confirmer que le trou n'est pas
#      specifique a xlsDocument/Cellule.
#   C. Homonyme-safety (garde anti-regression, VERT aujourd'hui ET apres le
#      fix) : un champ UTILISATEUR nomme Police dans une Structure (type
#      cStylePerso, PAS le type compose Police/Font du framework), atteint
#      via un receveur indexe (tableau de structures), doit voir SES
#      sous-champs (Taille, Nom) et son propre nom rester VERBATIM. L'acces
#      utilise `.` (membre de structure), jamais `..` (reserve aux proprietes
#      de type compose, invariant 6) : ce test verrouille que le futur
#      correctif Police/Font ne deborde pas du chemin `..`.
#
# Hors-scope assume (decision coordinator ) : le mecanisme RACINE de
# perte de type apres tout receveur indexe non resolu (`..Cadre..`,
# `..Bordure..`) n'est PAS corrige ici — seul le couple Police/Font l'est.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si toutes les assertions passent, 1 sinon.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"
OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"

if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

WORK="$(mktemp -d 2>/dev/null || mktemp -d -t owl_tr_font)"
trap 'rm -rf "$WORK"' EXIT

PASS=0
FAIL=0

ok()  { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
ko()  { FAIL=$((FAIL + 1)); printf '  FAIL %s\n' "$1"; }

# translate_to <lang> <src> <dossier_sortie> — sortie isolee dans son dossier.
translate_to() {
    local lang="$1" src="$2" out="$WORK/$3"
    mkdir -p "$out"
    "$OWL" translate --to "$lang" "$src" > "$out/a.owl" 2>"$out/err.txt"
    printf '%s' "$out/a.owl"
}

# compiles <fichier> — vrai si --check rend rc 0.
compiles() { "$OWL" --check "$1" >/dev/null 2>&1; }

# contains <fichier> <needle> — vrai si le needle est present (grep -F).
contains() { grep -qF -- "$2" "$1" 2>/dev/null; }

# absent <fichier> <needle> — vrai si le needle est absent (grep -F).
absent() { ! grep -qF -- "$2" "$1" 2>/dev/null; }

# ================================================================
# A. Cascade ..Police..Nom -> ..Font..Name (FR->EN, receveur indexe xlsDocument)
# ================================================================
echo "== A. Cascade ..Police..Nom -> ..Font..Name (FR->EN, xlsDocument)"

mkdir -p "$WORK/a_fr"
cat > "$WORK/a_fr/a.owl" <<'EOF'
doc est un xlsDocument
doc..Cellule[1, 1]..Police..Nom = "Arial"
EOF
out="$(translate_to en "$WORK/a_fr/a.owl" "a_fr_en")"
if contains "$out" "..Font..Name" && absent "$out" "..Police..Nom" && absent "$out" "..Font..Nom"; then
    ok "A/..Police..Nom -> ..Font..Name (FR->EN)"
else
    ko "A/..Police..Nom -> ..Font..Name (FR->EN) — sortie : $(cat "$out" 2>/dev/null | tr '\n' '|')"
fi
if compiles "$out"; then ok "A/sortie EN compile"; else ko "A/sortie EN compile — rc != 0"; fi

# ================================================================
# B. Cascade ..Font..Name -> ..Police..Nom (EN->FR), cas EXACT support #455
# ================================================================
echo "== B. Cascade ..Font..Name -> ..Police..Nom (EN->FR, support #455)"

mkdir -p "$WORK/b_en"
cat > "$WORK/b_en/a.owl" <<'EOF'
doc is a xlsDocument
doc..Cell[1, 1]..Font..Name = "Arial"
EOF
out="$(translate_to fr "$WORK/b_en/a.owl" "b_en_fr")"
if contains "$out" "..Police..Nom" && absent "$out" "..Font..Name" && absent "$out" "..Police..Name"; then
    ok "B/..Font..Name -> ..Police..Nom (EN->FR, support #455)"
else
    ko "B/..Font..Name -> ..Police..Nom (EN->FR) — sortie : $(cat "$out" 2>/dev/null | tr '\n' '|')"
fi
if compiles "$out"; then ok "B/sortie FR compile"; else ko "B/sortie FR compile — rc != 0"; fi

# ================================================================
# B'. Meme defaut, second receveur indexe + autre sous-propriete
#     (Champ Calendrier CAL[date]..Police..Taille)
# ================================================================
echo "== B'. Cascade ..Police..Taille -> ..Font..Size (FR->EN, Calendrier)"

mkdir -p "$WORK/bp_fr"
cat > "$WORK/bp_fr/FEN_CalendrierCascade.owl" <<'EOF'
FEN_CalendrierCascade est une Fenêtre
	PROPRIETES
		Titre       = "Calendrier"
		Disposition = dispLibre
		Largeur     = 400
		Hauteur     = 400
	FIN

	CAL est un Champ Calendrier
		PROPRIETES
			X       = 10
			Y       = 10
			Largeur = 360
			Hauteur = 360
		FIN
	FIN
FIN
EOF
cat > "$WORK/bp_fr/a.owl" <<'EOF'
TestModeHeadless(Vrai)
Ouvre(FEN_CalendrierCascade)
dJour est une date = ChaîneVersDate("20260801")
CAL[dJour]..Police..Taille = 14
Ferme(FEN_CalendrierCascade)
EOF
"$OWL" translate --to en "$WORK/bp_fr/a.owl" > "$WORK/bp_fr/a_en.owl" 2>"$WORK/bp_fr/err.txt"
if contains "$WORK/bp_fr/a_en.owl" "..Font..Size" \
   && absent "$WORK/bp_fr/a_en.owl" "..Police..Taille" \
   && absent "$WORK/bp_fr/a_en.owl" "..Font..Taille"; then
    ok "B'/..Police..Taille -> ..Font..Size (FR->EN, Calendrier)"
else
    ko "B'/..Police..Taille -> ..Font..Size (FR->EN, Calendrier) — sortie : $(cat "$WORK/bp_fr/a_en.owl" 2>/dev/null | tr '\n' '|')"
fi
mkdir -p "$WORK/bp_fr_en_ctx"
cp "$WORK/bp_fr/a_en.owl" "$WORK/bp_fr_en_ctx/a.owl"
cp "$WORK/bp_fr/FEN_CalendrierCascade.owl" "$WORK/bp_fr_en_ctx/FEN_CalendrierCascade.owl"
if compiles "$WORK/bp_fr_en_ctx/a.owl"; then ok "B'/sortie EN + companion compile"
else ko "B'/sortie EN + companion compile — rc != 0"; fi

# ================================================================
# C. Homonyme-safety : champ utilisateur "Police" (PAS le type compose)
#    reste verbatim via un receveur indexe, acces par `.` (membre de
#    structure), jamais `..` (invariant 6). Garde anti-regression : doit
#    rester VERT avant ET apres le fix cible Police/Font.
# ================================================================
echo "== C. Homonyme-safety : champ utilisateur Police (structure) verbatim"

mkdir -p "$WORK/c_fr"
cat > "$WORK/c_fr/a.owl" <<'EOF'
cStylePerso est une Structure
	Taille est un entier
	Nom est une chaîne
FIN

cFicheUtilisateur est une Structure
	Police est un cStylePerso
FIN

fiches est un tableau de cFicheUtilisateur
fiches[1].Police.Taille = 10
fiches[1].Police.Nom    = "Perso"
EOF
out="$(translate_to en "$WORK/c_fr/a.owl" "c_fr_en")"
if contains "$out" "fiches[1].Police.Taille" && contains "$out" "fiches[1].Police.Nom" \
   && absent "$out" "Font" && absent "$out" ".Size" && absent "$out" ".Name"; then
    ok "C/champ utilisateur Police (structure) reste verbatim (FR->EN)"
else
    ko "C/champ utilisateur Police (structure) reste verbatim (FR->EN) — sortie : $(cat "$out" 2>/dev/null | tr '\n' '|')"
fi
if compiles "$out"; then ok "C/sortie EN compile"; else ko "C/sortie EN compile — rc != 0"; fi

echo
echo "translate_font_police_cascade: $PASS ok, $FAIL FAIL"
[ "$FAIL" -eq 0 ] || exit 1
exit 0
