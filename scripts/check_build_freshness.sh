#!/usr/bin/env bash
# Garde anti-binaire-stale.
#
# Juste apres le build, verifie que chaque binaire livrable est PLUS RECENT que
# ses PROPRES objets compiles (CMakeFiles/<cible>.dir/*.obj). Le relink produit
# toujours un binaire plus neuf que les .obj qu'il assemble ; un binaire plus
# VIEUX que ses objets = le relink n'a PAS eu lieu. Cause classique sur Windows :
# un owl.exe zombie (campagne de tests hung) tient un lock sur build/owl.exe ->
# lld-link echoue en "Permission denied", ninja laisse le binaire d'AVANT le
# fix. Les checks d'aval (fmt-stability, cli, ...) testent alors ce binaire
# perime et rendent des faux rouges que personne ne relie a la cause -- le piege
# qui a coute 3 jours.
#
# Pourquoi comparer aux OBJETS DE LA CIBLE et pas a toute la source : owl et
# owl-lsp compilent des objets distincts (owl.dir vs owl-lsp.dir). Un changement
# de source qui ne concerne qu'owl ne doit pas faire croire owl-lsp stale. Et
# pourquoi pas le dry-run ninja : ce projet regenere le build.ninja a chaque
# invocation (re-check globs + re-run CMake), donc `ninja -n` ne dit JAMAIS "no
# work to do" -> un garde fonde la-dessus serait un faux rouge permanent.
#
# On echoue BRUYAMMENT avec un message qui NOMME la cause et le remede.
# Fail-open : toute incertitude de mesure (objets introuvables, stat muet) ->
# on passe. Un faux positif desarmerait le garde (cf. philosophie du hook build).
# Garde Windows (owl.exe + lock lld-link) ; guarde sur Linux (binaires pre-copies
# dans la batterie, pas d'arbre CMakeFiles pertinent).

set -u

BUILDDIR="${OWL_BUILDDIR:-build}"
EXE=""
case "$(uname -s 2>/dev/null)" in MINGW*|MSYS*|CYGWIN*) EXE=".exe" ;; esac

rc=0
juge=0   # a-t-on reellement pu comparer quelque chose ?
for b in owl owl-lsp; do
  bin="$BUILDDIR/$b$EXE"
  objdir="$BUILDDIR/CMakeFiles/$b.dir"
  if [ ! -f "$bin" ]; then
    echo "  STALE : $bin absent (build incomplet)."
    rc=1
    continue
  fi
  [ ! -d "$objdir" ] && continue   # pas d'objets a comparer -> on ne juge pas ce binaire

  newest_obj=$(
    find "$objdir" -type f \( -name '*.obj' -o -name '*.o' \) -printf '%T@\n' 2>/dev/null \
      | sort -n | tail -1
  )
  newest_obj=${newest_obj%%.*}   # tronque la fraction de find -printf %T@
  [ -z "$newest_obj" ] && continue

  bmt=$(stat -c %Y "$bin" 2>/dev/null)
  [ -z "$bmt" ] && continue       # stat muet : on n'accuse pas sur une non-mesure

  juge=1
  if [ "$bmt" -lt "$newest_obj" ]; then
    echo "  STALE : $bin plus vieux que ses objets (.obj) -> relink non effectue."
    rc=1
  fi
done

if [ "$juge" -eq 0 ] && [ "$rc" -eq 0 ]; then
  echo "Fraicheur : rien de comparable (objets introuvables), garde passe (fail-open)."
  exit 0
fi

if [ "$rc" -ne 0 ]; then
  echo ""
  echo "Binaire stale : le relink n'a PAS eu lieu. Cause la plus probable : un"
  echo "owl.exe zombie tient build/owl.exe (lld-link 'Permission denied' avale)."
  echo "Remede : taskkill //F //IM owl.exe (ou ps/kill sous Linux), puis relancer"
  echo "le build. NE PAS interpreter les checks d'aval : ils mesurent un binaire"
  echo "d'AVANT le fix (c'est le piege des faux rouges multi-agents, fix_2607)."
  exit 1
fi

echo "Binaires frais (plus recents que leurs objets)."
exit 0
