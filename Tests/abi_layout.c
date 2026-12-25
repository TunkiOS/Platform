/* Compile-time checks of the contract's layout rules; built for every
 * target by Scripts/check-abi.sh, and not run. */
#include "TKP.h"
#include "TKPAccessibility.h"
#include "TKPAudio.h"
#include "TKPBluetooth.h"
#include "TKPDesktop.h"
#include "TKPDisplay.h"
#include "TKPMetal.h"
#include "TKPMonitors.h"
#include "TKPScenes.h"
#include "TKPInput.h"
#include "TKPLoader.h"
#include "TKPLocation.h"
#include "TKPLog.h"
#include "TKPFiles.h"
#include "TKPMedia.h"
#include "TKPMediaLibrary.h"
#include "TKPNetwork.h"
#include "TKPPermissions.h"
#include "TKPSecrets.h"
#include "TKPStorage.h"
#include "TKPMIDI.h"
#include "TKPWiFi.h"
#include "TKPWindowing.h"

#include <stddef.h>

/* Enumerations and bit sets have the width they were declared with, whatever the compiler's default. */
_Static_assert(sizeof(TKPStatus) == 4 && sizeof(TKPEventType) == 4 && sizeof(TKPPointerPhase) == 4, "core enumerations are 32 bits");
_Static_assert(sizeof(TKPModifierFlags) == 4 && sizeof(TKPPointerButtons) == 4 && sizeof(TKPWatchEvents) == 4, "core option sets are 32 bits");
_Static_assert(sizeof(TKPGATTProperties) == 1, "GATT properties are a byte");
_Static_assert(sizeof(TKPLogType) == 4, "log types are 32 bits");
_Static_assert(sizeof(TKPPixelFormat) == 4 && sizeof(TKPWindowState) == 4 && sizeof(TKPPermission) == 4, "extension enumerations are 32 bits");

