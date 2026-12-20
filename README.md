# Tunki Platform

The platform abstraction layer for Tunki OS: what the Tunki frameworks need
from the system under them (windows, input events, timers, the clipboard,
displays, text input, and optional services such as Bluetooth, Wi-Fi,
notifications and permissions) as one contract, so that each platform can
provide its own: Linux, Android, ChromeOS, PureDarwin, or a test double.

- `include/TKP.h` is the contract: a versioned table of C function pointers,
  returned by the one symbol a platform library exports,
  `TKPGetInterface`.
- `Posix/` is a platform library for systems with POSIX threads and clocks,
  built as a shared object (`libTunkiPlatform.so`, or `.dylib` on the Mac)
  for Linux, Android and ChromeOS. It is headless: a drawing backend
  replaces its window functions. Its `org.tunki.midi` extension runs on the
  ALSA sequencer, which it opens at run time (`Posix/tkp_midi_alsa.c`): where
  libasound or the sequencer is missing, as on the Mac, that extension is
  absent. Its `org.tunki.log` extension writes to the unified log on Apple
  systems, to the journal where systemd is present (opened at run time
  too) and to `syslog` otherwise (`Posix/tkp_log.c`).
- `Backend/` is the reusable SDL3 provider, built on the POSIX core.
  `Linux/` composes it with Linux-specific Swift DBus services.
- `Loader/` is a small host-side loader for programs not written in Swift.
- `Swift/` is the Swift side: a `Platform` protocol, and `CPlatform`, which
  loads a platform library by path and adapts its table to the protocol.
  Frameworks and tests use the protocol; a double implements it directly.
- `Tests/` has a C test that checks any implementation through its table,
  a test of the loader, compile-time layout checks, and a Swift test of the
  adapter over the real library.

MIT licensed. Written from scratch, from the documented behavior of POSIX
and the platforms' public interfaces.

    Scripts/test-platform.sh                                      # builds and tests for this machine
    TKP_TARGET=aarch64-linux-gnu TKP_SYSROOT=<sysroot> Scripts/build-platform.sh

## From Swift

The C types are declared so that Swift imports them as Swift would write
them: enumerations are open `enum`s with short case names (`TKPStatus.success`,
`TKPEventType.windowResized`), bit sets are `OptionSet`s
(`TKPModifierFlags.shift`), and string and number macros are constants. On
top of the imported types, `Swift/Overlay.swift` adds `PlatformError`,
conversions between the C geometry types and `CGPoint`, `CGSize` and
`CGRect`, `KeyModifiers`, and the event types the wrapper returns, so code
using the layer works in Swift types throughout.

## Extensions

Beyond the core (loop, timers, windows, clipboard, displays, text input), a
platform may offer capabilities by name through `extension(name, version)`,
each its own table and header, and null when it has none:

| Name | Header | For |
|---|---|---|
| `org.tunki.display` | `TKPDisplay.h` | Frame timing (a display link) and showing a frame; what the compositor under QuartzCore needs |
| `org.tunki.bluetooth` | `TKPBluetooth.h` | Scanning, connecting and GATT as a central, and advertising; what Core Bluetooth is built on |
| `org.tunki.storage` | `TKPStorage.h` | Small persistent values by domain and key: pairing keys, settings |
| `org.tunki.network` | `TKPNetwork.h` | A TCP listener and non-blocking streams on the event loop, and advertising a service on the local network |
| `org.tunki.wifi` | `TKPWiFi.h` | Interfaces, power, scanning, joining and the current network; what Core WLAN is built on |
| `org.tunki.windowing` | `TKPWindowing.h` | Window states, size limits, parents and popups, icons, cursors, pointer lock, typed clipboard data and drops |
| `org.tunki.desktop` | `TKPDesktop.h` | Notifications, appearance, power and idle, file and link dialogs, menus and status items, media keys and now playing |
| `org.tunki.secrets` | `TKPSecrets.h` | Small values the system keeps encrypted |
| `org.tunki.location` | `TKPLocation.h` | The device's position and the permission for it |
| `org.tunki.accessibility` | `TKPAccessibility.h` | An element tree for assistive technology, with its actions |
| `org.tunki.input` | `TKPInput.h` | Game controllers and motion and environment sensors |
| `org.tunki.audio` | `TKPAudio.h` | Output and input streams of sample frames, through a queue the loop fills (or a callback on the audio thread) |
| `org.tunki.log` | `TKPLog.h` | Writing messages, by level, subsystem and category, to the system's own log (the unified log, the journal, syslog); emit only, with no reading back |
| `org.tunki.midi` | `TKPMIDI.h` | The system's MIDI sources and destinations: receiving, sending, and endpoints a program creates for others to see; what Core MIDI is built on |
| `org.tunki.permissions` | `TKPPermissions.h` | One place to ask for, and learn the answer to, a permission such as location, Bluetooth or notifications |

