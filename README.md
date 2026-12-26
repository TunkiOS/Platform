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
  `Linux/` composes it with Linux-specific Swift D-Bus services, `ChromeOS/`
  uses Shill and ChromeOS services over the same Linux core, and `Darwin/`
  adds native Darwin services to the same C table.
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
| `org.tunki.metal` | `TKPMetal.h` | Device selection, libraries from source, resource and pipeline creation, command encoding, submission and completion |
| `org.tunki.monitors` | `TKPMonitors.h` | Stable monitor identities, immutable topology snapshots, modes, and supported global configuration |
| `org.tunki.scenes` | `TKPScenes.h` | Application scene lifecycle, interactive and presentation roles, and window membership |
| `org.tunki.bluetooth` | `TKPBluetooth.h` | Scanning, connecting and GATT as a central, and advertising; what Core Bluetooth is built on. Its optional `gattClient`, `gattServer` and `l2cap` tables add attribute instances and LE channels. Its optional `classic` table is classic Bluetooth: the controller, devices, inquiry, pairing, service records, and RFCOMM and L2CAP channels; what IOBluetooth is built on |
| `org.tunki.storage` | `TKPStorage.h` | Small persistent values by domain and key: pairing keys, settings |
| `org.tunki.network` | `TKPNetwork.h` | A TCP listener and non-blocking streams on the event loop, and advertising a service on the local network |
| `org.tunki.wifi` | `TKPWiFi.h` | Interfaces, power, scanning, joining and the current network; what Core WLAN is built on |
| `org.tunki.windowing` | `TKPWindowing.h` | Window states, size limits, parents and popups, icons, cursors, pointer lock, typed clipboard data and drops |
| `org.tunki.desktop` | `TKPDesktop.h` | Notifications, appearance, power and idle, file and link dialogs, menus and status items, media keys and now playing; the application's dock tile |
| `org.tunki.secrets` | `TKPSecrets.h` | Small values the system keeps encrypted |
| `org.tunki.location` | `TKPLocation.h` | The device's position and the permission for it |
| `org.tunki.accessibility` | `TKPAccessibility.h` | An element tree for assistive technology, with its actions |
| `org.tunki.input` | `TKPInput.h` | Game controllers and motion and environment sensors |
| `org.tunki.audio` | `TKPAudio.h` | Output and input streams of sample frames, through a queue the loop fills (or a callback on the audio thread) |
| `org.tunki.log` | `TKPLog.h` | Writing messages, by level, subsystem and category, to the system's own log (the unified log, the journal, syslog); emit only, with no reading back |
| `org.tunki.midi` | `TKPMIDI.h` | The system's MIDI sources and destinations: receiving, sending, and endpoints a program creates for others to see; what Core MIDI is built on |
| `org.tunki.permissions` | `TKPPermissions.h` | One place to ask for, and learn the answer to, a permission such as location, Bluetooth or notifications |
| `org.tunki.files` | `TKPFiles.h` | User-selected file access, native provider grants and directory operations |
| `org.tunki.media` | `TKPMedia.h` | Compressed media codecs, extractors and muxers |
| `org.tunki.media-library` | `TKPMediaLibrary.h` | Authorized photo, video and music discovery, collections and mutations |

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
equal. `Swift/BluetoothClassic.swift` is the same for the `classic` table
(`BluetoothClassic` and its delegate), with a completion for each request.
`Swift/Windowing.swift` and `Swift/Permissions.swift` wrap
those two extensions.

## Building

- **SwiftPM:** `Package.swift` has `CTKP` (the headers and the host
  loader), `TunkiPlatform` (the Swift layer) and `TunkiPlatformPOSIX` (the
  platform library, as a dynamic product), plus the opt-in `TunkiPlatformSDL`, `TunkiPlatformLinux`, `TunkiPlatformChromeOS` and
  `TunkiPlatformDarwin` and `TunkiPlatformAndroid` dynamic products. Use Swift 6.4 for the package with traits and the DBus dependency. `swift run tkp-swift-tests
  .build/debug/libTunkiPlatformPOSIX.dylib` runs the Swift tests against it.
- **CMake:** selects the provider for the target OS (Darwin, Linux, ChromeOS or Android),
  producing `libTunkiPlatform.so` or `libTunkiPlatform.dylib`. Provider Swift
  and C targets are linked into that single shared product. Install the library
  and CMake package configuration with `cmake --install`. System libraries,
  SDL3 remains a dependency of SDL-enabled builds. The Swift runtime remains a platform dependency. CTest runs the C tests.
  `-DTKP_PLATFORM=POSIX` selects the portable C provider explicitly.
  `-DTKP_BUILD_SWIFT=ON` additionally builds the Swift client layer (Ninja
  generator), using an installed `Bluetooth` package that
  `find_package(Bluetooth)` finds (`cmake/FindBluetooth.cmake`), or `-DTKP_FETCH_BLUETOOTH=ON` to fetch it.
- **Scripts:** `Scripts/build-platform.sh` is the shortest way to one library
  for one target, and `Scripts/test-platform.sh` runs every test and the ABI
  check.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build --prefix /path/to/install
