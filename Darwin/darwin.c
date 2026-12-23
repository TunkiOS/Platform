/* Darwin composes its system services with the shared POSIX backend.
 * No Swift runtime is required by the native services. */
#include "TKPDarwin.h"

#if defined(__APPLE__) && defined(TKP_DARWIN_CORE)
#include "TKPBackend.h"
#include "TKPPermissions.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

#ifdef TKP_DARWIN_FILES
#include "TKPFiles.h"
#include "TKPMediaLibrary.h"
#include "TKPDesktop.h"
extern void TKPSharedFileCatalogConfigure(const TKPInterface *core);
extern const TKPFilesInterface *TKPSharedFileCatalogFiles(void);
extern const TKPDesktopInterface *TKPSharedFileCatalogDesktop(const TKPDesktopInterface *base);
extern void TKPSharedFileCatalogShutdown(void);
#ifdef TKP_DARWIN_MEDIA_LIBRARY
extern const TKPMediaLibraryInterface *TKPSharedFileCatalogMedia(void);
#endif
static const TKPDesktopInterface *file_desktop;
#endif

static const TKPInterface *backend;
static bool darwin_started;

#ifdef TKP_DARWIN_WIFI
#include "wifi.inc"
#endif
#ifdef TKP_DARWIN_BLUETOOTH
#include "bluetooth.inc"
#endif
#ifdef TKP_DARWIN_DESKTOP
#include "desktop.inc"
#endif
#ifdef TKP_DARWIN_SECRETS
#include "secrets.inc"
#endif

static TKPInterface darwin_interface;
static pthread_once_t darwin_once = PTHREAD_ONCE_INIT;

static TKPStatus darwin_initialize(const TKPHost *host) {
    if (darwin_started) return kTKPStatusInvalid;
    TKPStatus status = backend->initialize(host);
    darwin_started = status == kTKPStatusSuccess;
    return status;
}

static void darwin_permission_stop(void);

static void darwin_shutdown(void) {
    if (!darwin_started) return;
#ifdef TKP_DARWIN_WIFI
    wifi_reset();
#endif
#ifdef TKP_DARWIN_BLUETOOTH
    bluetooth_reset();
    classic_reset();
#endif
    darwin_permission_stop();
#ifdef TKP_DARWIN_DESKTOP
    desktop_reset();
#endif
    #ifdef TKP_DARWIN_FILES
    TKPSharedFileCatalogShutdown();
    #endif
    backend->shutdown();
    darwin_started = false;
}

static TKPPermissionsHandler darwin_permission_handler;
static const TKPPermissionsInterface *base_permissions;
static TKPPermissionStatus darwin_permission_status(TKPPermission permission) {
    if (permission == kTKPPermissionNotifications) return kTKPPermissionStatusUnsupported;
#ifdef TKP_DARWIN_BLUETOOTH
    if (permission == kTKPPermissionBluetooth)
        return bluetooth_native || classic_alive || geteuid() == 0 ? kTKPPermissionStatusAllowed : kTKPPermissionStatusDenied;
#endif
    return base_permissions->status(permission);
}
static TKPStatus darwin_permission_start(const TKPPermissionsHandler *handler) {
    if (!handler || handler->size < offsetof(TKPPermissionsHandler, statusChanged)) return kTKPStatusInvalid;
    memset(&darwin_permission_handler, 0, sizeof darwin_permission_handler);
    memcpy(&darwin_permission_handler, handler, handler->size < sizeof darwin_permission_handler ? handler->size : sizeof darwin_permission_handler);
    return kTKPStatusSuccess;
}
static void darwin_permission_stop(void) { memset(&darwin_permission_handler, 0, sizeof darwin_permission_handler); }
static void darwin_permission_report(void *context) {
    TKPPermission permission = (TKPPermission)(intptr_t)context;
    if (darwin_permission_handler.statusChanged)
        darwin_permission_handler.statusChanged(darwin_permission_handler.context, permission, darwin_permission_status(permission));
}
static TKPStatus darwin_permission_request(TKPPermission permission) {
    if ((unsigned)permission > kTKPPermissionLocalNetwork) return kTKPStatusInvalid;
    return backend->postCallback(darwin_permission_report, (void *)(intptr_t)permission);
}
static const TKPPermissionsInterface darwin_permissions = {
    .size = sizeof(TKPPermissionsInterface), .version = kTKPPermissionsVersion,
    .start = darwin_permission_start, .stop = darwin_permission_stop,
    .status = darwin_permission_status, .request = darwin_permission_request,
};

static const void *darwin_extension(const char *name, uint32_t version) {
    if (!name || !version) return NULL;
#ifdef TKP_DARWIN_WIFI
    if (strcmp(name, kTKPWiFiExtension) == 0) return &darwin_wifi;
#endif
#ifdef TKP_DARWIN_BLUETOOTH
    if (strcmp(name, kTKPBluetoothExtension) == 0 && version == kTKPBluetoothVersion) return &darwin_bluetooth;
#endif
    if (strcmp(name, kTKPPermissionsExtension) == 0) return &darwin_permissions;
#ifdef TKP_DARWIN_FILES
    if (strcmp(name, kTKPFilesExtension) == 0) return TKPSharedFileCatalogFiles();
#ifdef TKP_DARWIN_MEDIA_LIBRARY
    if (strcmp(name, kTKPMediaLibraryExtension) == 0) return TKPSharedFileCatalogMedia();
#endif
    if (strcmp(name, kTKPDesktopExtension) == 0) return file_desktop;
#endif
#ifdef TKP_DARWIN_DESKTOP
    if (strcmp(name, kTKPDesktopExtension) == 0) return &darwin_desktop;
#endif
#ifdef TKP_DARWIN_SECRETS
    if (strcmp(name, kTKPSecretsExtension) == 0) return &darwin_secrets;
#endif
    return backend->extension(name, version);
}

static void configure_darwin(void) {
    backend = TKPBackendGetInterface(kTKPVersion);
    darwin_interface = *backend;
#ifdef TKP_DARWIN_FILES
    TKPSharedFileCatalogConfigure(backend);
#ifdef TKP_DARWIN_DESKTOP
    file_desktop = TKPSharedFileCatalogDesktop(&darwin_desktop);
#else
    file_desktop = TKPSharedFileCatalogDesktop(NULL);
#endif
#endif
    darwin_interface.name = "darwin";
    darwin_interface.initialize = darwin_initialize;
    darwin_interface.shutdown = darwin_shutdown;
    darwin_interface.extension = darwin_extension;
    base_permissions = backend->extension(kTKPPermissionsExtension, kTKPPermissionsVersion);
}
#endif

__attribute__((visibility("default")))
const TKPInterface *TKPGetInterface(uint32_t version) {
#if defined(__APPLE__) && defined(TKP_DARWIN_CORE)
    if (version < kTKPVersion) return NULL;
    pthread_once(&darwin_once, configure_darwin);
    return &darwin_interface;
#else
    (void)version;
    return NULL;
#endif
}
