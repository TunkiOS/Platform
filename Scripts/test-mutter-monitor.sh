#!/bin/bash
# Mutter's real DisplayConfig service, including isolated administrative policy.
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${1:-} != --session ]]; then
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
    swift build --product TunkiPlatformLinux --traits Linux,MutterDisplayConfig
    bin=$(swift build --show-bin-path --traits Linux,MutterDisplayConfig)
    "${CC:-cc}" -Wall -Wextra -Werror -Iinclude Loader/tkp_loader.c Tests/mutter_monitor_tests.c -ldl -o "$work/test"
    dbus-run-session -- "$0" --session "$work/test" "$bin/libTunkiPlatformLinux.so"
    dbus-run-session -- "$0" --session "$work/test" "$bin/libTunkiPlatformLinux.so" --denied
    exit
fi
shift
work=$(mktemp -d)
mp=
cleanup() {
    local status=$?
    if [[ -n "$mp" ]]; then kill "$mp" 2>/dev/null || true; wait "$mp" 2>/dev/null || true; fi
    if ((status != 0)) && [[ -f "$work/mutter.log" ]]; then tail -50 "$work/mutter.log"; fi
    rm -rf "$work"
}
trap cleanup EXIT
mkdir -m700 "$work/runtime" "$work/config" "$work/system"
export XDG_RUNTIME_DIR="$work/runtime" XDG_CONFIG_HOME="$work/config"
export WAYLAND_DISPLAY=tkp-mutter LIBGL_ALWAYS_SOFTWARE=1 SDL_VIDEODRIVER=wayland SDL_AUDIODRIVER=dummy
if [[ ${3:-} == --denied ]]; then
    export XDG_CONFIG_DIRS="$work/system"
    cat > "$work/system/monitors.xml" <<'POLICY'
<monitors version="2"><policy><dbus>no</dbus></policy></monitors>
POLICY
fi
mutter --wayland --headless --no-x11 --wayland-display="$WAYLAND_DISPLAY" \
    --virtual-monitor 1024x768 --virtual-monitor 800x600 >"$work/mutter.log" 2>&1 &
mp=$!
for ((i=0; i<100; ++i)); do
    if [[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]] && \
        gdbus call --session --dest org.gnome.Mutter.DisplayConfig --object-path /org/gnome/Mutter/DisplayConfig \
            --method org.gnome.Mutter.DisplayConfig.GetCurrentState >/dev/null 2>&1; then break; fi
    kill -0 "$mp"
    sleep .1
done
test -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"
timeout 60 "$@"
