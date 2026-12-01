#!/usr/bin/env bash
#  : revele la saturation muette de MAX_ABSTRACT_CLASSES
# (src/compiler.c g_class_abstract[], piloté par owl_limits.def) sur le chemin
# `owl --check <fichier> --project <dir>` (celui qu'utilise le LSP au save,
#  / ) : les classes compagnes y sont prescannees mais jamais
# full-compilees, et le prescan ne fait aucun suivi des classes abstraites
# (aucun champ dedie dans src/prescan.h). L'hydratation POO cross-fichier
# (compiler_hydrate_constructor_arity_from_symbols / compiler_hydrate_field_vis
# / compiler_hydrate_method_vis) ne repeuple donc jamais g_class_abstract[]
# pour les voisins : le garde de capacite qui nomme normalement
# MAX_ABSTRACT_CLASSES (src/compiler.c, error_capacity_exceeded) n'est tout
# simplement jamais sollicite pour ces fichiers-la.
#
# Temoin : un projet avec N classes abstraites triviales (aucun heritage --
# la table d'heritage ne doit pas interferer, cf. gen_MAX_ABSTRACT_CLASSES de
# tests/limits/run.sh, deja construit sur ce meme principe de non-confusion).
# En compilation complete (`owl --check` SANS --project en mode dossier, ou
# `owl test`), chaque classe est reellement compilee et nomme correctement
# MAX_ABSTRACT_CLASSES des que le vrai compteur sature -- ce chemin est DEJA
# sain aujourd'hui. En `--check <fichier> --project <dir>`, rien ne sature
# jamais : errors:[] vide quel que soit N.
#
# Les deux cas sont generes a la volee (aucun fichier de 128+ classes commite)
# et bornes dynamiquement sur la valeur publiee par `owl list limits --json`
# (MAX_ABSTRACT_CLASSES).
#
# Usage :
#   bash tests/limits/prescan_abstract_classes_truncation.sh
#   OWL_BIN=./build/owl.exe bash tests/limits/prescan_abstract_classes_truncation.sh

set -u

OWL="${OWL_BIN:-./build/owl.exe}"
WORK="${OWL_LIMITS_WORK:-build/.prescan_abstract_probe_$$}"
mkdir -p "$WORK"
trap 'rm -rf "$WORK"' EXIT

seqn() { local n=$1 i=1; while [ "$i" -le "$n" ]; do echo "$i"; i=$((i + 1)); done; }

limit_value() { # <name> -> valeur annoncee par le binaire
  "$OWL" list limits --json 2>/dev/null \
    | tr -d ' ' | grep -A1 "\"name\":\"$1\"" | grep '"value"' \
    | sed 's/.*"value"://;s/,.*//'
}

# gen_project <N classes abstraites> <dossier de sortie>
gen_project() {
  local N=$1 d=$2 k
  mkdir -p "$d"
  cat > "$d/projet.owl" <<'EOF'
projet est un Projet
	PROPRIETES
		Langues = "fr"
	FIN
FIN
EOF
  for k in $(seqn "$N"); do
    { echo "cAbs$k est une Classe, abstraite"; echo "PUBLIC"
      echo "	nA$k est un entier"; echo "FIN"; } > "$d/cAbs$k.owl"
  done
  printf 'Trace("cible")\n' > "$d/main.owl"
}

V=$(limit_value MAX_ABSTRACT_CLASSES)
if [ -z "$V" ]; then
  echo "ECHEC: MAX_ABSTRACT_CLASSES absent de 'owl list limits --json'"
  exit 1
fi

n_fail=0
echo "Sonde anti-saturation-muette classes abstraites via --check --project (fix/2557)"

# --- Cas sous le plafond : controle, --check --project doit compiler propre.
d="$WORK/under"; gen_project $((V - 1)) "$d"
out=$("$OWL" --check "$d/main.owl" --project "$d" 2>&1)
if echo "$out" | grep -q '"errors":\[\]'; then
  echo "  OK --check --project ($((V - 1)) classes abstraites, sous le plafond $V) : compile propre"
else
  echo "  ECHEC --check --project (sous plafond, $((V - 1)) classes) : refuse a tort"
  echo "        $out"
  n_fail=$((n_fail + 1))
fi

# --- Cas au-dela du plafond : LE temoin.
d="$WORK/over"; gen_project $((V + 1)) "$d"
out=$("$OWL" --check "$d/main.owl" --project "$d" 2>&1)
if echo "$out" | grep -q '"errors":\[\]'; then
  echo "  ECHEC --check --project ($((V + 1)) classes abstraites, au-dela du plafond $V) :"
  echo "        SATURATION MUETTE -- le prescan ne suit pas les classes"
  echo "        abstraites des voisins ; l'hydratation POO ne declenche donc"
  echo "        jamais le garde MAX_ABSTRACT_CLASSES pour ce chemin."
  echo "        sortie : $out"
  n_fail=$((n_fail + 1))
elif echo "$out" | grep -F -q "Capacité dépassée"; then
  echo "  OK --check --project ($((V + 1)) classes, au-dela du plafond) : erreur nette emise"
else
  echo "  ATTENTION --check --project (au-dela du plafond) refuse pour une autre"
  echo "             raison -- verifier qu'elle NOMME une limite de capacite"
  echo "             explicite : $out"
fi

# --- Compilation complete (sans --project) : doit refuser DANS LES DEUX CAS --
# borne le symptome au chemin --check --project mono-fichier.
full_out=$("$OWL" --check "$d/main.owl" 2>&1)
if echo "$full_out" | grep -F -q "Capacité dépassée"; then
  echo "  OK compilation complete (sans --project, voisins full-compiles) refuse"
  echo "       aussi -- le symptome est borne au chemin --check --project"
else
  echo "  ATTENTION compilation complete (sans --project) : resultat inattendu"
  echo "$full_out"
fi

echo "  ---"
printf '  %d echec(s)\n' "$n_fail"
exit "$n_fail"
