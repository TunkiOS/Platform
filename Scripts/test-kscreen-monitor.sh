#!/bin/bash
# Exercise Plasma's public KScreen API against a real isolated KWin session.
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${1:-} != --session ]]; then
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
    swift build --product TunkiPlatformLinux --traits Linux,MutterDisplayConfig,KScreenMonitorConfiguration
    bin=$(swift build --show-bin-path --traits Linux,MutterDisplayConfig,KScreenMonitorConfiguration)
    "${CC:-cc}" -Wall -Wextra -Werror -Iinclude Loader/tkp_loader.c Tests/kscreen_monitor_tests.c -ldl -o "$work/test"
    dbus-run-session -- "$0" --session "$work/test" "$bin/libTunkiPlatformLinux.so"
    exit
fi
shift
work=$(mktemp -d)
kp=
cleanup() {
    local status=$?
    if [[ -n "$kp" ]]; then kill "$kp" 2>/dev/null || true; wait "$kp" 2>/dev/null || true; fi
    if ((status != 0)) && [[ -f "$work/kwin.log" ]]; then tail -50 "$work/kwin.log"; fi
    rm -rf "$work"
}
trap cleanup EXIT
mkdir -m700 "$work/runtime" "$work/config" "$work/bin"
export XDG_RUNTIME_DIR="$work/runtime" XDG_CONFIG_HOME="$work/config"
export XDG_CURRENT_DESKTOP=KDE XDG_SESSION_TYPE=wayland LANG=C.UTF-8
export WAYLAND_DISPLAY=tkp-kwin LIBGL_ALWAYS_SOFTWARE=1 SDL_VIDEODRIVER=wayland SDL_AUDIODRIVER=dummy
# The virtual backend needs no elevated scheduling capability. Copy the
# executable without its distribution file capabilities for restricted CI.
install -m 755 "$(command -v kwin_wayland)" "$work/bin/kwin_wayland"
"$work/bin/kwin_wayland" --virtual --output-count 2 --width 1024 --height 768 --socket "$WAYLAND_DISPLAY" \
    --no-lockscreen --no-global-shortcuts >"$work/kwin.log" 2>&1 &
kp=$!
for ((i=0; i<100; ++i)); do
    if [[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]] && \
        gdbus call --session --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus \
            --method org.freedesktop.DBus.NameHasOwner org.kde.KWin | grep -q true; then break; fi
    kill -0 "$kp"
    sleep .1
done
test -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"
timeout 60 "$@"
# KWin writes its native output configuration on successful persistent apply.
python3 - "$work/config/kwinoutputconfig.json" <<'PY'
import json, sys
with open(sys.argv[1], encoding='utf-8') as file:
    config = json.load(file)
assert config, 'KWin native output configuration was empty'
PY
