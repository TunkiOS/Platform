#ifndef TKP_LINUX_CORE_H
#define TKP_LINUX_CORE_H
#include "TKP.h"
#include "TKPBluetooth.h"
#include "TKPDesktop.h"
#include "TKPFiles.h"
#include "TKPMediaLibrary.h"
#include "TKPLocation.h"
#include "TKPPermissions.h"
#include "TKPSecrets.h"
#include "TKPWiFi.h"

/* The two Linux-derived libraries compose the same backend with their own
 * services. Tables supplied by Swift have library lifetime. */
typedef struct TKPLinuxExtensions {
    const TKPDesktopInterface *desktop;
    const TKPWiFiInterface *wifi;
    const TKPWiFiInterface *wifiJoinModes;
    const TKPBluetoothInterface *bluetooth;
    const TKPSecretsInterface *secrets;
    const TKPFilesInterface *files;
    const TKPLocationInterface *location;
    const TKPPermissionsInterface *permissions;
    void (*shutdown)(void);
    const TKPMediaLibraryInterface *mediaLibrary;
    void (*fileShutdown)(void);
} TKPLinuxExtensions;

__attribute__((visibility("default")))
const TKPInterface *TKPLinuxGetInterface(uint32_t version);
__attribute__((visibility("default")))
const TKPInterface *TKPChromeOSGetInterface(uint32_t version);
__attribute__((visibility("default")))
void TKPLinuxSetDBusExtensions(const TKPDesktopInterface *desktop, const TKPWiFiInterface *wifi);
__attribute__((visibility("default")))
void TKPLinuxSetExtensions(const TKPLinuxExtensions *extensions);
__attribute__((visibility("default")))
void TKPChromeOSSetExtensions(const TKPLinuxExtensions *extensions);
/* The name the application gave the windowing extension's
 * `setApplicationId`, or null before it gave one; the caller frees it. */
char *TKPLinuxCopyApplicationId(void);
void TKPLinuxSetFileExtensions(const TKPFilesInterface *files, const TKPMediaLibraryInterface *media,
                               const TKPDesktopInterface *desktop, void (*shutdown)(void));
void TKPChromeOSSetFileExtensions(const TKPFilesInterface *files, const TKPMediaLibraryInterface *media,
                                  const TKPDesktopInterface *desktop, void (*shutdown)(void));

#endif
