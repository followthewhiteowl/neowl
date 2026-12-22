#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
# Telecharge CMake pinne dans vendor/cmake/<host_triple>/ (idempotent).
#
# POURQUOI un CMake vendore (calque sur setup_zig.sh) : le clang 21.1.0 fourni
# par zig 0.16.0 exige un CMake qui connait ses feature-tables C++. Les hotes
# sont heterogenes (MSYS2 = CMake recent OK, apt Ubuntu/WSL2 = 3.28.3 trop
# vieux -> "No known features for CXX compiler Clang 21" a la configure a
# froid). On supprime cette heterogeneite en provisionnant LE MEME CMake
# officiel statique sur tous les hotes et clones d'agents. CMake est un OUTIL
# de build, pas un composant runtime : ce pin ne touche NI le pin zig NI le
# binaire owl livre.
#
# Le binaire officiel Kitware est autoportant (statique, pas de dep systeme).
# vendor/cmake/ est non-tracke git (cf .gitignore), provisionne a la demande.
#
# Usage :
#   bash scripts/setup_cmake.sh              # provisionne + recap
#   bash scripts/setup_cmake.sh --print-bin  # provisionne (logs sur stderr)
#                                            # puis echo le chemin du binaire
#                                            # cmake sur stdout (pour les
#                                            # scripts de build : CMAKE=$(...))
# Override : CMAKE_VERSION=x.y.z
set -e

CMAKE_VERSION="${CMAKE_VERSION:-4.3.2}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VENDOR_DIR="$ROOT/vendor/cmake"

PRINT_BIN=0
[ "${1:-}" = "--print-bin" ] && PRINT_BIN=1

# Tous les logs vont sur stderr : en mode --print-bin, stdout ne porte QUE le
# chemin du binaire (capturable par $(...)).
log() { echo "$@" >&2; }

# Detecte host platform pour choisir l'archive officielle Kitware.
case "$(uname -s)" in
    Linux*)   HOST_OS="linux" ;;
    MSYS*|MINGW*|CYGWIN*) HOST_OS="windows" ;;
    Darwin*)  HOST_OS="macos" ;;
    *) log "ERROR: unsupported OS $(uname -s)"; exit 1 ;;
esac
case "$(uname -m)" in
    x86_64|amd64) HOST_ARCH="x86_64" ;;
    arm64|aarch64) HOST_ARCH="aarch64" ;;
    *) log "ERROR: unsupported arch $(uname -m)"; exit 1 ;;
esac
HOST_TRIPLE="${HOST_ARCH}-${HOST_OS}"

# Nommage des archives officielles (github.com/Kitware/CMake/releases) :
#   cmake-X.Y.Z-linux-{x86_64,aarch64}.tar.gz
#   cmake-X.Y.Z-windows-{x86_64,arm64}.zip
#   cmake-X.Y.Z-macos-universal.tar.gz
case "$HOST_OS" in
    linux)   PKG_ARCH=$([ "$HOST_ARCH" = "aarch64" ] && echo aarch64 || echo x86_64)
             PKG="cmake-${CMAKE_VERSION}-linux-${PKG_ARCH}"; EXT="tar.gz" ;;
    windows) PKG_ARCH=$([ "$HOST_ARCH" = "aarch64" ] && echo arm64 || echo x86_64)
             PKG="cmake-${CMAKE_VERSION}-windows-${PKG_ARCH}"; EXT="zip" ;;
    macos)   PKG="cmake-${CMAKE_VERSION}-macos-universal"; EXT="tar.gz" ;;
esac
URL="https://github.com/Kitware/CMake/releases/download/v${CMAKE_VERSION}/${PKG}.${EXT}"

INSTALL_DIR="$VENDOR_DIR/$HOST_TRIPLE"
# Layout du binaire selon la plateforme (macOS = bundle .app).
if [ "$HOST_OS" = "macos" ]; then
    CMAKE_BIN="$INSTALL_DIR/CMake.app/Contents/bin/cmake"
elif [ "$HOST_OS" = "windows" ]; then
    CMAKE_BIN="$INSTALL_DIR/bin/cmake.exe"
else
    CMAKE_BIN="$INSTALL_DIR/bin/cmake"
fi

installed_ok() {
    [ -x "$CMAKE_BIN" ] \
        && "$CMAKE_BIN" --version 2>/dev/null | head -1 | grep -q "$CMAKE_VERSION"
}

if installed_ok; then
    log "==> cmake deja installe : $CMAKE_BIN ($("$CMAKE_BIN" --version | head -1))"
else
    log "==> Download cmake $CMAKE_VERSION pour $HOST_TRIPLE..."
    mkdir -p "$VENDOR_DIR"
    cd "$VENDOR_DIR"
    rm -f "$PKG.$EXT"
    curl -fL -o "$PKG.$EXT" "$URL"
    log "==> Extract..."
    rm -rf "$HOST_TRIPLE" "$PKG"
    if [ "$EXT" = "zip" ]; then
        unzip -q "$PKG.$EXT"
    else
        tar xf "$PKG.$EXT"
    fi
    mv "$PKG" "$HOST_TRIPLE"
    rm -f "$PKG.$EXT"
    installed_ok || { log "ERROR: cmake installe mais version inattendue (attendu $CMAKE_VERSION)"; exit 2; }
    log "==> Installed at: $INSTALL_DIR ($("$CMAKE_BIN" --version | head -1))"
fi
cd "$ROOT"

if [ "$PRINT_BIN" = "1" ]; then
    echo "$CMAKE_BIN"
else
    log "==> setup_cmake OK ($HOST_TRIPLE)"
fi