/* A struct the caller fills in begins with its size, so a callee can tell which fields exist. */
#define BEGINS_WITH_SIZE(type) _Static_assert(offsetof(type, size) == 0 && sizeof(((type *)0)->size) == 4, #type " begins with a 32-bit size")
BEGINS_WITH_SIZE(TKPEvent);
BEGINS_WITH_SIZE(TKPHost);
BEGINS_WITH_SIZE(TKPWindowConfig);
BEGINS_WITH_SIZE(TKPDisplayInfo);
BEGINS_WITH_SIZE(TKPInterface);
BEGINS_WITH_SIZE(TKPDisplayInterface);
BEGINS_WITH_SIZE(TKPMetalInterface);
BEGINS_WITH_SIZE(TKPMetalCompileOptions);
_Static_assert(offsetof(TKPMetalInterface, newLibraryWithSource) == offsetof(TKPMetalInterface, openDevice) + sizeof(void (*)(void)), "Metal v1 begins as it was released");
_Static_assert(sizeof(TKPMetalSize) == 24 && sizeof(TKPMetalRegion) == 48, "Metal coordinates are 64 bits");
_Static_assert(sizeof(TKPMetalOperations) == 126 * sizeof(void (*)(void)), "Metal v1 operation count");
BEGINS_WITH_SIZE(TKPMonitorMode);
BEGINS_WITH_SIZE(TKPMonitorInfo);
BEGINS_WITH_SIZE(TKPMonitorSnapshot);
BEGINS_WITH_SIZE(TKPMonitorConfiguration);
BEGINS_WITH_SIZE(TKPMonitorRequest);
BEGINS_WITH_SIZE(TKPMonitorReply);
BEGINS_WITH_SIZE(TKPMonitorsInterface);
BEGINS_WITH_SIZE(TKPSceneConfiguration);
BEGINS_WITH_SIZE(TKPSceneInfo);
BEGINS_WITH_SIZE(TKPSceneHandler);
BEGINS_WITH_SIZE(TKPScenesInterface);
BEGINS_WITH_SIZE(TKPSceneWindowConfiguration);
BEGINS_WITH_SIZE(TKPWindowInfo);
BEGINS_WITH_SIZE(TKPNativeSurface);
BEGINS_WITH_SIZE(TKPWindowingHandler);
_Static_assert(sizeof(TKPMonitorID) == 8 && sizeof(TKPSceneID) == 8 && sizeof(TKPWindowID) == 8, "stable IDs are 64-bit");
_Static_assert(sizeof(TKPMonitorCapabilities) == 4 && sizeof(TKPSceneCapabilities) == 4 && sizeof(TKPWindowCapabilities) == 4, "capabilities are 32-bit");
_Static_assert(offsetof(TKPDisplayInterface, linkCreateForMonitor) == 8 + 7 * sizeof(void *), "original display prefix");
_Static_assert(offsetof(TKPWindowingInterface, startSceneWindows) == 8 + 18 * sizeof(void *), "original windowing prefix");
BEGINS_WITH_SIZE(TKPPixelBuffer);
BEGINS_WITH_SIZE(TKPStorageInterface);
BEGINS_WITH_SIZE(TKPBluetoothHandler);
BEGINS_WITH_SIZE(TKPFilesInterface);
BEGINS_WITH_SIZE(TKPFileDescriptor);
BEGINS_WITH_SIZE(TKPFileReference);
BEGINS_WITH_SIZE(TKPFileInfo);
BEGINS_WITH_SIZE(TKPFilePickerRequest);
BEGINS_WITH_SIZE(TKPFileRequest);
BEGINS_WITH_SIZE(TKPFileReply);
BEGINS_WITH_SIZE(TKPMediaMetadata);
BEGINS_WITH_SIZE(TKPMediaAsset);
BEGINS_WITH_SIZE(TKPMediaCollection);
BEGINS_WITH_SIZE(TKPMediaQuery);
BEGINS_WITH_SIZE(TKPMediaLibraryRequest);
BEGINS_WITH_SIZE(TKPMediaLibraryReply);
BEGINS_WITH_SIZE(TKPMediaLibraryHandler);
BEGINS_WITH_SIZE(TKPMediaLibraryInterface);
/* The file grants members begin immediately after the original table. */
_Static_assert(offsetof(TKPFilesInterface, start) == 8 + 3 * sizeof(void *), "original file prefix is unchanged");
_Static_assert(sizeof(TKPAccessResult) == 4 && sizeof(TKPFileAccess) == 4 &&
               sizeof(TKPMediaKinds) == 4 && sizeof(TKPMediaLibraryCapabilities) == 4, "file and media enumerations are 32 bits");
BEGINS_WITH_SIZE(TKPMediaInterface);
BEGINS_WITH_SIZE(TKPMediaFormat);
BEGINS_WITH_SIZE(TKPMediaPacket);
BEGINS_WITH_SIZE(TKPBluetoothServerHandler);
BEGINS_WITH_SIZE(TKPBluetoothInterface);
BEGINS_WITH_SIZE(TKPBluetoothController);
BEGINS_WITH_SIZE(TKPBluetoothDevice);
BEGINS_WITH_SIZE(TKPBluetoothChannel);
BEGINS_WITH_SIZE(TKPBluetoothClassicHandler);
BEGINS_WITH_SIZE(TKPBluetoothClassicInterface);
_Static_assert(sizeof(TKPBluetoothPairingKind) == 4 && sizeof(TKPBluetoothProtocol) == 4, "classic Bluetooth enumerations are 32 bits");
/* Classic Bluetooth follows the members the table had before it. */
_Static_assert(offsetof(TKPBluetoothInterface, l2cap) == 8 + 21 * sizeof(void *) &&
               offsetof(TKPBluetoothInterface, classic) == 8 + 22 * sizeof(void *), "original Bluetooth prefix");