```

In a consuming CMake project, set `CMAKE_PREFIX_PATH` to that installation
and link the provider using the same target on all supported systems.

```cmake
find_package(TunkiPlatform CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE TunkiPlatform::Platform)
```

`TunkiPlatform::Headers` provides the ABI headers, and `TunkiPlatform::Loader`
provides the optional dynamic loader. For Android cross-compilation, configure
with the NDK toolchain, API level 31 or newer, `ANDROID_ABI=arm64-v8a` or
`x86_64`, and a matching installed Swift SDK (`TKP_SWIFT_SDK`). Cross-compiled Linux builds
can specify `TKP_SWIFT_SDK` and `TKP_SWIFT_TRIPLE`.
When the cross toolchain limits package searches to its sysroot, set
`TunkiPlatform_DIR` to the installed `lib/cmake/TunkiPlatform` directory in
the consumer configuration.
`TKP_PROVIDER_TRAITS` selects the comma-separated SwiftPM backend traits for
Linux and Android when a smaller provider is needed. The default selects all
traits for that platform.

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
| `DBus` | LinuxCore plus PureSwift DBus (as in Perry), querying NetworkManager Wi-Fi state and power, BlueZ Bluetooth (LE and classic), desktop portal appearance, UPower battery status and the launcher entry of the dock tile |
| `Linux` | LinuxCore, SDL and DBus |

All are opt-in. The SDL and DBus traits can be built independently. For Linux with SDL
and without DBus, use `--traits LinuxCore,SDL`. Without LinuxCore the Linux
library returns no interface. The POSIX product and Swift consumer work
without linking SDL3 or DBus.
The desktop and Wi-Fi tables currently expose subsets of their services.
Their other function pointers are null.

The Linux desktop table carries the dock tile. Its badge and
attention requests go out as `Update` signals of Unity's
`com.canonical.Unity.LauncherEntry` on the session bus, which docks and
launchers such as Ubuntu's dock and Dash to Dock follow. The entry names the application as
`application://<id>.desktop`, where `<id>` is the name given to the windowing
extension's `setApplicationId`, or the process name before one is given, so
it should match the application's desktop file. The entry carries a count, so
only a badge that is a whole number is shown; any other label removes the
count and returns unsupported. Attention sets the entry's urgent flag: a
critical request lasts until it is cancelled, because the service cannot see
the application becoming active, and an informational one ends after two
seconds. The dock menu (`setMenu` with `kTKPMenuDock`) is exported on the
same connection as a `com.canonical.dbusmenu` object, named by the entry's
`quicklist`; a launcher's `AboutToShow` runs `dockMenuWillOpen` on the loop
before it answers, and a chosen item comes back through `menuItemChosen`.
Menus other than the dock's return unsupported. The launcher entry has no
field for a picture and no way to report a click on the icon, so
`setDockPicture` is null and `reopenRequested` is never called; a launcher
starts or activates the application through its desktop file instead.
`Scripts/test-dock-tile.sh` checks the signals and the menu against a
launcher on a private session bus. The SDL window surface is an
`SDL_Window *` (`kTKPSurfaceSDL`), which a renderer can use directly. Native
video is pumped on the PAL thread, with an 8 ms maximum polling interval
while SDL is active. On Wayland, window positioning and activation are
subject to the compositor's policy.

### Shared SDL backend

Other platforms can load SDL on its own as `TunkiPlatformSDL`, with native
windows, event handling, audio, gamepads and the shared POSIX services,
including logging and ALSA MIDI when available. This provider has no DBus
linkage. The Linux and Darwin providers use the same underlying
`TKPBackendCore` table and add system-specific services. The SDL library
identifies itself as `sdl`.

```sh
swift build --product TunkiPlatformSDL --traits SDL
cmake -S . -B build -DTKP_BUILD_SDL=ON
cmake --build build --target TKPSDL
```

CMake exposes the shared provider as `TunkiPlatform::SDL`.

### Docker

The Dockerfile uses the Swift Debian image and installs the system SDL3
headers, runtime and build tools. It builds with the `Linux` trait. The
container's default command runs the Linux, SDL and ChromeOS smoke tests
using SDL's dummy video and audio drivers, plus the LinuxCore and disabled
trait configurations and private D-Bus service fixtures.

```sh
docker build -t tunki-platform-linux .
docker run --rm tunki-platform-linux
```

From a Linux desktop with the dependencies installed, `Scripts/test-linux.sh`
runs the same test. Actual Wi-Fi and desktop settings require the host's
NetworkManager, UPower and desktop portal services on their respective buses.

### Linux file access and media library

The Linux trait includes the shared `MediaLibrary` and `FileAccess` traits.
File selection and URLs go through the XDG desktop portal when present; the
SDL3 file dialog is available when the portal is absent. Persistent grants
store the returned native path, subject to the document portal's own access
policy. The per-application SQLite catalog discovers XDG media directories
and user-selected roots. Additional JPEG thumbnail decoding is available
with `MediaJPEG` (for example `--traits Linux,MediaJPEG`).

## ChromeOS / openFyde backend

The ChromeOS backend targets the native host in openFyde and custom
ChromiumOS images. It shares `LinuxCore`, `SDL`, and `DBus` with the Linux
backend. Build with Swift 6.4 and SDL3:

```sh
swift build --product TunkiPlatformChromeOS --traits ChromeOS
```

For the canonical CMake product, configure the native image build with
`-DTKP_PLATFORM=ChromeOS` and its matching target SDK/triple.

Load `libTunkiPlatformChromeOS.so` with the same `CPlatform`/`TKPLibraryOpen`
ABI as the Linux library. The platform table identifies itself as `chromeos`.
Set `TKP_PLATFORM_LIBRARY` when launching Tunki framework applications.
Both platform libraries can be built using `--traits Linux,ChromeOS`.

