#!/bin/bash
# Exercise the authorized output-management protocol with a real compositor.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
sway_pid=
cleanup() {
    local status=$?
    if [[ -n "$sway_pid" ]]; then
        kill "$sway_pid" 2>/dev/null || true
        wait "$sway_pid" 2>/dev/null || true
    fi
    if ((status != 0)) && [[ -f "$work/sway.log" ]]; then tail -60 "$work/sway.log"; fi
    rm -rf "$work"
}
trap cleanup EXIT
cmake -S . -B "$work/build" -G Ninja -DTKP_PLATFORM=POSIX -DTKP_BUILD_SDL=ON -DTKP_BUILD_WAYLAND=ON -DTKP_WLR=ON
cmake --build "$work/build" --target TKPSDL TKPWayland tkp_wlr_monitor_tests
chmod 755 "$work"
mkdir -m700 "$work/runtime"
cat > "$work/sway.conf" <<'CONFIG'
output HEADLESS-1 resolution 1024x768 position 0 0
output HEADLESS-2 resolution 800x600 position 1024 0
CONFIG
runner=()
if [[ $(id -u) == 0 ]]; then
    chown nobody:nogroup "$work/runtime"
    runner=(runuser -u nobody --)
fi
"${runner[@]}" env XDG_RUNTIME_DIR="$work/runtime" WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=2 \
    WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 sway -c "$work/sway.conf" >"$work/sway.log" 2>&1 &
sway_pid=$!
socket=
for ((i=0; i<100; ++i)); do
    socket=$(find "$work/runtime" -maxdepth 1 -type s -name 'wayland-*' -print -quit)
    if [[ -n "$socket" ]]; then break; fi
    kill -0 "$sway_pid"
    sleep .1
done
test -n "$socket"
export XDG_RUNTIME_DIR="$work/runtime" WAYLAND_DISPLAY="$(basename "$socket")"
export SDL_VIDEODRIVER=wayland SDL_AUDIODRIVER=dummy
timeout 60 "$work/build/tkp_wlr_monitor_tests" "$work/build/libTunkiPlatformWayland.so"
timeout 60 "$work/build/tkp_wlr_monitor_tests" "$work/build/libTunkiPlatformSDL.so"
XDG_CURRENT_DESKTOP=Argon timeout 60 "$work/build/tkp_wlr_monitor_tests" "$work/build/libTunkiPlatformWayland.so"
