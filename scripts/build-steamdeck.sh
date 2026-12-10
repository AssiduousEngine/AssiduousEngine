#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026-Present Robert Campbell

#
# build-steamdeck.sh - build Steam Deck-compatible Linux binaries (editor, player and all tools).
#
# The dev box (Ubuntu 26.04, glibc 2.43) and even CI (24.04, glibc 2.39) produce binaries whose
# glibc floor is too high for the Steam Deck host (~2.37). This builds inside a portable container
# (Ubuntu 22.04 / glibc 2.35, GCC 14 libstdc++ for std::print, Clang 21 for the C++23 modules) and
# links libstdc++/libgcc statically, so the output runs on the Deck. See scripts/steamdeck/.
#
# Requires podman or docker:  sudo apt-get install -y podman
# Output: dist/SteamDeck/{Editor,Player} and a glibc-floor report (fails if anything is too new),
# and the Deck player as an export template beside the desktop Linux one (its own id, so a preset
# can pick it; installed into the templates root unless TEMPLATE=0).
#
#   Usage:  scripts/build-steamdeck.sh
#   Env:    JOBS=N        build parallelism (default 4)
#           RT=podman     force a container runtime (default: first of podman, docker found)
#           TEMPLATE=0    skip the export template
#           TEMPLATE_OUT=dir  write the export template into dir instead of installing it (a release
#                         packs it from there)
#           CXX_COMPILER=, C_COMPILER=  the host compilers for the shader cooker (default: the clang
#                         preset's); a CI runner's stock Clang is too old for the modules build
#           SHADERPACK=   the host's Tools.ShaderPack (default: built from this tree in build/clang); the
#                         container cannot run DXC (glibc 2.38), so the pack is cooked here
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

IMAGE="raptor-steamdeck-build:22.04"
JOBS="${JOBS:-4}"

# Pick a container runtime.
RT="${RT:-}"
if [[ -z "$RT" ]]; then
    for c in podman docker; do command -v "$c" >/dev/null 2>&1 && { RT="$c"; break; }; done
fi
if [[ -z "$RT" ]]; then
    echo "!! need podman or docker. Install one, e.g.:  sudo apt-get install -y podman" >&2
    exit 1
fi
echo "== container runtime: $RT =="

# Build the portable image (layers cache across runs; only re-runs on Dockerfile change).
echo "== building image $IMAGE (first run installs Clang 21 + GCC 14; SDL3 is vendored source) =="
"$RT" build -t "$IMAGE" -f scripts/steamdeck/Dockerfile scripts/steamdeck

# Run the build inside the container with the repo bind-mounted at /work.
# :Z relabels for SELinux hosts (Fedora/RHEL); harmless elsewhere. Rootless podman maps the
# current user automatically; Docker does not, and would leave build/steamdeck, dist/ and Bin/
# root-owned in the host tree (the next host cmake then fails with EACCES), so pass the host
# uid:gid explicitly there.
# The shader pack, cooked on the host: DXC needs glibc 2.38, which the 22.04 container lacks. The
# pack is platform-independent SPIR-V; the container stages this copy.
# The cooker is built from this tree first (the host clang preset), since one built before a
# shader syntax change cannot read today's shaders.
SHADERPACK="${SHADERPACK:-}"
if [[ -z "$SHADERPACK" ]]; then
    echo "== building the host Tools.ShaderPack (the clang preset) =="
    if [[ ! -f build/clang/CMakeCache.txt ]]; then
        COMPILERS=()
        [[ -n "${CXX_COMPILER:-}" ]] && COMPILERS+=(-DCMAKE_CXX_COMPILER="$CXX_COMPILER")
        [[ -n "${C_COMPILER:-}" ]] && COMPILERS+=(-DCMAKE_C_COMPILER="$C_COMPILER")
        cmake --preset clang "${COMPILERS[@]}"
    fi
    cmake --build build/clang --target Tools.ShaderPack -j"$JOBS"
    SHADERPACK="Bin/Debug/Linux64-Clang/Tools.ShaderPack"
fi
[[ -x "$SHADERPACK" ]] || { echo "!! no host Tools.ShaderPack at $SHADERPACK" >&2; exit 1; }
echo "== cooking shaders.dpak on the host ($SHADERPACK) =="
mkdir -p build
PLUGIN_SHADERS=() # the official plugins' shaders, in their packages, cooked with the engine's
for folder in Code/Plugins/*/Data/Engine/Shaders; do
    [ -d "$folder" ] && PLUGIN_SHADERS+=(--plugin "$folder")
done
"$SHADERPACK" "Data/Engine/Shaders" "build/steamdeck-shaders.dpak" spirv "${PLUGIN_SHADERS[@]}"

echo "== building the engine inside the container =="
USER_ARGS=()
if [[ "$RT" == "docker" ]]; then
    USER_ARGS=(--user "$(id -u):$(id -g)")
fi
"$RT" run --rm \
    "${USER_ARGS[@]}" \
    -v "$ROOT":/work:Z \
    -w /work \
    -e JOBS="$JOBS" \
    "$IMAGE" \
    bash scripts/steamdeck/in-container-build.sh

echo
echo "== Steam Deck bundles ready: dist/SteamDeck/ =="
echo "   copy dist/SteamDeck/Editor and dist/SteamDeck/Player to the Deck and run the binary inside each."

# The Deck player as an export template, written by the container build's own Tools.Export (its
# older glibc runs on this host too). Its id is the Steam Deck's own, so it sits beside a desktop
# Linux template instead of replacing it; a preset picks it by that id.
if [[ "${TEMPLATE:-1}" != "0" ]]; then
    BIN="Bin/Release/Linux64-Clang-SteamDeck"
    VERSION="$(sed -n 's/^[[:space:]]*VERSION[[:space:]]\+\([0-9][0-9.]*\).*/\1/p' CMakeLists.txt | head -1)"
    PREFIX="$(sed -n 's/^set(ENGINE_ID[[:space:]]*"\([^"]*\)".*/\1/p' CMakeLists.txt | head -1)"
    [[ -n "$VERSION" && -n "$PREFIX" ]] || { echo "!! no project VERSION or ENGINE_ID (the template id prefix) in CMakeLists.txt" >&2; exit 1; }
    echo
    echo "== export template: Steam Deck $VERSION =="
    # The build ran in the container with the tree at /work, so the player's plugin list names each
    # package folder there; the template is made here, where the tree is $ROOT.
    if [[ -f "$BIN/Engine.Player.plugins" ]]; then
        sed -i "s#|/work/#|$ROOT/#" "$BIN/Engine.Player.plugins"
    fi
    DESTINATION=(--install)
    if [[ -n "${TEMPLATE_OUT:-}" ]]; then
        mkdir -p "$TEMPLATE_OUT"
        DESTINATION=(--out "$TEMPLATE_OUT")
    fi
    "$BIN/Tools.Export" --template create "$BIN" "${DESTINATION[@]}" \
        --id "$PREFIX-steamdeck-release-$VERSION" \
        --name "Steam Deck Release $VERSION" \
        --icon handheld \
        --notes "Linux64 Release built for glibc 2.35 (Ubuntu 22.04), libstdc++ and SDL3 linked in."
fi