Names are reverse-DNS so that a provider outside this project can add its
own without colliding with ones added here later.

`Swift/Capabilities.swift` has `DisplayProviding`, `WiFiProviding`,
`PlatformStorage` and `CPlatform.supports(_:)`, which answers for all the
names. `Swift/Bluetooth.swift` is the radio as objects with delegates
(`BluetoothCentral`, `BluetoothPeripheral`, services and characteristics),
the shape the system frameworks and portable contracts use, over the table's
request numbers. The table carries UUIDs as text; the Swift side turns them
into `BluetoothUUID` from the MIT-licensed `Bluetooth` package (the layer's one
dependency of the Swift consumer layer, re-exported), shortened so that `"180D"` and its 128-bit form are
equal. `Swift/Windowing.swift` and `Swift/Permissions.swift` wrap
those two extensions.

## Building

- **SwiftPM:** `Package.swift` has `CTKP` (the headers and the host
  loader), `TunkiPlatform` (the Swift layer) and `TunkiPlatformPOSIX` (the
  platform library, as a dynamic product), plus the opt-in `TunkiPlatformSDL` and `TunkiPlatformLinux`
  dynamic products. Use Swift 6.4 for the package with traits and the DBus dependency. `swift run tkp-swift-tests
  .build/debug/libTunkiPlatformPOSIX.dylib` runs the Swift tests against it.
- **CMake:** `CMakeLists.txt` builds `libTunkiPlatform.so` (or
  `.dylib`) as `TunkiPlatform::POSIX`, the loader as `TunkiPlatform::Loader`
  and the headers as `TunkiPlatform::Headers`; it installs them with a
  package config, so `find_package(TunkiPlatform)` works. Android and Linux
  targets use their usual toolchain files. CTest runs the C tests. `-DTKP_BUILD_SWIFT=ON` also builds the Swift layer (Ninja
  generator), using an installed `Bluetooth` package that
  `find_package(Bluetooth)` finds (`cmake/FindBluetooth.cmake`), or `-DTKP_FETCH_BLUETOOTH=ON` to fetch it.
- **Scripts:** `Scripts/build-platform.sh` is the shortest way to one library
  for one target, and `Scripts/test-platform.sh` runs every test and the ABI
  check.

## Linux backend

Build the Linux dynamic library with Swift 6.4 and SDL3 3.2 or newer
(`libsdl3-dev` and `pkgconf` on Debian Trixie).

```sh
swift build --product TunkiPlatformLinux --traits Linux
```

The output is `libTunkiPlatformLinux.so`. The existing `CPlatform` or
`TKPLibraryOpen` loads it by path, using the same C ABI as the POSIX library.

| Trait | Provider |
|---|---|
| `LinuxCore` | POSIX loop, timers, descriptor watches, storage, logging, ALSA MIDI when available and headless windows |
| `SDL` | Shared SDL3 native windows, display links and pixel presentation, keyboard, mouse, touch and IME events, clipboard text, sound streams and gamepads |
| `DBus` | LinuxCore plus PureSwift DBus (as in Perry), querying NetworkManager Wi-Fi state and power, desktop portal appearance and UPower battery status |
| `Linux` | LinuxCore, SDL and DBus |

All are opt-in. The SDL and DBus traits can be built independently. For Linux with SDL
and without DBus, use `--traits LinuxCore,SDL`. Without LinuxCore the Linux
library returns no interface. The POSIX product and Swift consumer work
without linking SDL3 or DBus.
The desktop and Wi-Fi tables currently expose subsets of their services.
Their other function pointers are null. The SDL window surface is an
`SDL_Window *` (`kTKPSurfaceSDL`), which a renderer can use directly. Native
video is pumped on the PAL thread, with an 8 ms maximum polling interval
while SDL is active. On Wayland, window positioning and activation are
subject to the compositor's policy.

### Shared SDL backend

Other platforms can load SDL on its own as `TunkiPlatformSDL`, with native
windows, event handling, audio, gamepads and the shared POSIX services, including logging and ALSA MIDI when available. This
provider has no DBus linkage. Linux uses the same underlying `TKPBackendCore` table and adds
system-specific services. The SDL library identifies itself as `sdl`.

```sh
swift build --product TunkiPlatformSDL --traits SDL
cmake -S . -B build -DTKP_BUILD_SDL=ON
cmake --build build --target TKPSDL
```

CMake exposes the shared provider as `TunkiPlatform::SDL`.

### Docker

