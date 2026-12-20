/* Linux-derived PALs add system services to the shared POSIX/SDL provider. */
#include "TKPLinuxCore.h"
#include "TKPBackend.h"
#include <pthread.h>
#include <string.h>

static TKPLinuxExtensions linux_services, chromeos_services;
static const TKPInterface *backend;

void TKPLinuxSetDBusExtensions(const TKPDesktopInterface *desktop, const TKPWiFiInterface *wifi) {
    linux_services.desktop = desktop;
    linux_services.wifi = wifi;
}

void TKPLinuxSetExtensions(const TKPLinuxExtensions *extensions) { linux_services = *extensions; }
void TKPChromeOSSetExtensions(const TKPLinuxExtensions *extensions) { chromeos_services = *extensions; }

static void set_file_extensions(TKPLinuxExtensions *services, const TKPFilesInterface *files,
                                const TKPMediaLibraryInterface *media, const TKPDesktopInterface *desktop,
                                void (*shutdown)(void)) {
    services->files = files;
    services->mediaLibrary = media;
    if (desktop) services->desktop = desktop;
    services->fileShutdown = shutdown;
}

void TKPLinuxSetFileExtensions(const TKPFilesInterface *files, const TKPMediaLibraryInterface *media,
                               const TKPDesktopInterface *desktop, void (*shutdown)(void)) {
    set_file_extensions(&linux_services, files, media, desktop, shutdown);
}

void TKPChromeOSSetFileExtensions(const TKPFilesInterface *files, const TKPMediaLibraryInterface *media,
                                  const TKPDesktopInterface *desktop, void (*shutdown)(void)) {
    set_file_extensions(&chromeos_services, files, media, desktop, shutdown);
}

static const void *service_extension(const TKPLinuxExtensions *services, const char *name, uint32_t version) {
    if (!name || !version) return NULL;
    if (services->desktop && strcmp(name, kTKPDesktopExtension) == 0) return services->desktop;
    if (services->wifi && strcmp(name, kTKPWiFiExtension) == 0) {
        if (version == kTKPWiFiJoinModesVersion) return services->wifiJoinModes;
        return version == kTKPWiFiVersion ? services->wifi : NULL;
    }
    if (services->bluetooth && strcmp(name, kTKPBluetoothExtension) == 0) {
        if (version == kTKPBluetoothPublishVersion) return services->bluetoothPublish;
        return version == kTKPBluetoothVersion ? services->bluetooth : NULL;
    }
    if (services->secrets && strcmp(name, kTKPSecretsExtension) == 0) return services->secrets;
    if (services->files && strcmp(name, kTKPFilesExtension) == 0) return services->files;
    if (services->mediaLibrary && strcmp(name, kTKPMediaLibraryExtension) == 0) return services->mediaLibrary;
    if (services->location && strcmp(name, kTKPLocationExtension) == 0) return services->location;
    if (services->permissions && strcmp(name, kTKPPermissionsExtension) == 0) return services->permissions;
    return backend->extension(name, version);
}

static const void *linux_extension(const char *name, uint32_t version) {
    return service_extension(&linux_services, name, version);
}
static const void *chromeos_extension(const char *name, uint32_t version) {
    return service_extension(&chromeos_services, name, version);
}
static void linux_shutdown(void) {
    if (linux_services.fileShutdown) linux_services.fileShutdown();
    if (linux_services.shutdown) linux_services.shutdown();
    backend->shutdown();
}
static void chromeos_shutdown(void) {
    if (chromeos_services.fileShutdown) chromeos_services.fileShutdown();
    if (chromeos_services.shutdown) chromeos_services.shutdown();
    backend->shutdown();
}

static TKPInterface linux_interface, chromeos_interface;
static pthread_once_t interface_once = PTHREAD_ONCE_INIT;

static void configure_interfaces(void) {
    backend = TKPBackendGetInterface(kTKPVersion);
    linux_interface = *backend;
    linux_interface.name = "linux";
    linux_interface.extension = linux_extension;
    linux_interface.shutdown = linux_shutdown;
    chromeos_interface = *backend;
    chromeos_interface.name = "chromeos";
    chromeos_interface.extension = chromeos_extension;
    chromeos_interface.shutdown = chromeos_shutdown;
}

const TKPInterface *TKPLinuxGetInterface(uint32_t version) {
    if (version < kTKPVersion) return NULL;
    pthread_once(&interface_once, configure_interfaces);
    return &linux_interface;
}

const TKPInterface *TKPChromeOSGetInterface(uint32_t version) {
    if (version < kTKPVersion) return NULL;
    pthread_once(&interface_once, configure_interfaces);
    return &chromeos_interface;
}
