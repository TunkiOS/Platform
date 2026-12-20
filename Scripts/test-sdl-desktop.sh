#!/bin/bash
# Linux Docker CI: exercise actual XRandR and Wayland outputs without hardware.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
xorg_pid= xvfb_pid= weston_pid=
cleanup() {
    local status=$?
    for pid in "$weston_pid" "$xvfb_pid" "$xorg_pid"; do
        if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi
    done
    if ((status != 0)); then
        for log in "$work/xorg.log" "$work/xvfb.log" "$work/weston.log"; do
            if [ -f "$log" ]; then tail -50 "$log"; fi
        done
    fi
    rm -rf "$work"
}
trap cleanup EXIT

cmake -S . -B "$work/build" -G Ninja -DTKP_PLATFORM=POSIX -DTKP_BUILD_SDL=ON -DTKP_BUILD_WAYLAND=ON
cmake --build "$work/build"
ctest --test-dir "$work/build" --output-on-failure
test_binary="$work/build/tkp_sdl_scenes_tests"
library="$work/build/libTunkiPlatformSDL.so"
export SDL_AUDIODRIVER=dummy

# Xorg's dummy driver provides two real RandR outputs on one X screen.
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
wait_display() {
    local file=$1 pid=$2
    for ((i=0; i<200; ++i)); do
        if [ -s "$file" ]; then return 0; fi
        kill -0 "$pid"
        sleep .1
    done
    return 1
}
Xorg -displayfd 3 -config "$work/xorg.conf" -noreset -nolisten tcp -ac -logfile "$work/xorg.log" \
    3>"$work/xorg-display" >"$work/xorg-output.log" 2>&1 &
xorg_pid=$!
wait_display "$work/xorg-display" "$xorg_pid"
export DISPLAY=":$(cat "$work/xorg-display")"
xrandr --addmode DUMMY1 800x600
xrandr --output DUMMY0 --mode 1024x768 --primary --output DUMMY1 --mode 800x600 --right-of DUMMY0
xrandr --listmonitors
SDL_VIDEODRIVER=x11 timeout 60 "$test_binary" "$library" --two

# Native RandR output changes must be exercised against the X server.
cmake -S . -B "$work/randr" -G Ninja -DTKP_PLATFORM=POSIX -DTKP_BUILD_SDL=ON -DTKP_XRANDR=ON
cmake --build "$work/randr" --target TKPSDL tkp_randr_tests
SDL_VIDEODRIVER=x11 timeout 60 "$work/randr/tkp_randr_tests" "$work/randr/libTunkiPlatformSDL.so"

# Weston nested in Xvfb supplies two Wayland outputs without a GPU.
Xvfb -displayfd 3 -screen 0 1920x1080x24 -nolisten tcp -ac \
    3>"$work/xvfb-display" >"$work/xvfb.log" 2>&1 &
xvfb_pid=$!
wait_display "$work/xvfb-display" "$xvfb_pid"
export DISPLAY=":$(cat "$work/xvfb-display")"
export XDG_RUNTIME_DIR="$work/runtime"
mkdir -m 700 "$XDG_RUNTIME_DIR"
export WAYLAND_DISPLAY=tkp-scenes
weston --backend=x11 --renderer=pixman --output-count=2 --width=640 --height=480 \
    --socket="$WAYLAND_DISPLAY" --no-config --idle-time=0 --xwayland >"$work/weston.log" 2>&1 &
weston_pid=$!
for ((i=0; i<100; ++i)); do
    if [ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]; then break; fi
    kill -0 "$weston_pid"
    sleep .1
done
test -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"
SDL_VIDEODRIVER=wayland timeout 60 "$test_binary" "$library" --two

# Exercise the direct Wayland backend used by PureDarwin on the same compositor.
timeout 60 "$work/build/tkp_wayland_scenes_tests" "$work/build/libTunkiPlatformWayland.so" --two

# Xwayland's emulated RandR outputs must not advertise physical configuration.
xwayland_display=
for ((i=0; i<100; ++i)); do
    xwayland_display=$(sed -n 's/.*xserver listening on display \(:[0-9]*\).*/\1/p' "$work/weston.log" | tail -1)
    [[ -n "$xwayland_display" ]] && break
    kill -0 "$weston_pid"
    sleep .1
done
test -n "$xwayland_display"
DISPLAY="$xwayland_display" SDL_VIDEODRIVER=x11 timeout 60 "$work/randr/tkp_randr_tests" "$work/randr/libTunkiPlatformSDL.so" --readonly