| Capability | Debian / Buildroot | Native ChromeOS / openFyde |
|---|---|---|
| Loop, storage, entropy, logging | POSIX, journald or syslog | Same core; syslog when journald is absent, per-user writable storage |
| Windows, displays, input, clipboard | SDL3 (Wayland/X11/KMSDRM as packaged) | SDL3 using the host Ash/Exo Wayland compositor |
| Audio, MIDI | SDL3 with ALSA/PipeWire/PulseAudio; ALSA sequencer if present | SDL3 via the CRAS ALSA PCM plugin or another image-provided CRAS-compatible audio route; ALSA MIDI when available |
| Wi-Fi | NetworkManager where installed | Shill (`org.chromium.flimflam`), system bus |
| Bluetooth LE | BlueZ (`org.bluez`) | Floss (`org.chromium.bluetooth`) or shared BlueZ, selected at runtime |
| Classic Bluetooth | BlueZ and the kernel's Bluetooth sockets | Floss or shared BlueZ, selected at runtime |
| Power and sleep | UPower, desktops may provide inhibit APIs | powerd (`org.chromium.PowerManager`) supply protobuf and suspend signals |
| Desktop integration | Freedesktop desktop services | Use image-provided portal, notifications and screensaver services if available |
| Secrets, location, permissions | Optional services | Application-isolated Secret Service, GeoClue2 with OS authorization, and PAL permission state |

### Radio service behavior

Shill supports Wi-Fi interface enumeration, address, radio power, current
network, asynchronous scan and join, leave and link-change callbacks. Version 2
`joinWithMode` supports system joins; Shill does not provide the PAL's Android-style app-local network ownership or socket binding. Wi-Fi
power is technology-wide. Scans return Shill's visible service list, which
may aggregate access points sharing an SSID; new enterprise network profiles
require credentials beyond the PAL's SSID/passphrase ABI. Configured enterprise
networks can use saved credentials. Invalid UTF-8 SSIDs cannot be round-tripped
through the C string API.

The Bluetooth table uses Floss when its manager reports the stack enabled
and BlueZ when it reports it disabled or there is no manager. Neither
provider changes the system's selected Bluetooth stack. Both implement LE
scanning, central GATT and peripheral publication/advertising, including the version 2
asynchronous service-publication callback. BlueZ's
advertisements are reconstructed from the properties it exports; its
`StartNotify`/`StopNotify` server callbacks do not identify the subscribing
central. Floss exports raw advertisement data and per-peer subscription
information through the CCCD. Floss advertises the existing adapter name and
rejects a different requested name. The UUID-only PAL cannot resolve duplicate
characteristic UUIDs on a device; ambiguous operations fail. Long server reads
support offsets, and prepared/offset writes return errors because the UUID-only
calls have no transaction/offset contract. These are stack/ABI limitations to check
as part of hardware validation.

The table also has `gattClient`, `gattServer` and `l2cap`, which tell attributes
of one UUID apart and answer servers' requests later. Limits that follow from
BlueZ's D-Bus interface:

- A connection's signal strength is known only while a scan sees the device,
  and is 127 otherwise.
- BlueZ tells that notifications of a characteristic are wanted, and by whom,
  for the first central only. Another that wants them too isn't reported, but
  gets each value that is sent to the first. If the first leaves, nothing is
  known of the others until all have left.
- `notificationFinished` means that BlueZ has the value, also for an
  indication, whose confirmation it doesn't tie to a value.
- A central's write that begins after a value's start is refused, as BlueZ
  gives only the part. It puts a long write's parts together by itself.
- A service that includes others is registered together with them, so
  publishing or unpublishing it registers those anew.
- An error other than ATT's common ones reaches the central only from 0x80 to
  0x9F, and errors from a device are as exact as BlueZ's names for them.
- LE channels are the kernel's Bluetooth sockets, joined to a local socket pair
  that makes their packets a stream of bytes.

And from Floss's:

- Reads fetch the whole value, of which the part from the offset is given. A
  write that begins after a value's start is unsupported.
- Notifications are turned on by writing the characteristic's configuration
  descriptor, so one without it can't have them.
- A server's ATT error that Floss has no name for reaches the central as
  "unlikely error", among them those from 0x93 to 0xFC.
- Floss has no permission for an authorization. The program is asked about each
  request and can refuse it.
- A channel to a device that isn't paired is opened without requiring
  encryption, as requiring it would begin a pairing.

Classic Bluetooth uses BlueZ for the controller, devices, inquiry, pairing and
published records, and the kernel's Bluetooth sockets for channels and for
reading a device's records, which BlueZ doesn't give. It has a bus connection
of its own, so its discovery filter doesn't replace that of an LE scan.

- Only devices with a class of device are listed: BlueZ gives none for LE.
- The pairing agent answers only for pairings that the program begins. One that
  another device begins goes to the system's agent. Nothing is accepted
  without an answer from the program.
- BlueZ connects only to profiles it has. For another device, a service
  discovery channel is held open for as long as the connection is wanted.
- RFCOMM channel sizes are reported as 0, for unknown, and listening on an
  L2CAP PSM below 0x1001 needs a privileged program.

With Floss, classic Bluetooth goes through its adapter and socket manager. It
offers less than BlueZ, and these follow from its D-Bus interface:

- There are no L2CAP channels: Floss gives them as streams of bytes, in which
  the packets can't be told apart, so opening and listening are refused.
- Floss opens RFCOMM channels by service. For a number, the device's services
  are searched for the one that has it.
- A device's records are made of what Floss reads of them: service, RFCOMM
  channel or PSM, and name. Without a service, those that Floss knows the device
  to have are looked up. A search that fails can't be told from an empty one.
- A published record keeps its first service, RFCOMM channel and name. One
  without an RFCOMM channel is refused.
- Only devices with a profile that Floss has can be connected to by themselves.
- Floss accepts a pairing with nothing to compare by itself, if this computer
  began it. It tells every program of the other requests, so the system's own
  window may ask as well.

### Image integration

