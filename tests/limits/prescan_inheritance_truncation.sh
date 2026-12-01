#!/usr/bin/env bash
#  : revele la troncature silencieuse de la table de prescan
# inheritances[128] (src/prescan.h), projet-globale (le compteur vit sur la
# SymbolTable partagee entre tous les fichiers du projet, pas par classe) et
# remplie par le garde "t->inheritanceCount < 128" en dur (src/prescan.c:1345)
# — exactement le chemin `owl --check <fichier> --project <dir>` (celui
# qu'utilise le LSP au save,  / ), ou les classes compagnes ne
# sont PAS full-compilees : seule la table de prescan hydrate le contexte POO
# cross-fichier (compiler_hydrate_constructor_arity_from_symbols).
#
# Temoin : un projet avec N classes cS1..cSN heritant toutes de cBase. En
# compilation complete (`owl --check` SANS --project, en mode dossier, ou
# `owl test`), chaque classe est reellement compilee et la relation d'heritage
# passe par class_super_register() (src/compiler.c) qui nomme correctement
# MAX_CLASS_SUPER des que son propre compteur sature -- ce chemin est DEJA
# sain aujourd'hui. Mais en `--check <fichier> --project <dir>`, les classes
# compagnes ne sont QUE prescannees : au-dela de la limite, prescan abandonne
# silencieusement les relations en trop (aucun message), et l'hydratation ne
# voit donc jamais assez d'entrees pour declencher sa propre garde de
# capacite. Resultat : errors:[] vide, alors que le projet depasse reellement
# la limite publiee.
#
# Les deux cas sont generes a la volee (aucun fichier de 128+ classes commite)
# et bornes dynamiquement sur la valeur publiee par `owl list limits --json`
# (MAX_CLASS_SUPER aujourd'hui) : si l'implementation deplace la troncature
# prescan derriere une AUTRE limite nommee (table dediee par-type plutot que
# projet-globale, cf. decision du ticket), ce script n'a plus la bonne borne --
# a ajuster alors sur le nom de limite qui pilote reellement inheritances[].
#
# Usage :
#   bash tests/limits/prescan_inheritance_truncation.sh
#   OWL_BIN=./build/owl.exe bash tests/limits/prescan_inheritance_truncation.sh

set -u

OWL="${OWL_BIN:-./build/owl.exe}"
WORK="${OWL_LIMITS_WORK:-build/.prescan_inheritance_probe_$$}"
mkdir -p "$WORK"
trap 'rm -rf "$WORK"' EXIT

seqn() { local n=$1 i=1; while [ "$i" -le "$n" ]; do echo "$i"; i=$((i + 1)); done; }

limit_value() { # <name> -> valeur annoncee par le binaire
  "$OWL" list limits --json 2>/dev/null \
    | tr -d ' ' | grep -A1 "\"name\":\"$1\"" | grep '"value"' \
    | sed 's/.*"value"://;s/,.*//'
}

# gen_project <N classes Herite de cBase> <dossier de sortie>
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
  printf 'cBase est une Classe\nPUBLIC\n\tnA est un entier\nFIN\n' > "$d/cBase.owl"
  for k in $(seqn "$N"); do
    { echo "cS$k est une Classe"; echo "	hérite de cBase"; echo "PUBLIC"
      echo "	nB$k est un entier"; echo "FIN"; } > "$d/cS$k.owl"
  done
  printf 'Trace("cible")\n' > "$d/main.owl"
}

V=$(limit_value MAX_CLASS_SUPER)
if [ -z "$V" ]; then
  echo "ECHEC: MAX_CLASS_SUPER absent de 'owl list limits --json'"
  exit 1
fi

n_fail=0
echo "Sonde anti-troncature prescan inheritances[] via --check --project (fix/2557)"

# --- Cas sous le plafond : controle, --check --project doit compiler propre.
d="$WORK/under"; gen_project $((V - 1)) "$d"
out=$("$OWL" --check "$d/main.owl" --project "$d" 2>&1)
if echo "$out" | grep -q '"errors":\[\]'; then
  echo "  OK --check --project ($((V - 1)) relations, sous le plafond $V) : compile propre"
else
  echo "  ECHEC --check --project (sous plafond, $((V - 1)) relations) : refuse a tort"
  echo "        $out"
  n_fail=$((n_fail + 1))
fi

# --- Cas au-dela du plafond : LE temoin. --check --project doit nommer une
# erreur de capacite nette, jamais un errors:[] vide.
d="$WORK/over"; gen_project $((V + 1)) "$d"
out=$("$OWL" --check "$d/main.owl" --project "$d" 2>&1)
if echo "$out" | grep -q '"errors":\[\]'; then
  echo "  ECHEC --check --project ($((V + 1)) relations, au-dela du plafond $V) :"
  echo "        TRONCATURE SILENCIEUSE -- prescan.c abandonne les relations"
  echo "        d'heritage au-dela de l'index $V sans jamais le signaler :"
  echo "        le projet depasse reellement la limite mais errors:[] est vide."
  echo "        sortie : $out"
  n_fail=$((n_fail + 1))
elif echo "$out" | grep -F -q "Capacité dépassée"; then
  echo "  OK --check --project ($((V + 1)) relations, au-dela du plafond) : erreur nette emise"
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