The Dockerfile uses the Swift Debian image and installs the system SDL3
headers, runtime and build tools. It builds with the `Linux` trait. The
container's default command runs headless smoke tests for both providers
using SDL's dummy video and audio drivers, as well as the LinuxCore and
disabled trait configurations.

```sh
docker build -t tunki-platform-linux .
docker run --rm tunki-platform-linux
```

From a Linux desktop with the dependencies installed, `Scripts/test-linux.sh`
runs the same test. Actual Wi-Fi and desktop settings require the host's
NetworkManager, UPower and desktop portal services on their respective buses.

## The C contract's rules

`TKP.h` opens with them: every struct begins with its size, strings are
UTF-8, memory a callee returns is released with the table's `free`, one
thread calls everything but `wake`, `stop`, `postCallback` and `postEvent`,
members of an extension table may be null, a failure leaves the out
parameters alone, only fixed-width integers appear in layouts, times are
seconds as `double`, and a table only gains members at its end.
`Scripts/check-abi.sh` holds the headers to this: it compiles them as C11,
C99 without fixed-width enumerations, and C++17, with strict warnings, for
arm64, x86_64, armv7, i386 and riscv64 on Linux, Android and the Mac, and
checks the layout rules with static assertions. `TKPLoader.h` is a small
host-side loader for programs not written in Swift.

## Input

Keys are USB HID usage IDs from the keyboard page, naming the physical key
whatever the layout; text comes as separate text and composition events.
Touches, mice and pens are one pointer event with an identifier, a kind and
a button mask; moves are coalesced to the latest per pointer in a turn,
scrolls and locked-pointer motion are summed, and when a window loses the
focus every pointer in contact is cancelled first, with no key-up events
after it. `postEvent` queues an event from outside under the same rules.

Permissions are asked for in one place, `permissions`, not by each
extension; an extension that needs one returns `Unavailable` until it is
allowed.

## Where the windowing system and the buses go

Nothing above names Wayland, X11, SDL or D-Bus. A provider decides what
makes each part: one library may use SDL3 for windows, input, audio and game
controllers; another may speak Wayland directly; a third, for the Linux
desktop services, may speak the session bus (notifications, the desktop
portals, BlueZ, NetworkManager, the secret service, media players) and
provide `desktop`, `secrets`, `bluetooth`, `wifi`, `location` and
`accessibility` without owning any window. A loader that builds the table
asks each provider for the extensions it has and answers `extension` from
the union. The one thing a window system gives that is not a table member is
a connection a renderer needs beside a window's surface, which is
`nativeDisplay` in the core.

For a host that has a loop already, `pollDescriptor` and `nextDeadline` let
it poll the platform's descriptor with its own, and `watchDescriptor` lets
the platform's loop wait on the host's descriptors, so either loop can drive.

The core also has what any platform can give: a monotonic clock, entropy, a
log, a loop that can be run and stopped, and `postCallback`, the one safe
way for another thread to hand work to the loop's thread. `bluetooth`
includes the peripheral side (a published GATT table, with reads, writes and
subscriptions delivered to a handler), for accessories as well as clients.

## Why a C table and not Swift protocols

The library on the other side of the contract is not always built by the
same compiler or loaded by the same loader as the framework calling it: under
a Linux loader it is an ELF object beside Mach-O frameworks, on a device with
32-bit Arm or an architecture Swift never served it may be built by C
compilers only, and on PureDarwin it is Mach-O with Apple's runtime.

| | C function table | Swift protocols across the boundary |
|---|---|---|
| Needs a shared Swift runtime | No | Yes: metadata, witness tables and conformance records must agree between two builds, and the Linux and Darwin runtimes do not |
| Provider can be written in | C, Swift, anything | Swift of the same release |
| Calling convention across ELF and Mach-O | Plain C, one definition | Swift's own, which differs by target |
| Evolves | Struct size prefix, fields added at the end | Library evolution on both sides, or lockstep releases |
| Ergonomics | Raw | Good |

The table wins on every row that decides whether the contract can cross a
loader at all. What Swift is good for is the code that uses it, so the Swift
protocol sits on top of the table, inside the consumer: the frameworks see
`Platform`, never a function pointer, and a test double needs no library.

## Remaining capabilities

The Linux library offers SDL3 windowing, display, keyboard, mouse and touch events,
IME, audio and gamepads, plus the DBus-backed queries listed above. Bluetooth,
Wi-Fi scanning and joining, notifications, secrets, location, accessibility,
sensor readings, local network service advertising, advanced drag
and clipboard support still need providers. The headless POSIX library continues
to provide core, descriptor watching, display, storage, windowing records and
permissions. Wi-Fi has a protocol and still needs a Swift consumer adapter over
its table. Android and PureDarwin still need native providers.
