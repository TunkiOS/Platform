#!/bin/bash
# Darwin PAL trait combinations, using SDL's dummy video/audio devices.
set -eu
cd "$(dirname "$0")/.."
mkdir -p .build/darwin-tests
cc=${CC:-cc}
"$cc" -Wall -Wextra -Werror -Iinclude Tests/darwin_wifi_tests.c -o .build/darwin-tests/wifi
"$cc" -Wall -Wextra -Werror -fblocks -Iinclude Tests/darwin_bluetooth_tests.c -framework CoreFoundation -o .build/darwin-tests/bluetooth
.build/darwin-tests/bluetooth
.build/darwin-tests/wifi
"$cc" -Wall -Wextra -Werror -Iinclude Loader/tkp_loader.c Tests/darwin_tests.c -o .build/darwin-tests/core
"$cc" -Wall -Wextra -Werror -Iinclude -DEXPECT_WIFI -DEXPECT_BLUETOOTH -DEXPECT_DESKTOP -DEXPECT_SECRETS -DEXPECT_SDL -DEXPECT_FILES -DEXPECT_MEDIA \
    Loader/tkp_loader.c Tests/darwin_tests.c -o .build/darwin-tests/full
swift build --product TunkiPlatformDarwin --disable-default-traits
bin=$(swift build --show-bin-path --disable-default-traits)
.build/darwin-tests/core "$bin/libTunkiPlatformDarwin.dylib" disabled
swift build --product TunkiPlatformDarwin --traits DarwinCore
bin=$(swift build --show-bin-path --traits DarwinCore)
.build/darwin-tests/core "$bin/libTunkiPlatformDarwin.dylib"
for pair in DarwinWiFi:WIFI DarwinBluetooth:BLUETOOTH DarwinDesktop:DESKTOP DarwinSecrets:SECRETS DarwinSDL:SDL; do
    trait=${pair%%:*}
    feature=${pair##*:}
    "$cc" -Wall -Wextra -Werror -Iinclude "-DEXPECT_$feature" Loader/tkp_loader.c Tests/darwin_tests.c -o .build/darwin-tests/feature
    swift build --product TunkiPlatformDarwin --traits "$trait"
    bin=$(swift build --show-bin-path --traits "$trait")
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/darwin-tests/feature "$bin/libTunkiPlatformDarwin.dylib"
done
swift build --product TunkiPlatformDarwin --traits Darwin
bin=$(swift build --show-bin-path --traits Darwin)
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/darwin-tests/full "$bin/libTunkiPlatformDarwin.dylib"
"$cc" -Wall -Wextra -Werror -pthread -Iinclude $(pkg-config --cflags sdl3) \
    Loader/tkp_loader.c Tests/sdl_scenes_tests.c $(pkg-config --libs sdl3) -o .build/darwin-tests/sdl_scenes_tests
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/darwin-tests/sdl_scenes_tests "$bin/libTunkiPlatformDarwin.dylib"

# Exercise the platform-independent SQLite file catalog on the Darwin host.
swift run --traits MediaLibrary tkp-file-catalog-tests
