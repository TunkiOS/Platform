#!/bin/bash
# Builds the POSIX platform library for this machine and runs the platform
# layer's tests on it: the C test through the library's table, the loader,
# the Swift layer over the same library, and the ABI check.
#
# Usage: Scripts/test-platform.sh
set -eu
cd "$(dirname "$0")/.."
out=.build/tkp-tests
lib=$(Scripts/build-platform.sh "$out")
cc=${CC:-cc}
case $(uname) in
Darwin) swift_suffix=dylib; rpath=(-Xlinker -rpath -Xlinker "$PWD/$out"); extra=() ;;
*) swift_suffix=so; rpath=(-Xlinker -rpath -Xlinker "$PWD/$out"); extra=(-lpthread -ldl) ;;
esac
"$cc" -Wall -Wextra -Iinclude Posix/tkp_posix.c Tests/tkp_tests.c -o "$out/tkp_tests" ${extra[@]+"${extra[@]}"}
"$out/tkp_tests"
"$cc" -Wall -Wextra -Iinclude Loader/tkp_loader.c Tests/loader_tests.c -o "$out/loader_tests" ${extra[@]+"${extra[@]}"}
"$out/loader_tests" "$lib"
if command -v swiftc >/dev/null; then
    mkdir -p "$out/modules"
    swiftc -parse-as-library -module-name TunkiPlatform -emit-module -emit-module-path "$out/modules/TunkiPlatform.swiftmodule" \
        -emit-library -o "$out/libTKPSwift.$swift_suffix" -Xcc -fmodule-map-file=include/module.modulemap -I include Swift/*.swift
    swiftc -I "$out/modules" -I include -Xcc -fmodule-map-file=include/module.modulemap \
        Tests/SwiftRunner/main.swift -L "$out" -lTKPSwift "${rpath[@]}" -o "$out/platform_tests"
    "$out/platform_tests" "$lib"
else
    echo "swiftc not found: skipping the Swift tests"
fi
Scripts/check-abi.sh
