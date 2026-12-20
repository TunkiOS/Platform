#!/bin/bash
# Builds the POSIX platform library for this machine and runs the platform
# layer's tests on it: the C test through the library's table, the loader,
# the Swift layer (through SwiftPM) over the same library, and the ABI check.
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
"$cc" -Wall -Wextra -Iinclude Posix/tkp_posix.c Posix/tkp_midi_alsa.c Posix/tkp_log.c Tests/tkp_tests.c -o "$out/tkp_tests" ${extra[@]+"${extra[@]}"}
"$out/tkp_tests"
"$cc" -Wall -Wextra -Iinclude Posix/tkp_posix.c Posix/tkp_midi_alsa.c Posix/tkp_log.c Tests/scenes_tests.c -o "$out/tkp_scenes_tests" ${extra[@]+"${extra[@]}"}
"$out/tkp_scenes_tests"
"$cc" -Wall -Wextra -Iinclude Loader/tkp_loader.c Tests/loader_tests.c -o "$out/loader_tests" ${extra[@]+"${extra[@]}"}
"$out/loader_tests" "$lib"
if command -v swift >/dev/null; then
    swift build
    swift run tkp-swift-tests "$lib"
else
    echo "swift not found: skipping the Swift tests"
fi
Scripts/check-abi.sh
