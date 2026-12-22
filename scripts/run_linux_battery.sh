#!/usr/bin/env bash
# =============================================================================
# Boucle de batterie Linux rapide, orchestree depuis Windows via WSL2 (cf.
# `make all-linux`). But : faire tourner `run_all_checks.sh` hors de la taxe
# process-scan de l'EDN Windows (8+ s par lancement owl) -> ~50 s au lieu de 1h40.
#
# Montage, dicte par deux mesures (cf. tickets batterie Linux) :
#   - Lancer un binaire sous WSL2 = ~1 ms (vs 8 s Windows) : le gain principal.
#   - MAIS le FS monte /mnt/c (plan9) est lent sur les petits fichiers. On fait
#     donc tourner la batterie depuis un CLONE GIT NATIF ext4 (sous $HOME),
#     resynchronise par `git fetch`/`reset` (lit les packs = quelques gros
#     fichiers, rapide) plutot que par rsync de l'arbre (des milliers de petits
#     fichiers sur plan9 = catastrophique, et un rsync naif aspire aussi les
#     copies vendor nichees dans .claude/worktrees/). deps/vendor symlinkees.
#
# Le clone ne contient QUE les fichiers suivis -> teste l'etat COMMITTE du repo.
# Boucle de dev : commit, puis `make all-linux`.
#
# Le build dev owl reste sur le mount (comme `make release-linux`), incremental,
# reutilise _local/. flock serialise les runs (build + work partages).
#
# Surcharge : OWL_LINUX_WORKDIR, OWL_LINUX_NO_BUILD=1 (reutiliser binaires).
# =============================================================================
set -u

MOUNT_ROOT="$(cd "$(dirname "$(realpath "$0")")/.." && pwd)"
TRIPLE="x86_64-linux-musl"
DEV_BIN_DIR="$MOUNT_ROOT/_local/build/dev_$TRIPLE"
WORK="${OWL_LINUX_WORKDIR:-$HOME/.cache/owl-linux-battery}"
REPO="$WORK/repo"

