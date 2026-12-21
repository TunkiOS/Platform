#!/bin/bash
# Test Linux and the standalone SDL PAL using SDL's virtual video/audio devices,
# then check that the Linux core can be built independently and disabled.
set -eu
cd "$(dirname "$0")/.."
swift build --product TunkiPlatformLinux --traits Linux
bin=$(swift build --show-bin-path --traits Linux)
mkdir -p .build/linux-tests
case $(uname) in
    Darwin) suffix=dylib; dl=() ;;
    *) suffix=so; dl=(-ldl) ;;
esac
${CC:-cc} -Wall -Wextra -Werror -Iinclude $(pkg-config --cflags sdl3) \
    Loader/tkp_loader.c Tests/linux_tests.c -o .build/linux-tests/linux_tests \
    $(pkg-config --libs sdl3) ${dl[@]+"${dl[@]}"}
"${CC:-cc}" -Wall -Wextra -Werror -pthread -Iinclude $(pkg-config --cflags sdl3) \
    Loader/tkp_loader.c Tests/sdl_scenes_tests.c -o .build/linux-tests/sdl_scenes_tests \
    $(pkg-config --libs sdl3) ${dl[@]+"${dl[@]}"}
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/linux-tests/linux_tests "$bin/libTunkiPlatformLinux.$suffix" linux
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/linux-tests/sdl_scenes_tests "$bin/libTunkiPlatformLinux.$suffix"
if [ "$(uname)" = Linux ]; then
    Scripts/test-file-provider.sh "$bin/libTunkiPlatformLinux.$suffix" portal
    Scripts/test-dock-tile.sh "$bin/libTunkiPlatformLinux.$suffix"
fi
swift build --product TunkiPlatformSDL --traits SDL
bin=$(swift build --show-bin-path --traits SDL)
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/linux-tests/linux_tests "$bin/libTunkiPlatformSDL.$suffix" sdl
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/linux-tests/sdl_scenes_tests "$bin/libTunkiPlatformSDL.$suffix"
swift build --product TunkiPlatformLinux --traits LinuxCore
bin=$(swift build --show-bin-path --traits LinuxCore)
.build/linux-tests/linux_tests "$bin/libTunkiPlatformLinux.$suffix" headless
swift build --product TunkiPlatformLinux --disable-default-traits
bin=$(swift build --show-bin-path --disable-default-traits)
.build/linux-tests/linux_tests "$bin/libTunkiPlatformLinux.$suffix" disabled
# Leave the normal Linux product ready for subsequent use.
swift build --product TunkiPlatformLinux --traits Linux

# ChromeOS uses the same C ABI and SDL core, with a separate library and trait.
swift build --product TunkiPlatformChromeOS --traits ChromeOS
bin=$(swift build --show-bin-path --traits ChromeOS)
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/linux-tests/linux_tests "$bin/libTunkiPlatformChromeOS.$suffix" chromeos
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy .build/linux-tests/sdl_scenes_tests "$bin/libTunkiPlatformChromeOS.$suffix"
swift build --product TunkiPlatformChromeOS --disable-default-traits
bin=$(swift build --show-bin-path --disable-default-traits)
.build/linux-tests/linux_tests "$bin/libTunkiPlatformChromeOS.$suffix" disabled
swift build --product TunkiPlatformLinux --traits Linux,ChromeOS
swift build --product TunkiPlatformChromeOS --traits Linux,ChromeOS