In an openFyde board overlay, package the native library with a Swift runtime
and SDL3 built against the target ChromiumOS SDK/sysroot. Build for the
board's architecture and verify the target glibc and dynamic linker. Use a
writable per-user `HOME`/`XDG_DATA_HOME` in the native session. The library
connects to the host system bus and, when configured, the session bus. Run it
with an image-provisioned identity whose D-Bus policy permits the Shill and
powerd methods, BlueZ or Floss operations, and directed Floss callback
interfaces. Consult the board's existing policies instead of granting generic
system-bus privileges. Configure Wayland's session socket access for that
identity. A Crostini guest can use the Linux backend or the ChromeOS file provider with `-DTKP_CHROMEOS_DEPLOYMENT=Crostini` from CMake (or the
`ChromeOSCrostini` SwiftPM trait). The host URL broker is only used in native mode.

CRAS owns the host audio hardware. R132 includes `cras/src/alsa_plugin/pcm_cras.c`
and `ctl_cras.c`; build/install these plugins and configure the ALSA default
PCM to use CRAS for SDL audio. Verify playback and capture on the target board;
SDL's dummy test drivers do not validate the CRAS path. Use a Wayland-enabled
SDL3 build with the image's supported GPU/EGL libraries.

The files extension opens native paths and file URLs using the caller's
file-system permissions (including Fusebox and document portal paths). The
ChromeOS trait enables the shared persistent file grants and media catalog.
Native mode uses the XDG/SDL picker and may use the authorized Ash URL broker;
Crostini uses portals and its visible shared filesystem, with the installed
Garcon client as the authorized Files app and host URL bridge when portals
are absent. Select individual
Fusebox volumes for indexing. Media codecs and the separate TCP/mDNS
extension require additional providers and are currently unavailable.

Optional desktop functionality uses the freedesktop services that the image
provides. A portal with Settings, FileChooser and OpenURI supports appearance
and dialogs; notification and screensaver services enable their corresponding
operations. Sleep inhibition is unsupported through the screensaver API
because powerd's policy is owned by the host session. Ash-specific global
menus, status area and accessibility are unavailable unless a compatible
service exists in the image.

For location, install/configure GeoClue2 with an actual location provider and
set `TKP_CHROMEOS_DESKTOP_ID` to the application's permitted desktop ID. The
permissions extension must authorize location before updates start. Shill's
radio observations are not location fixes. For secrets, point
`TKP_CHROMEOS_SECRET_SERVICE` at the well-known bus name of an authenticated,
application-isolated Secret Service instance with encrypted storage (for
example, protected by a per-user Chaps token). A shared, unrestricted keyring
would not satisfy the PAL's application isolation contract. Set
`TKP_CHROMEOS_DESKTOP_ID` as its stable application identifier. The secret
extension remains absent without this configuration; locked stores requiring
interactive prompts return unavailable.

References for matching the supported release:

