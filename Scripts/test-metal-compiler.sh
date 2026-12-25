#!/bin/bash
# Builds libTKPMetalCompiler with SwiftPM and tests it through its C entry
# point. Needs a clang: TKP_METAL_CLANG, else one on PATH.
#
# Usage: Scripts/test-metal-compiler.sh
set -eu
cd "$(dirname "$0")/.."
swift build --product TKPMetalCompiler
bin=$(swift build --show-bin-path)
case $(uname) in Darwin) suffix=dylib ;; *) suffix=so ;; esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"${CC:-clang}" -Wall -Wextra -Iinclude Tests/metal_compiler_tests.c -o "$work/tests" -ldl
"$work/tests" "$bin/libTKPMetalCompiler.$suffix" "$work/cache"
