#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
# Garde a cliquet ( + ) : interdit la REINTRODUCTION d'un appel
# systeme NARROW (code page ANSI) dans un module de PRODUCTION deja migre sur la
# couche-frontiere owl_os.
#
# Pourquoi : OWL manipule chemins et chaines en UTF-8. Sur Windows, un chemin ou
# une donnee UTF-8 passe a fopen / opendir / Reg...A / GetModuleFileNameA /
# _fullpath / _getcwd / getenv narrow est relu via la code page ANSI : dossier
# accentue introuvable, valeur de registre « cafe » ressortie en mojibake. Le
# defaut est SILENCIEUX (invisible sur un chemin ASCII, et la suite tourne sur de
# l'ASCII) -- seul un controle du SOURCE l'attrape avant qu'il ne reparte en prod.
#
# Modele a cliquet : la garde scanne TOUT src/*.c|cpp de production. Les modules
# encore narrow (la dette) sont listes dans ALLOWLIST et ignores ; migrer un
# module = router ses appels par owl_os PUIS retirer son nom d'ici (le cliquet ne
# recule jamais). Le module owl_os lui-meme (frontiere legitime vers les API
# larges …W) n'est jamais scanne. Une branche POSIX #else (narrow = deja UTF-8)
# ou un wrapper bas niveau s'annote en fin de ligne par /* narrow-ok */.

set -u

# Tokens narrow bannis sous forme d'APPEL (`token(`). Les tokens d'identifiant
# sont ancres (\b, ou prefixe _) pour ne JAMAIS confondre les wrappers owl_*
# (owl_fopen, owl_getcwd, owl_getenv...) avec les primitives brutes.
PAT='\bfopen[[:space:]]*\(|Reg[A-Za-z0-9_]+A[[:space:]]*\(|\bGetModuleFileNameA\b|\bGetFileAttributesA\b|\bopendir[[:space:]]*\(|\b_fullpath[[:space:]]*\(|\b_getcwd[[:space:]]*\(|\bgetenv[[:space:]]*\(|\bremove[[:space:]]*\(|\brename[[:space:]]*\(|\b_mkdir[[:space:]]*\(|\bShellExecuteA\b'

# ── Exclusions restantes : chacune JUSTIFIEE (plus de simple dette de vague) ──
# A ce stade la migration owl_os est faite partout ou elle a du sens. Les entrees
# ci-dessous ne sont PAS de la dette mecanique a resorber : chacune porte une
# raison documentee ci-dessous. NE PAS ajouter stdlib_file.c, stdlib_registry.c ni
# stdlib_xls.c : ce sont les couches de reference, conformes.
#
#   payload_extract.c    — self-extracteur : s'execute AVANT tout setup UTF-8, en
#                          CP_ACP intentionnel (GetModuleFileNameA/fopen/opendir/
#                          getenv narrow voulus). Ne jamais router par owl_os.
#   registry_self_test.c — self-test interne : ne parcourt que l'arbre source
#                          (tests/, src/) en chemins ASCII. Aucun chemin
#                          utilisateur ne transite ici — migration sans benefice,
#                          risque sur un outil de verification. Keep assume.
#   pdf_postprocess.cpp  — Qt : QString::fromUtf8 convertit deja en UTF-16 avant
#   pdf_qt.cpp             tout appel systeme ; router par owl_os serait redondant.
#   ui_qt.cpp
ALLOWLIST="
payload_extract.c
registry_self_test.c
pdf_postprocess.cpp
pdf_qt.cpp
ui_qt.cpp
"

# Permet au harnais de test (scripts/tests/lint_narrow_io_selftest.sh) de scanner
# un fichier fixture au lieu de l'arbre de production reel.
TARGETS=${OWL_LINT_NARROW_FILES:-}
if [ -z "$TARGETS" ]; then
    TARGETS="src/*.c src/*.cpp"
fi

rc=0
for f in $TARGETS; do
    [ -f "$f" ] || continue
    base=$(basename "$f")
    [ "$base" = "owl_os.c" ] && continue
    case "$ALLOWLIST" in
        *"
$base
"*) continue ;;
    esac
    while IFS= read -r hit; do
        [ -z "$hit" ] && continue
        # hit = "fichier:ligne:contenu"
        content="${hit#*:}"; content="${content#*:}"
        # Ignore les lignes de commentaire (debut `*`, `//`, `/*`).
        trimmed="${content#"${content%%[![:space:]]*}"}"
        case "$trimmed" in
            '*'*|'/'*) continue ;;
        esac
        # Ignore les lignes explicitement annotees pass-through POSIX.
        case "$content" in
            *'/* narrow-ok */'*) continue ;;
        esac
        echo "$hit"
        rc=1
    done < <(grep -nHE "$PAT" "$f" 2>/dev/null)
done

if [ "$rc" -ne 0 ]; then
    echo "" >&2
    echo "LINT NARROW I/O : appel systeme narrow non route par owl_os (cf. ci-dessus)." >&2
    echo "Passe par les wrappers owl_os (owl_fopen / owl_opendir / owl_getenv /" >&2
    echo "owl_module_path / owl_fullpath, et Reg...W via owl_utf8_to_wide pour le" >&2
    echo "registre), annote /* narrow-ok */ une branche POSIX legitime, ou -- si le" >&2
    echo "module n'est pas encore migre -- ajoute-le a l'ALLOWLIST de dette (ADR_0283)." >&2
fi
exit $rc
