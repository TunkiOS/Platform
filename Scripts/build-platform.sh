#!/bin/bash
# Builds the platform abstraction layer's POSIX implementation as a shared
# library: libTunkiPlatform.so for Linux, Android and ChromeOS (an ELF object, not a
# Mach-O one), or libTunkiPlatform.dylib when built for the Mac this runs on.
#
# Usage: [CC=<compiler>] [TKP_TARGET=<triple>] [TKP_SYSROOT=<path>] Scripts/build-platform.sh [output directory]
#   default output: .build/tunki-platform
#   TKP_TARGET is a clang target such as aarch64-linux-gnu,
#   x86_64-linux-gnu or aarch64-linux-android24; TKP_SYSROOT is that
#   target's sysroot (an Android NDK's, a Linux distribution's). Without a
#   target the library is for this machine.
set -eu
cd "$(dirname "$0")/.."
out=${1:-.build/platform}
mkdir -p "$out"
cc=${CC:-cc}
flags=(-std=gnu11 -O2 -fPIC -fvisibility=hidden -Wall -Wextra -Iinclude)
suffix=so
if [ -n "${TKP_TARGET:-}" ]; then
    flags+=(--target="$TKP_TARGET")
    [ -n "${TKP_SYSROOT:-}" ] && flags+=(--sysroot="$TKP_SYSROOT")
    case $TKP_TARGET in
    *-linux-*) flags+=(-fuse-ld=lld -Wl,-soname,libTunkiPlatform.so) ;;
    esac
elif [ "$(uname)" = Darwin ]; then
    suffix=dylib
    flags+=(-Wl,-install_name,@rpath/libTunkiPlatform.dylib)
else
    flags+=(-Wl,-soname,libTunkiPlatform.so)
fi
case $suffix in
dylib) "$cc" "${flags[@]}" -dynamiclib Posix/tkp_posix.c Posix/tkp_midi_alsa.c Posix/tkp_log.c -o "$out/libTunkiPlatform.dylib"; echo "$out/libTunkiPlatform.dylib" ;;
*) "$cc" "${flags[@]}" -shared Posix/tkp_posix.c Posix/tkp_midi_alsa.c Posix/tkp_log.c -o "$out/libTunkiPlatform.so" -lpthread -ldl; echo "$out/libTunkiPlatform.so" ;;
esac
