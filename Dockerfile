# Linux build and smoke-test environment, using Debian's packaged SDL3.
ARG SWIFT_IMAGE=swift:6.4.4-trixie
FROM ${SWIFT_IMAGE}

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
        ca-certificates git clang cmake ninja-build pkgconf libsdl3-dev dbus-daemon python3-dbus-next \
        libpng-dev libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libtagc0-dev \
        xvfb xwayland x11-xserver-utils xserver-xorg-core xserver-xorg-video-dummy weston sway mutter libglib2.0-bin libwayland-dev libxkbcommon-dev libxrandr-dev libx11-dev \
        libkscreen-dev libkscreen-bin qt6-wayland kwin-wayland \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN swift build --product TunkiPlatformLinux --traits Linux

CMD ["bash", "-c", "Scripts/test-linux.sh && Scripts/test-chromeos.sh && Scripts/test-sdl-desktop.sh && Scripts/test-wlr-monitor.sh && Scripts/test-mutter-monitor.sh && Scripts/test-kscreen-monitor.sh && SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy swift run --traits MediaJPEG,MediaPNG,MediaTags,SDL tkp-file-catalog-tests"]
