#!/bin/bash
# Run one native file provider against an isolated XDG portal or guest broker.
set -eu
cd "$(dirname "$0")/.."
library=$1
mode=${2:-portal}
tmp=$(mktemp -d)
bus=()
mock=
cleanup() {
    if [ -n "$mock" ]; then kill "$mock" 2>/dev/null || true; fi
    if [ "${#bus[@]}" -eq 2 ]; then kill "${bus[1]}" 2>/dev/null || true; fi
    rm -rf "$tmp"
}
trap cleanup EXIT
mkdir -p "$tmp/root" "$tmp/state" "$tmp/home"
export HOME="$tmp/home"
# Small valid PNG fixture.
printf '%s' 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jRasAAAAASUVORK5CYII=' | base64 -d >"$tmp/root/photo.png"
while IFS= read -r line; do bus+=("$line"); done < <(dbus-daemon --session --fork --print-address=1 --print-pid=1)
test "${#bus[@]}" -eq 2
export DBUS_SESSION_BUS_ADDRESS="${bus[0]}" DBUS_SYSTEM_BUS_ADDRESS="${bus[0]}"
if [ "$mode" = portal ]; then
    python3 Tests/file_portal_mock.py "$tmp/root" >"$tmp/portal.log" 2>&1 &
    mock=$!
    for ((i=0; i<100; i++)); do
        if grep -q '^ready$' "$tmp/portal.log"; then break; fi
        if ! kill -0 "$mock" 2>/dev/null; then cat "$tmp/portal.log"; exit 1; fi
        sleep .05
    done
else
    export TKP_CHROMEOS_DEPLOYMENT=crostini TKP_TEST_GARCON_ROOT="$tmp/root"
    export TKP_CHROMEOS_GARCON="$tmp/garcon"
    cat >"$tmp/garcon" <<'INNER'
#!/bin/bash
for argument in "$@"; do
    case "$argument" in
        --url) exit 0 ;;
        --title=cancel) exit 0 ;;
        --title=deny) exit 1 ;;
    esac
done
printf 'file://%s\n' "$TKP_TEST_GARCON_ROOT"
INNER
    chmod +x "$tmp/garcon"
fi
dl=()
if [ "$(uname)" != Darwin ]; then dl=(-ldl); fi
${CC:-cc} -std=c11 -Wall -Wextra -Werror -Iinclude Loader/tkp_loader.c Tests/file_provider_tests.c -o "$tmp/test" "${dl[@]}"
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$tmp/test" "$library" "$tmp/state" "$mode"