- [Shill R132 D-Bus APIs](https://chromium.googlesource.com/chromiumos/platform2/+/release-R132-16093.B/shill/doc/)
- [Floss R132 bus policy](https://chromium.googlesource.com/chromiumos/overlays/chromiumos-overlay/+/release-R132-16093.B/net-wireless/floss/files/dbus/org.chromium.bluetooth.conf)
- [BlueZ GATT API](https://bluez.readthedocs.io/en/latest/gatt-api/)
- [CRAS R132 ALSA plugin](https://chromium.googlesource.com/chromiumos/third_party/adhd/+/release-R132-16093.B/cras/src/alsa_plugin/)
- [openFyde build guides](https://github.com/openFyde/getting-started)

### Tests

`Scripts/test-chromeos.sh` uses a private D-Bus daemon and `python3-dbus-next`
to exercise Shill, powerd, both Bluetooth transports, Secret Service and
permission-gated GeoClue updates through the C ABI. It also runs
`tkp-bluetooth-tests`, for service records, discovery and attribute instances. Kernel Bluetooth
sockets, and pairing with a real device, are not covered: they need a radio.
The Docker test environment installs these dependencies. Real openFyde
hardware is still needed to verify radio firmware, service versions, bus
policies, SDL/Exo graphics and CRAS capture/playback.

## Darwin backend

The Darwin provider targets PureDarwin's native services without linking the
AppKit, CoreWLAN or CoreBluetooth frameworks that Tunki itself implements.
The graphical provider connects directly to the Wayland compositor used by
[PureDarwin's Argon desktop](https://puredarwin.org/handbook/frameworks/display.html).
It uses libwayland-client and xkbcommon for monitor discovery, native surfaces,
window management and keyboard, pointer and touch events. Build the headless
development configuration with SwiftPM:

```sh
swift build --product TunkiPlatformDarwin --traits Darwin
```

The resulting `libTunkiPlatformDarwin.dylib` exports `TKPGetInterface` and
identifies itself as `darwin`. Select traits individually to suit the
services and development headers available on the target.

| Trait | Provider |
|---|---|
| `DarwinCore` | POSIX event loop, timers, descriptor watches, storage and headless windows |
| `DarwinWayland` | Direct Wayland windows, displays, presentation surfaces and input |
| `DarwinWiFi` | Interface discovery, power, hardware address, scanning, joining open/WPA2-Personal networks and link monitoring through IO80211Family |
| `DarwinBluetooth` | Controller state, BLE central and peripheral GATT, scanning and advertising, and classic Bluetooth, through `org.pureswift.bluetoothd` XPC |
| `DarwinDesktop` | Global CFPreferences appearance, IOKit power assertions and battery state |
| `DarwinSecrets` | Generic passwords in Keychain via Security |
| `Darwin` | Core, native system services and media library (enable DarwinWayland separately for graphical builds) |

Without a Darwin trait, the Darwin product returns no interface. Each native
service trait also enables DarwinCore. On a PureDarwin system with the Wayland
development libraries installed, use `swift build --product TunkiPlatformDarwin
--traits Darwin,DarwinWayland`. The C provider can also be built using the
PureDarwin SDK and CMake:

```sh
cmake -S . -B build -DTKP_BUILD_DARWIN=ON -DTKP_DARWIN_WAYLAND=ON
cmake --build build --target TKPDarwin
```

When configuring on Darwin with `WAYLAND_DISPLAY` set, CMake enables
`TKP_DARWIN_WAYLAND` by default. Set it to OFF for headless development.
Graphical builds need Wayland and xkbcommon development headers and libraries.
The CMake options
`TKP_DARWIN_WIFI`, `TKP_DARWIN_BLUETOOTH`, `TKP_DARWIN_DESKTOP` and
`TKP_DARWIN_SECRETS` select the native services; all four default to ON when
building Darwin. `TunkiPlatform::Darwin` is the corresponding CMake target.

PureDarwin currently exposes Wi-Fi through its [IO80211Family ABI](https://github.com/PureDarwin/PureDarwin/blob/5a6063e44899297b280ae8909bf5971343e716db/src/Kernel/Extensions/IO80211Family/apple80211_ioctl.h),
used by [its Wi-Fi utility](https://github.com/PureDarwin/PureDarwin/blob/5a6063e44899297b280ae8909bf5971343e716db/src/Userspace/wifiutil/pdwifi.c).
The provider follows that ABI and publishes the system's Wi-Fi change
notification. Scan and association results are reported on the PAL event
loop. The ABI is specific to PureDarwin, so a stock macOS driver need not
answer these requests. Authentication of the current network is obtained
from the scanned entry for its BSSID when available.

The Darwin provider opens a persistent session with the versioned `bluetoothd`
XPC service. It passes raw advertising data and service filters to clients,
maintains per-connection service and characteristic handles, discovers CCCDs,
and routes GATT reads, writes, notifications and disconnects to the event loop.
The peripheral interface publishes dynamic services with read/write callbacks,
subscriptions and advertising. Publication has an asynchronous completion callback. The Bluetooth interface
includes optional instance-aware GATT client and server tables.
The client reports instance IDs scoped to the connection and attribute database,
including included services and descriptors, and reports asynchronous
notification registration results and native ATT errors. The server accepts
individually registered services with local instance IDs, descriptors,
permissions and included services. Remote requests are delivered asynchronously
and answered by transaction ID, and notifications target subscribed centrals.
Providers that do not offer instance-aware operations can use the UUID-based interface. Older system images continue to support privileged status and unfiltered
discovery through the `org.puredarwin.bluetoothd` service and its line-based
command interface.

Classic Bluetooth has an XPC session of its own, so its handler and the Low
Energy ones don't end each other's work. It needs a `bluetoothd` that has the
Classic requests; with an older one, or without a controller, every call says
that it is unavailable.

- The daemon lets only programs that run as root pair, change the controller's
  power, name or discoverability, and see every paired device. Others get
  `kTKPStatusPermissionDenied`, and see the devices that they use.
- What a program asks for lasts until its handler is removed: channels,
  listening, published records, an inquiry and discoverability. It also ends
  if the daemon or the controller goes away, which `controllerChanged` tells.
- The handler answers only for pairings that the program begins.
- An RFCOMM channel is a stream socket. An L2CAP channel is a datagram socket,
  as Darwin's local sockets have no packets with an end of file. Once such a
  channel is closed, reading fails with `ECONNRESET`; a full one gives
  `ENOBUFS`, and a packet that is too large for the device `EMSGSIZE`. Empty
  packets from the device are left out.

Desktop notifications, the remaining desktop services, location, accessibility
and MIDI on Darwin still require providers. The Darwin desktop table leaves the
dock tile's members null: on a Mac the dock tile is
AppKit's, which this provider does not link. Services missing from the SDK or
system daemon can be left disabled. On macOS, `Scripts/test-darwin.sh` checks
trait gating, the loader, timers, headless surfaces and service validation.
An emulated IO80211Family interface exercises Wi-Fi wire records, WPA2 key
derivation, scan and association completions, timeouts, and link changes.
A mock Bluetooth service verifies the legacy discovery protocol and versioned XPC interactions for both GATT roles, MTU, notifications and dynamic service publication, including duplicate UUIDs, descriptor operations and deferred server responses. A second one does the same for classic Bluetooth. Real radio operations need a PureDarwin machine with supported hardware.

### PureDarwin file access and media library

The Darwin trait includes the shared Swift file provider and per-application
SQLite media catalog. Use the CMake options `TKP_DARWIN_FILE_ACCESS` and
`TKP_DARWIN_MEDIA_LIBRARY` to control file access and indexing independently.
The canonical Darwin product includes Swift and C implementation targets;
disable file access to use the C-only provider. The catalog uses POSIX media directories and
explicit roots, without importing the proprietary media frameworks.

## Android backend

The Android PAL targets ordinary Activity-based apps on Android 12 (API 31)
and newer, for ARM64 and x86-64. Native Activities and SurfaceViews provide
geometry, windows and input, returning an `ANativeWindow *` as
`kTKPSurfaceAndroid`. SwiftJava calls the Android framework and the Java host
owns framework callbacks. Android Native provides the shared application
context and hardware sensor discovery. AAudio handles PCM streams, and the
NDK MediaCodec, MediaExtractor and MediaMuxer APIs provide compressed media.

```sh
cmake -S . -B build-android -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=31 \
  -DTKP_SWIFT_SDK=swift-6.4.4-RELEASE_android
cmake --build build-android
```

The output is `build-android/libTunkiPlatform.so`. Package the Android host
Java sources and manifest from `Android/Host`, the Swift Android runtime
libraries and the NDK shared C++ runtime in the application. Export
`int TKPApplicationMain(int argc, char **argv)` from `libmain.so` and subclass
`PALActivity` as the application's Activity. Override `applicationLibrary()`
and `applicationEntryPoint()` for custom names. Initialize and pump the PAL
from the application's PAL thread; the Android host owns the main Looper.

For SwiftPM development, `Scripts/build-android.sh` uses the installed Android
Swift SDK and produces `libTunkiPlatformAndroid.so`. Set `ANDROID_NDK_HOME`. The script isolates the Android dependency graph and accepts
`TKP_ANDROID_TRAITS`, a comma-separated list of the following traits.

| Trait | Provider |
|---|---|
| `AndroidCore` | Native Activity lifecycle, multiple windows and monitors, input, loop, storage, logging, permissions |
| `AndroidWiFi` | Wi-Fi status, scans, system-approved and app-local joins |
| `AndroidBluetooth` | BLE central and peripheral operations, GATT publication and advertising, attribute instances and LE channels; classic inquiry, pairing, services and RFCOMM |
| `AndroidMedia` | Native AAudio PCM streams, MediaCodec, MediaExtractor, MediaMuxer |
| `AndroidServices` | Sensors, location, NSD and TCP, document URIs, encrypted secrets, notifications, appearance, power, accessibility and MIDI |
| `AndroidFiles` | Native SAF pickers, persistable URI grants and document operations |
| `AndroidLibrary` | Native MediaStore catalog, Photo Picker, metadata, thumbnails and collections |
| `Android` | All of the above |

The Wi-Fi v2 table includes explicit join modes and allows binding a socket to
an app-local network. System association requires user approval, and ordinary
apps cannot toggle the Wi-Fi radio. BLE operations depend on the device and
runtime grants. Android Native 2.1.2 supports the official Swift 6.4.4 SDK and NDK r30. Document pickers return content URIs, opened through
`TKPFilesInterface`; the caller owns the returned descriptor. Desktop-wide menu
bars and tray icons, privileged system controls, and protected media are not
available through this provider.
NSD TXT records on Android versions before API 37 support UTF-8 text values;
arbitrary binary values return unsupported.

The Bluetooth table also has `gattClient`, `gattServer` and `l2cap`, which tell
attributes of one UUID apart and answer centrals' requests later. These limits
follow from Android's public API:

- A device's value is read whole, and the part from the offset is given. A write
  to a device begins at the value's start: another offset is unsupported.
- Android reports errors of its own as numbers from 0x80, where a device's own
  errors are too. The two can't be told apart.
- `kTKPGATTAttributeAuthorized` has no counterpart, and changes nothing: the
  program is asked about each request to an attribute without a fixed value.
- `notificationFinished` means that Android sent the value, and it sends one at
  a time.
- A channel that the program opens is encrypted only if the device is paired.
  Android would otherwise pair with it first.
- A channel's bytes pass through a local socket pair, as for RFCOMM.

With a `gattClient` handler set, a connection asks for the largest MTU, which
Android leaves to the app.

Classic Bluetooth uses Android's public API only, which leaves an app less than
other platforms do. `TKPBluetoothClassicInterface` members that it has no way to
do are null.

- An app can't switch the radio, end a connection, or cancel or forget a pairing.
  Android asks the user about each pairing in a window of its own.
- RFCOMM channels are opened by service, as Android takes no channel numbers.
  There are no L2CAP channels. A channel's bytes pass through a local socket
  pair, as a `BluetoothSocket` doesn't give its descriptor.
- A device's records say only which services it has, without their channels.
- To accept channels, listen on a number and publish a record that has it; the
  order doesn't matter. The number is the app's own: Android chooses the one that
  other devices see, and puts it in the record it publishes, which keeps the first
  service and the name. These channels always need pairing and encryption.
- Connecting to a device asks for its services, which is what makes Android
  connect. Android ends the connection when no channel uses it.
- A device is shown as connected if it connected while a handler was set.
- The controller's address and class aren't known. Android asks the user before
  other devices may find it, and ends that after two minutes. The call succeeds
  once the user is asked, and `controllerChanged` tells if it happens.
- Inquiries need the Bluetooth scan permission, and location for their results.

`Scripts/test-android.sh` builds a standalone smoke APK from the canonical
CMake PAL. Set `ANDROID_HOME`, `JAVA_HOME`,
`SWIFT_ANDROID_RUNTIME`, and `TKP_ANDROID_LIBRARY` in addition to the NDK and SDK paths above. With `--device`, it installs and launches the test app on the
selected adb device. The `TKPSmoke` logcat tag reports the outcome including
window creation, secondary display detachment and reattachment, storage, PCM output and an AAC codec/muxer/extractor roundtrip.

## File and media library contracts

Request `kTKPFilesVersion` for the file interface and inspect the returned
table's size and optional members before using grants and operations. The
media library has its own optional extension, `kTKPMediaLibraryExtension`.

Start a session with an application identity and its private storage path.
The provider returns opaque grants and item references. Retain an eligible
grant to reopen files across sessions. A catalog identifier identifies an
asset within an application catalog. Opening an asset or a reference checks
current access and returns an owned descriptor with its byte range. A path,
URL or identifier alone does not convey authorization to a grant-aware caller.
An absent member or capability signals optional functionality.

Requests have caller-chosen IDs unique among outstanding requests in one
session. A successful submission copies its inputs and delivers one terminal
completion on the event-pump thread, including cancellation and permission
outcomes. A failed submission has no callback. Reply data stays valid during
the callback. The consumer closes an opened descriptor with `close()`. Stop
accepts no further submissions until the session starts again, and cancels
outstanding work; continue pumping events until accepted requests complete.
Queries use opaque pagination cursors and report a stale result if the
catalog or access scope changed. An access failure must not expose cached
asset information. Provider and item capability flags describe the supported
operations; permissions and consent are evaluated when each operation runs.

The shared filesystem provider enables `FileAccess` and the SQLite-backed
catalog enables `MediaLibrary` (which includes `FileAccess`). `MediaJPEG`
adds the PureSwift JPEG thumbnail decoder for bounded image previews.
`MediaPNG` adds PNG decoding, `MediaFFmpeg` adds audio/video tags, duration,
dimensions, cover art and video thumbnails, and `MediaTags` adds atomic audio
tag editing through TagLib. These optional providers link only when selected.
The SQLite and Swift JPEG implementation targets use automatic library products;
the C libraries are supplied by the selected target toolchain or system image.
The shared indexer updates on inotify/kqueue hints and periodically reconciles
the filesystem.
Build the shared catalog smoke test with
`swift run --traits MediaLibrary tkp-file-catalog-tests`. With the optional
C libraries installed, use `--traits MediaJPEG,MediaPNG,MediaTags` to exercise
metadata and thumbnail providers too.

## Metal devices

Use `extension(kTKPMetalExtension, kTKPMetalVersion)` to obtain the
`TKPMetalInterface`. Check the returned size and version before calling
`openDevice`. Index zero requests the default device. The extension can
exist on a machine with no usable driver, in which case opening the device
returns an error.

Darwin looks for `TKPMetalOpenDevice` in
`/usr/lib/libTKPMetalNative.dylib` and then
`/usr/lib/libTKPMetalAirJITD.dylib`. Other POSIX hosts load
`libmetal2vulkan.so` and require ABI 11. Driver libraries are discovered
once per process. The PAL chooses the provider when opening each device.
Use that device's operations and capabilities for all its children. A null
function pointer means unsupported. A failed command stays on its original
device and is never replayed.

Each returned resource has a matching release. Ending an encoder consumes
it even if the operation fails. Release an encoder directly only when
discarding it. Free provider error messages with `string_free`, finish
pending callbacks and release child resources before releasing the device.
Keep the PAL loaded throughout.

`newLibraryWithSource`, which the interface has where its `size` covers it,
makes a library from Metal Shading Language source, for the operations of the
device it is given. It compiles on the calling thread. `TKPMetalCompileOptions`
has macros, safe math, and a directory in which to keep compiled sources;
without one, every call compiles again. Free its message with `freeMessage`,
not `string_free`.

On Darwin a provider library may export `TKPMetalNewLibraryWithSource` for its
own devices, and source is unsupported for those of a provider without it.
Elsewhere the PAL opens `libTKPMetalCompiler.so` the first time a program passes
source, and source is unsupported without that library. Build it with
`swift build --product TKPMetalCompiler` or `-DTKP_BUILD_METAL_COMPILER=ON`. It
turns the source into C++ over its own version of Metal's standard library, and
runs a stock clang (17 or later: `TKP_METAL_CLANG`, else the first on `PATH`) as
a separate program, so no LLVM is linked in. Without a clang the status is
`kTKPStatusUnavailable`. Its source is in `Metal/Compiler`, adapted from
Perry's; `Scripts/test-metal-compiler.sh` tests it.

It takes vertex, fragment and kernel functions with buffers, textures, samplers,
argument buffers, threadgroup memory and atomics. A source with function
constants, arrays of textures as arguments, imageblocks, mesh functions,
tessellation, ray tracing, visible functions, indirect command buffers or
tensors is refused with `kTKPStatusInvalid` and a message that names it. With
`TKP_METAL_KEEP` set, the files of each step stay in `TMPDIR`.

Run `ctest -R tkp_metal_tests` in a configured CMake test build for the
selection and failure tests. Run `./tkp_metal_tests live` with a provider
installed for the 4096-byte blit check and, off Darwin, a kernel compiled from source. The [driver build and hardware
checks](https://github.com/TunkiOS/drivers) cover the Temple pipelines.

## Monitors, scenes and windows

The three capabilities are independent. Query a monitor snapshot through
`org.tunki.monitors` and destroy that snapshot with the same interface.
Monitor and mode identifiers are scoped to the connection and provider session;
re-query after `kTKPEventDisplaysChanged`. Snapshot revisions guard configuration
requests, including validation, temporary application, explicit confirmation,
rollback and persistent application. The provider advertises the operations
it can authorize and reports the actual topology in each accepted reply.

A scene is a logical lifecycle container for zero or more independent windows.
`org.tunki.scenes` creates interactive and presentation scenes, assigns monitors
and enumerates related windows. The default interactive scene owns windows
created through the original core table. Presentation scenes can remain
detached with their window identities intact. Version 1 of `org.tunki.windowing`
adds scene-aware creation, window identity, placement and surface lifecycle.
The new table members are optional and checked through the table size.

Creation and placement requests return an acceptance status followed by a
completion inside `pumpEvents`. A successful scene-aware creation returns a
logical handle immediately. Readiness and native surface availability are
separate. An acquired native surface lease identifies a specific generation.
A renderer invalidation callback must stop use of that generation, release
its lease and return without waiting for the event pump or the UI thread.
A renderer may release on another thread while the callback is executing.
Keep the callback context alive until any concurrent invalidation has returned.
Other notifications run inside the event pump. Stopping a scene or window
handler abandons its notifications; the accepted operations may still finish.

Linux, ChromeOS (native and Crostini) and the standalone SDL provider share the SDL desktop implementation. The SDL trait supplies native
monitor enumeration, current and fullscreen modes, display hotplug, multiple
independently renderable windows and scene membership. Legacy indexed displays
are backed by the same snapshot. The display's connection ID survives mode and
geometry changes; mode IDs are refreshed when the topology revision changes.
A disconnected display's ID and frame links are invalidated even when SDL later
reports the same native display ID.

Interactive windows report actual compositor placement. On X11, window
position and monitor placement are requests subject to the window manager.
Wayland exposes placement through compositor policy and supports fullscreen
output selection for presentation windows. Arbitrary toplevel positioning is
unavailable there, and the compositor can restrict simultaneous fullscreen
visibility on one output. An interactive scene spanning several outputs reports its
focused window's monitor or zero if the scene has no single actual monitor.
Presentation scenes have a dedicated noninteractive output. Removing that
output invalidates their native surfaces, cancels active pointers, and keeps
their logical scene and window handles. Assign the scene to a connected monitor
to create fresh native surface generations.

SDL supplies each window's native SDL_Window handle and independent software
pixel presentation. Display links use estimated timing from the monitor's
reported refresh rate. Window-local mode preferences select an SDL fullscreen
mode and the monitor snapshot reports the mode actually applied. System-wide
configuration is a separate capability. Linux and ChromeOS guest X11
sessions can enable the native RandR provider with the SwiftPM `XRandR`
trait or CMake `TKP_XRANDR=ON`. It enumerates connected outputs including
disabled outputs, validates CRTC and mode assignments and supports live
mode, position, rotation, primary, enable and hardware clone changes
where supported by the X server. Temporary configurations return a token
and roll back on timeout, explicit rollback or PAL shutdown if the applied
topology still matches. Confirmation retains the current X session layout.
RandR alone has no persistent desktop settings service. Per-output logical
scaling is unavailable through this provider; existing nontrivial CRTC
transforms and panning are read-only. Xwayland RandR describes the
compositor-visible desktop and offers discovery only. SDL omits fields such
as mirroring and connector type when its public API does not supply them.

On Wayland compositors that advertise `zwlr_output_manager_v1`, enable
the `WaylandOutputManagement` SwiftPM trait or `TKP_WLR=ON` in CMake.
The same native protocol serves SDL and the direct PureDarwin Wayland
provider. It exposes connected and disabled heads, modes, positions,
fractional scales and transformations. Validation uses the compositor's
test request. Temporary apply, confirmation and rollback preserve the
compositor session configuration. The protocol has no primary-output,
explicit mirroring or persistent configuration request.

On GNOME, enable `MutterDisplayConfig` or CMake `TKP_MUTTER=ON`. It
uses PureSwift/DBus and Mutter's configuration serial, physical and
logical outputs, supported scales and current mode. Validation invokes
the native verify method, temporary changes use the native temporary
method and PAL rollback deadline, and persistent requests use Mutter's
persistent method subject to its confirmation and administrative policy.
The PAL observes actual state through display events and periodic
queries. Disallowed requests report policy denial. GNOME X11 sessions with
both the RandR and Mutter traits select the desktop service when its outputs
match the active X server, preserving RandR identities and supporting native
persistence. Other X11 sessions retain the RandR provider.

On KDE Plasma Wayland, enable `KScreenMonitorConfiguration` or CMake
`TKP_KSCREEN=ON`. It requires Qt 6 and KF6Screen 6.3 or newer and uses the
public KScreen API under the active KWin session. It reports and validates
native modes, layout, scale, rotation, primary output, enable and native desktop
mirroring where KWin permits these operations. Plasma 6.3 represents a
mirrored desktop through overlapping logical output bounds. Different aspect
ratios display a centered subset of the source desktop. KWin stores successful changes, so the PAL supports
explicit persistent requests and validation. Temporary and rollback operations
are unavailable through this API.

Native ChromeOS applications can discover the displays their host exposes.
Ash does not provide ordinary native processes a global topology configuration
service; Crostini can use an authorized guest compositor's configuration
interface when one is present. The PAL does not take ownership of the host's
display hardware.

Argon's current neuswc output-management implementation supports native mode
changes, while position, scale, rotation and output disabling remain under
compositor control. The PAL exposes its supported mode operations in Argon
and checks the actual topology after applying changes.

The direct Wayland provider for PureDarwin uses its own wl_display, wl_output,
xdg-shell and xdg-output objects, with wl_surface render handles and wl_shm
software presentation. It follows compositor placement policy and observes
output hotplug. Display links use estimated refresh timing. The POSIX provider,
including headless DarwinCore builds, retains its synthetic monitor, virtual
scenes and windows and read-only topology.

Android reflects DisplayManager topology and display modes. Interactive
toplevel windows use Activities, including secondary-display launches where
the system permits them. Child windows use independent surfaces in the
Activity host. Presentation scenes use Android Presentation windows bound to
a selected display. On display loss, the presentation scene detaches and can
be explicitly assigned to another monitor, preserving the logical handles.
Resizable Activities respond to native freeform, desktop and ChromeOS ARC
layout changes. The system controls top-level sizing and placement;
window-local mode requests are preferences. Standard applications cannot
make global display configuration transactions.

Linux CI runs the scene tests against SDL's dummy video driver, an Xorg dummy
server with two RandR outputs and nested Weston with two Wayland outputs. The
tests inject SDL display connection events to exercise ID reuse and surface
invalidation. The direct Wayland provider is tested on two nested Weston outputs as well.
Native configuration fixtures additionally run two-output Sway, headless
Mutter under Wayland and X11 (including administrative policy denial), and
virtual KWin with an isolated persistent configuration. Nested Xwayland is
covered as a discovery-only environment. Hardware display connections and ChromeOS
host-specific compositor behavior can be exercised using the same test executable.

Linux and ChromeOS Swift provider images remain resident for the process
lifetime after a host closes a loader handle, because Swift runtime metadata
and libdispatch workers can outlive a PAL session. Call `shutdown` before
closing the handle to release PAL-owned services, windows and transactions.

## The C contract's rules

`TKP.h` opens with them: every struct begins with its size, strings are
UTF-8, memory a callee returns is released with the table's `free`, one
thread calls everything but `wake`, `stop`, `postCallback`, `postEvent`, and the surface lease acquire/release functions,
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
and clipboard support still need providers on Linux. The headless POSIX library continues
to provide core, descriptor watching, display, storage, windowing records and
permissions. Wi-Fi has a protocol and still needs a Swift consumer adapter over
its table.
