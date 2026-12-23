#!/bin/bash
# Runs ChromeOS PAL against a private D-Bus bus, with both radio stacks.
set -eu
cd "$(dirname "$0")/.."
swift run --traits DBus tkp-bluetooth-tests
swift build --product TunkiPlatformChromeOS --traits ChromeOS
bin=$(swift build --show-bin-path --traits ChromeOS)
mkdir -p .build/chromeos-tests
case $(uname) in
    Darwin) suffix=dylib; dl=() ;;
    *) suffix=so; dl=(-ldl) ;;
esac
${CC:-cc} -Wall -Wextra -Werror -Iinclude Loader/tkp_loader.c Tests/chromeos_tests.c \
    -o .build/chromeos-tests/services ${dl[@]+"${dl[@]}"}
${CC:-cc} -Wall -Wextra -Werror -Iinclude Loader/tkp_loader.c Tests/bluetooth_classic_tests.c \
    -o .build/chromeos-tests/classic ${dl[@]+"${dl[@]}"}
${CC:-cc} -Wall -Wextra -Werror -Iinclude Loader/tkp_loader.c Tests/bluetooth_gatt_tests.c \
    -o .build/chromeos-tests/gatt ${dl[@]+"${dl[@]}"}
for stack in bluez floss; do
    bus=()
    while IFS= read -r line; do bus+=("$line"); done < <(dbus-daemon --session --fork --print-address=1 --print-pid=1)
    test "${#bus[@]}" -eq 2
    export DBUS_SYSTEM_BUS_ADDRESS=${bus[0]} DBUS_SESSION_BUS_ADDRESS=${bus[0]}
    export TKP_CHROMEOS_DESKTOP_ID=org.tunki.test TKP_CHROMEOS_SECRET_SERVICE=org.tunki.TestSecrets
    log=.build/chromeos-tests/$stack.log
    python3 Tests/chromeos_mock.py "$stack" > "$log" 2>&1 &
    mock=$!
    trap 'kill "$mock" "${bus[1]}" 2>/dev/null || true' EXIT
    for ((i=0; i<100; i++)); do
        if grep -q '^ready$' "$log"; then break; fi
        if ! kill -0 "$mock" 2>/dev/null; then cat "$log"; exit 1; fi
        sleep .05
    done
    for test in services gatt classic; do
        if ! SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy ".build/chromeos-tests/$test" "$bin/libTunkiPlatformChromeOS.$suffix" "$stack"; then
            cat "$log"
            exit 1
        fi
    done
    kill "$mock" "${bus[1]}" 2>/dev/null || true
    wait "$mock" 2>/dev/null || true
    trap - EXIT
    if grep -q 'Task exception\|Traceback' "$log"; then cat "$log"; exit 1; fi
done


if [ "$(uname)" = Linux ]; then
    Scripts/test-file-provider.sh "$bin/libTunkiPlatformChromeOS.$suffix" portal
    swift build --product TunkiPlatformChromeOS --traits ChromeOSCrostini
    guest=$(swift build --show-bin-path --traits ChromeOSCrostini)
    Scripts/test-file-provider.sh "$guest/libTunkiPlatformChromeOS.$suffix" guest
    "${CC:-cc}" -Wall -Wextra -Werror -pthread -Iinclude $(pkg-config --cflags sdl3) \
        Loader/tkp_loader.c Tests/sdl_scenes_tests.c -o .build/chromeos-tests/sdl_scenes_tests \
        $(pkg-config --libs sdl3) ${dl[@]+"${dl[@]}"}
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/chromeos-tests/sdl_scenes_tests "$guest/libTunkiPlatformChromeOS.$suffix"
fi
