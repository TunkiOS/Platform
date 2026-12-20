#!/bin/bash
# Mutter's real DisplayConfig service, including isolated administrative policy.
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${1:-} != --session ]]; then
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
    swift build --product TunkiPlatformLinux --traits Linux,XRandR,MutterDisplayConfig
    bin=$(swift build --show-bin-path --traits Linux,XRandR,MutterDisplayConfig)
    # Swift and libdispatch workers may outlive the logical PAL handle.
    readelf -d "$bin/libTunkiPlatformLinux.so" | grep -q NODELETE
    "${CC:-cc}" -Wall -Wextra -Werror -Iinclude Loader/tkp_loader.c Tests/mutter_monitor_tests.c -ldl -o "$work/test"
    dbus-run-session -- "$0" --session "$work/test" "$bin/libTunkiPlatformLinux.so"
    dbus-run-session -- "$0" --session "$work/test" "$bin/libTunkiPlatformLinux.so" --denied
    dbus-run-session -- "$0" --session "$work/test" "$bin/libTunkiPlatformLinux.so" --x11
    dbus-run-session -- "$0" --session "$work/test" "$bin/libTunkiPlatformLinux.so" --mirror
    exit
fi
shift
work=$(mktemp -d)
mp= xp=
cleanup() {
    local status=$?
    if [[ -n "$mp" ]]; then kill "$mp" 2>/dev/null || true; wait "$mp" 2>/dev/null || true; fi
    if [[ -n "$xp" ]]; then kill "$xp" 2>/dev/null || true; wait "$xp" 2>/dev/null || true; fi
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
if [[ ${3:-} == --x11 ]]; then
    export XDG_CURRENT_DESKTOP=GNOME XDG_SESSION_TYPE=x11 SDL_VIDEODRIVER=x11
    unset WAYLAND_DISPLAY
    cat > "$work/xorg.conf" <<'CONFIG'
Section "Device"
    Identifier "DummyDevice"
    Driver "dummy"
    VideoRam 256000
EndSection
Section "Monitor"
    Identifier "DummyMonitor"
    HorizSync 5.0-1000.0
    VertRefresh 5.0-200.0
    Modeline "1024x768" 65.0 1024 1048 1184 1344 768 771 777 806
    Modeline "800x600" 40.0 800 840 968 1056 600 601 605 628
EndSection
Section "Screen"
    Identifier "DummyScreen"
    Device "DummyDevice"
    Monitor "DummyMonitor"
    DefaultDepth 24
    SubSection "Display"
        Depth 24
        Modes "1024x768" "800x600"
        Virtual 4096 2048
    EndSubSection
EndSection
CONFIG
    Xorg -displayfd 3 -config "$work/xorg.conf" -noreset -nolisten tcp -ac -logfile "$work/xorg.log" \
        3>"$work/xorg-display" >"$work/xorg-output.log" 2>&1 &
    xp=$!
    for ((i=0; i<100; ++i)); do
        [[ -s "$work/xorg-display" ]] && break
        kill -0 "$xp"
        sleep .1
    done
    export DISPLAY=":$(cat "$work/xorg-display")"
    xrandr --addmode DUMMY1 800x600
    xrandr --output DUMMY0 --mode 1024x768 --primary --output DUMMY1 --mode 800x600 --right-of DUMMY0
    mutter --x11 --replace >"$work/mutter.log" 2>&1 &
else
    second_mode=800x600
    if [[ ${3:-} == --mirror ]]; then second_mode=1024x768; fi
    mutter --wayland --headless --no-x11 --wayland-display="$WAYLAND_DISPLAY" \
        --virtual-monitor 1024x768 --virtual-monitor "$second_mode" >"$work/mutter.log" 2>&1 &
fi
mp=$!
for ((i=0; i<100; ++i)); do
    if gdbus call --session --dest org.gnome.Mutter.DisplayConfig --object-path /org/gnome/Mutter/DisplayConfig \
            --method org.gnome.Mutter.DisplayConfig.GetCurrentState >/dev/null 2>&1; then break; fi
    kill -0 "$mp"
    sleep .1
done
if [[ ${3:-} != --x11 ]]; then test -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"; fi
timeout 60 "$@"
