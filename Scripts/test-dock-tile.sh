#!/bin/bash
# Run the Linux dock tile against a launcher on a private session bus.
#
# Usage: Scripts/test-dock-tile.sh <path to libTunkiPlatformLinux.so>
set -eu
cd "$(dirname "$0")/.."
library=$1
tmp=$(mktemp -d)
bus=()
observer=
cleanup() {
    if [ -n "$observer" ]; then kill "$observer" 2>/dev/null || true; fi
    if [ "${#bus[@]}" -eq 2 ]; then kill "${bus[1]}" 2>/dev/null || true; fi
    rm -rf "$tmp"
}
trap cleanup EXIT
while IFS= read -r line; do bus+=("$line"); done < <(dbus-daemon --session --fork --print-address=1 --print-pid=1)
test "${#bus[@]}" -eq 2
export DBUS_SESSION_BUS_ADDRESS="${bus[0]}" DBUS_SYSTEM_BUS_ADDRESS="${bus[0]}"
python3 Tests/launcher_observer.py >"$tmp/observer.log" 2>&1 &
observer=$!
for ((i=0; i<100; i++)); do
    if grep -q '^ready$' "$tmp/observer.log"; then break; fi
    if ! kill -0 "$observer" 2>/dev/null; then cat "$tmp/observer.log"; exit 1; fi
    sleep .05
done
dl=()
if [ "$(uname)" != Darwin ]; then dl=(-ldl); fi
${CC:-cc} -std=c11 -Wall -Wextra -Werror -Iinclude Loader/tkp_loader.c Tests/dock_tile_tests.c -o "$tmp/test" "${dl[@]}"
status=0
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$tmp/test" "$library" || status=$?
if ! wait "$observer"; then status=1; fi
observer=
cat "$tmp/observer.log"
exit $status
