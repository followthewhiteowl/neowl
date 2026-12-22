#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
# Applique les patches OWL sur les submodules vendores (idempotent).
#
# POURQUOI : certains submodules upstream pinnes a un tag ont besoin d'un
# correctif local minime qu'on ne peut PAS committer dans le submodule
# (un commit local n'est pas fetchable depuis l'upstream -> clone frais casse)
# et qu'on ne veut PAS forker (surcout de maintenance pour un one-liner).
# Le patch vit dans vendor/patches/<lib>/*.patch (tracke git) et est
# re-applique apres chaque `git submodule update` (hook dans `make setup`),
# donc il SURVIT a un clone frais (cf ).
#
# Convention : vendor/patches/<lib>/NNNN-description.patch applique sur
# vendor/<lib> (paths relatifs a la racine du submodule, format `git diff`).
# Combine avec `ignore = dirty` dans .gitmodules pour que le working-tree
# patche ne pollue pas `git status` du repo racine.
#
# Idempotent : un patch deja applique (detecte par `git apply --reverse
# --check`) est saute ; un patch inapplicable (ni forward ni reverse) est une
# erreur dure (le tag du submodule a bouge sans mise a jour du patch).
#
# Usage : bash scripts/apply_vendor_patches.sh
set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PATCHES_DIR="$ROOT/vendor/patches"

[ -d "$PATCHES_DIR" ] || { echo "==> aucun patch vendor (pas de $PATCHES_DIR)"; exit 0; }

applied=0 skipped=0
for libdir in "$PATCHES_DIR"/*/; do
    [ -d "$libdir" ] || continue
    lib="$(basename "$libdir")"
    target="$ROOT/vendor/$lib"
    if [ ! -e "$target/.git" ]; then
        echo "WARN: submodule vendor/$lib absent (pas de .git) -> patches sautes." >&2
        echo "      Lance d'abord : git submodule update --init --recursive" >&2
        continue
    fi
    for p in "$libdir"*.patch; do
        [ -e "$p" ] || continue
        name="$lib/$(basename "$p")"
        if git -C "$target" apply --reverse --check "$p" 2>/dev/null; then
            echo "  deja applique : $name"
            skipped=$((skipped + 1))
        elif git -C "$target" apply --check "$p" 2>/dev/null; then
            git -C "$target" apply "$p"
            echo "  applique      : $name"
            applied=$((applied + 1))
        else
            echo "ERROR: $name n'applique ni en forward ni en reverse." >&2
            echo "       Le tag du submodule a probablement bouge : regenerer le patch." >&2
            exit 1
        fi
    done
done

echo "==> patches vendor OK ($applied applique(s), $skipped deja en place)."
