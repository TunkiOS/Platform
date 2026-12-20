#!/bin/bash
# Checks that the platform layer's C headers are well-formed for every
# target they are meant for: as C and as C++, with strict warnings, and
# with the layout rules in Tests/abi_layout.c. Needs only a
# compiler that can target them; nothing is linked or run.
#
# Usage: [CC=<compiler>] Scripts/check-abi.sh
set -eu
cd "$(dirname "$0")/.."
cc=${CC:-cc}
targets="aarch64-linux-gnu x86_64-linux-gnu armv7-linux-gnueabihf i386-linux-gnu riscv64-linux-gnu aarch64-linux-android24 arm64-apple-macos13 x86_64-apple-macos13"
failed=0
for target in $targets; do
    flags=(--target="$target" -ffreestanding -fsyntax-only -Wall -Wextra -Wpedantic -Werror -Iinclude)
    # Without fixed-width enumerations, in C99: the headers alone.
    if printf '#include "TKP.h"\n#include "TKPBluetooth.h"\n#include "TKPWindowing.h"\n#include "TKPPermissions.h"\n#include "TKPAudio.h"\n' | "$cc" "${flags[@]}" -std=c99 -DTKP_NO_FIXED_ENUMS -x c - 2>/tmp/abi.$$ \
        && "$cc" "${flags[@]}" -std=c11 -DTKP_NO_FIXED_ENUMS Tests/abi_layout.c 2>>/tmp/abi.$$ \
        && "$cc" "${flags[@]}" -std=c11 Tests/abi_layout.c 2>/tmp/abi.$$ \
        && printf '#include "TKP.h"\n#include "TKPAccessibility.h"\n#include "TKPAudio.h"\n#include "TKPBluetooth.h"\n#include "TKPDesktop.h"\n#include "TKPDisplay.h"\n#include "TKPMetal.h"\n#include "TKPMonitors.h"\n#include "TKPScenes.h"\n#include "TKPInput.h"\n#include "TKPLoader.h"\n#include "TKPLocation.h"\n#include "TKPLog.h"\n#include "TKPFiles.h"\n#include "TKPMedia.h"\n#include "TKPMediaLibrary.h"\n#include "TKPMIDI.h"\n#include "TKPNetwork.h"\n#include "TKPPermissions.h"\n#include "TKPSecrets.h"\n#include "TKPStorage.h"\n#include "TKPWiFi.h"\n#include "TKPWindowing.h"\n' \
            | "$cc" "${flags[@]}" -x c++ -std=c++17 - 2>>/tmp/abi.$$; then
        echo "ok   $target"
    else
        echo "FAIL $target"; cat /tmp/abi.$$; failed=1
    fi
done
rm -f /tmp/abi.$$
[ $failed = 0 ] && echo ok
exit $failed
