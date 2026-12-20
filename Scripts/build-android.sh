#!/bin/bash
# SwiftPM Android cross build. SDL_PREFIX contains the ABI-matched SDL3
# headers and shared library (e.g. an NDK CMake installation of SDL).
set -eu
cd "$(dirname "$0")/.."
: "${ANDROID_NDK_HOME:?Set ANDROID_NDK_HOME to the Android NDK}"
: "${SDL_PREFIX:?Set SDL_PREFIX to the Android SDL3 installation}"
export ANDROID_NDK_ROOT="$ANDROID_NDK_HOME" TKP_ANDROID=1
export ANDROID_SDK_VERSION=31 ANDROID_NDK_VERSION="${ANDROID_NDK_VERSION:-30}"
export PKG_CONFIG_PATH="$SDL_PREFIX/lib/pkgconfig" PKG_CONFIG_LIBDIR="$SDL_PREFIX/lib/pkgconfig"
triple=${TKP_ANDROID_TRIPLE:-aarch64-unknown-linux-android31}
exec "${SWIFT:-swift}" build --swift-sdk "${TKP_ANDROID_SWIFT_SDK:-swift-6.4.4-RELEASE_android}" --triple "$triple" \
    --product TunkiPlatformAndroid --traits "${TKP_ANDROID_TRAITS:-Android}" \
    -Xcc -I"$SDL_PREFIX/include" -Xlinker -L"$SDL_PREFIX/lib" "$@"