BEGINS_WITH_SIZE(TKPLogInterface);
BEGINS_WITH_SIZE(TKPMIDIEndpointInfo);
BEGINS_WITH_SIZE(TKPMIDIHandler);
BEGINS_WITH_SIZE(TKPMIDIInterface);
BEGINS_WITH_SIZE(TKPWiFiNetwork);
BEGINS_WITH_SIZE(TKPWiFiHandler);
BEGINS_WITH_SIZE(TKPWiFiInterface);
BEGINS_WITH_SIZE(TKPWindowingInterface);
BEGINS_WITH_SIZE(TKPDesktopInterface);
BEGINS_WITH_SIZE(TKPDesktopHandler);
/* The dock tile's members follow the other desktop members. */
_Static_assert(offsetof(TKPDesktopInterface, setBadge) == 8 + 21 * sizeof(void *), "the dock tile ends the desktop table");
_Static_assert(offsetof(TKPDesktopHandler, dockMenuWillOpen) == offsetof(TKPDesktopHandler, sleepChanged) + sizeof(void *), "the dock tile ends the desktop handler");
_Static_assert(sizeof(TKPAttentionKind) == 4, "attention kinds are 32 bits");
_Static_assert(kTKPMenuDock == UINT32_MAX, "the dock menu number is the largest");
BEGINS_WITH_SIZE(TKPNotification);
BEGINS_WITH_SIZE(TKPMenuItem);
BEGINS_WITH_SIZE(TKPPermissionsInterface);
BEGINS_WITH_SIZE(TKPPermissionsHandler);
BEGINS_WITH_SIZE(TKPLocationInterface);
BEGINS_WITH_SIZE(TKPLocationHandler);
BEGINS_WITH_SIZE(TKPLocationFix);
BEGINS_WITH_SIZE(TKPSecretsInterface);
BEGINS_WITH_SIZE(TKPAccessibilityInterface);
BEGINS_WITH_SIZE(TKPAccessibilityHandler);
BEGINS_WITH_SIZE(TKPAccessibilityNode);
BEGINS_WITH_SIZE(TKPInputInterface);
BEGINS_WITH_SIZE(TKPInputHandler);
BEGINS_WITH_SIZE(TKPGamepadState);
BEGINS_WITH_SIZE(TKPSensorReading);
BEGINS_WITH_SIZE(TKPAudioInterface);
BEGINS_WITH_SIZE(TKPAudioFormat);
BEGINS_WITH_SIZE(TKPAudioStreamConfig);
BEGINS_WITH_SIZE(TKPNetworkInterface);

/* A table's second member is its version, also 32 bits. */
#define VERSION_SECOND(type) _Static_assert(offsetof(type, version) == 4, #type " has its version second")
VERSION_SECOND(TKPInterface);
VERSION_SECOND(TKPFilesInterface);
VERSION_SECOND(TKPMediaLibraryInterface);
VERSION_SECOND(TKPDisplayInterface);
VERSION_SECOND(TKPMetalInterface);
VERSION_SECOND(TKPMonitorsInterface);
VERSION_SECOND(TKPScenesInterface);
VERSION_SECOND(TKPStorageInterface);
VERSION_SECOND(TKPBluetoothInterface);
VERSION_SECOND(TKPLogInterface);
VERSION_SECOND(TKPMIDIInterface);
VERSION_SECOND(TKPWiFiInterface);
VERSION_SECOND(TKPWindowingInterface);
VERSION_SECOND(TKPDesktopInterface);
VERSION_SECOND(TKPPermissionsInterface);
VERSION_SECOND(TKPLocationInterface);
VERSION_SECOND(TKPSecretsInterface);
VERSION_SECOND(TKPAccessibilityInterface);
VERSION_SECOND(TKPInputInterface);
VERSION_SECOND(TKPAudioInterface);
VERSION_SECOND(TKPNetworkInterface);

/* Geometry is plain doubles, with no padding that differs between compilers. */
_Static_assert(sizeof(TKPPoint) == 16 && sizeof(TKPSize) == 16 && sizeof(TKPRect) == 32, "geometry is doubles");
