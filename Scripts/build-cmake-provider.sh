#!/bin/bash
# Build the selected mixed Swift/C provider with its static package targets.
# CMake supplies the target SDK/triple for cross builds; native builds use the
# selected Swift compiler. The only exported artifact is the canonical PAL.
set -eu
provider=$1; scratch=$2; output=$3
shift 3
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
export TKP_CMAKE_PROVIDER="$provider"
unset SWIFT_BUILD_DYNAMIC_LIBRARY
unset TKP_ANDROID
args=(--scratch-path "$scratch" --traits "${TKP_CMAKE_TRAITS:-$provider}")
if [ -n "${TKP_CMAKE_SWIFT_SDK:-}" ]; then args+=(--swift-sdk "$TKP_CMAKE_SWIFT_SDK"); fi
if [ -n "${TKP_CMAKE_SWIFT_TRIPLE:-}" ]; then args+=(--triple "$TKP_CMAKE_SWIFT_TRIPLE"); fi
case "$provider" in
    Linux|ChromeOS) args+=(-Xlinker "--version-script=$root/cmake/TunkiPlatform.exports") ;;
esac
if [ "$provider" = Android ]; then
    export TKP_ANDROID_EXPORT_MAP="$root/cmake/TunkiPlatform.exports"
    : "${ANDROID_NDK_HOME:?Set ANDROID_NDK_HOME to the target Android NDK}"
    : "${SDL_PREFIX:?Set SDL_PREFIX to the target Android SDL3 installation}"
    export TKP_ANDROID=1 ANDROID_NDK_ROOT="$ANDROID_NDK_HOME" ANDROID_SDK_VERSION=31 ANDROID_NDK_VERSION="${ANDROID_NDK_VERSION:-30}"
    export PKG_CONFIG_PATH="$SDL_PREFIX/lib/pkgconfig" PKG_CONFIG_LIBDIR="$SDL_PREFIX/lib/pkgconfig"
    args+=(-Xcc -I"$SDL_PREFIX/include" -Xlinker -L"$SDL_PREFIX/lib")
fi
"${SWIFT:-swift}" build "${args[@]}" --product TunkiPlatform "$@"
bin=$("${SWIFT:-swift}" build "${args[@]}" --show-bin-path "$@")
mkdir -p "$(dirname "$output")"
library="$bin/$(basename "$output")"
if ! cmp -s "$library" "$output"; then cp "$library" "$output"; fi