case "$WORK" in "$HOME"/*) : ;; *) echo "FATAL: OWL_LINUX_WORKDIR doit etre sous \$HOME (recu: $WORK)"; exit 2 ;; esac
mkdir -p "$WORK"

# CMake pinne (vendor/cmake via setup_cmake.sh, cf ) : le build musl
# (build_owl_musl.sh) ET la batterie (run_all_checks.sh) doivent utiliser le
# meme CMake que celui qui connait le clang 21 de zig. L'apt WSL2 (3.28.3) ne
# le connait pas -> configure froide cassee. On resout une fois ici et on
# exporte : le build (ligne build_owl_musl) et les checks (ligne --skip) heritent.
export OWL_CMAKE="${OWL_CMAKE:-$(bash "$MOUNT_ROOT/scripts/setup_cmake.sh" --print-bin)}"
[ -x "$OWL_CMAKE" ] || { echo "FATAL: cmake pinne introuvable ($OWL_CMAKE)"; exit 2; }

# --- Verrou : serialise les runs (build dir + work partages) ------------------
exec 9>"$WORK/.lock"
if ! flock -n 9; then
    echo "FATAL: une batterie Linux tourne deja (lock $WORK/.lock)."
    echo "       Attendre sa fin, ou OWL_LINUX_WORKDIR=<autre> pour un run isole."
    exit 3
fi

echo "== batterie Linux =="
echo "  mount : $MOUNT_ROOT"
echo "  repo  : $REPO"

# --- 1. Build dev owl sur le mount (reutilise _local/, incremental) -----------
if [ "${OWL_LINUX_NO_BUILD:-0}" != "1" ]; then
    echo "-- build dev owl (musl, sur le mount)..."
    ( cd "$MOUNT_ROOT" && OWL_MUSL_DEV=1 bash scripts/build_owl_musl.sh ) \
        || { echo "FATAL: build dev owl echoue"; exit 1; }
fi
for b in owl owl-lsp owl-dap owl-lsp-test owl-dap-test; do
    [ -x "$DEV_BIN_DIR/$b" ] || { echo "FATAL: binaire manquant $DEV_BIN_DIR/$b"; exit 1; }
done

# --- 2. Clone natif persistant, resync au HEAD committe du mount --------------
if [ ! -d "$REPO/.git" ]; then
    echo "-- clone natif initial (one-time)..."
    git clone -q "$MOUNT_ROOT/.git" "$REPO" || { echo "FATAL: clone echoue"; exit 1; }
fi
echo "-- resync au HEAD committe du mount..."
git -C "$REPO" fetch -q "$MOUNT_ROOT/.git" HEAD || { echo "FATAL: fetch echoue"; exit 1; }
git -C "$REPO" reset -q --hard FETCH_HEAD || { echo "FATAL: reset echoue"; exit 1; }

# deps/vendor symlinkees depuis le mount (pas de copie) ; wrappers zig executables
for d in _local vendor; do
    rm -rf "${REPO:?}/$d"
    [ -e "$MOUNT_ROOT/$d" ] && ln -s "$MOUNT_ROOT/$d" "$REPO/$d"
done
chmod +x "$REPO"/scripts/zig_wrappers/* 2>/dev/null || true

# --- 3. Binaires dev -> build/ natif -----------------------------------------
mkdir -p "$REPO/build"
for b in owl owl-lsp owl-dap owl-lsp-test owl-dap-test; do
    cp "$DEV_BIN_DIR/$b" "$REPO/build/$b" && chmod +x "$REPO/build/$b"
done
# smoketests vendorises (checks *-smoke) : copie si presents (build dev )
for b in llamacpp_smoketest aws_sigv4_smoketest libxls_smoketest libssh2_smoketest; do
    [ -x "$DEV_BIN_DIR/$b" ] && { cp "$DEV_BIN_DIR/$b" "$REPO/build/$b"; chmod +x "$REPO/build/$b"; }
done

# --- 4. Batterie -------------------------------------------------------------
# Checks GUARDES sur Linux (tournent sur le gate Windows). A reduire au fil des
# tickets de finition (cf. ) :
GUARD="build,build-freshness"                                               # binaires pre-copies (pas de build.ninja dans le clone)
GUARD="$GUARD,net,dap-tests"      # ecarts owl-code profonds (fmt-stability* un-guardes )
# ce-workdir-isolation un-guarde ( : offset tz deterministe cross-OS, )
GUARD="$GUARD,cfg-relocatable"    # propriete RELEASE (cfg sans chemin absolu) ; le dev build linke _local/ en absolu -> N/A dev loop
# NB1 : les smoketests (llama/aws/libxls/libssh2) sont desormais buildes au dev
# et copies ci-dessus -> plus guardes. Re-guarder ici si l'un rougit.
# NB2 : les checks Windows-only (cfg-relocatable, cli-print-to-printer) sont
# auto-ecartes (statut NA) par run_all_checks.sh hors Windows -> pas dans GUARD.

# Mode QUICK (OWL_LINUX_QUICK=1, via `make quick-linux`) : guarde EN PLUS les 3 gros
# consommateurs CPU qui saturent les coeurs (-j6) et affament les autres checks.
# Mesure run complet : cli-doc-lang 236s, fmt-stability 123s, fmt-stability-catalog
# 116s = l'essentiel du mural (240s) ; les retirer ramene la boucle a ~50s pour
# l'iteration. Ces 3 tournent toujours sur `make all-linux` (complet) + gate Windows.
if [ "${OWL_LINUX_QUICK:-0}" = "1" ]; then
    GUARD="$GUARD,cli-doc-lang,fmt-stability,fmt-stability-catalog"
    echo "-- mode QUICK : +cli-doc-lang,fmt-stability* guardes (iteration rapide ~50s)"
fi

echo "-- batterie (skip guardes)..."
cd "$REPO"
t0=$(date +%s)
OWL_BUILDDIR=build OWL_CMAKE="${OWL_CMAKE:-cmake}" \
    bash scripts/run_all_checks.sh --skip="$GUARD" "$@"
rc=$?
echo "== batterie Linux terminee en $(( $(date +%s) - t0 ))s (rc=$rc) =="
exit $rc
