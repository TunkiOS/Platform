/* Linux adds its system services to the shared windowing/event-loop provider. */
#include "TKPLinuxCore.h"
#include "TKPBackend.h"
#include <pthread.h>
#include <string.h>

static const TKPDesktopInterface *desktop;
static const TKPWiFiInterface *wifi;
static const TKPInterface *backend;

void TKPLinuxSetDBusExtensions(const TKPDesktopInterface *desktopTable, const TKPWiFiInterface *wifiTable) {
    desktop = desktopTable;
    wifi = wifiTable;
}

static const void *linux_extension(const char *name, uint32_t version) {
    if (!name || !version) return NULL;
    if (desktop && strcmp(name, kTKPDesktopExtension) == 0) return desktop;
    if (wifi && strcmp(name, kTKPWiFiExtension) == 0) return wifi;
    return backend->extension(name, version);
}

static TKPInterface linux_interface;
static pthread_once_t interface_once = PTHREAD_ONCE_INIT;

static void configure_interface(void) {
    backend = TKPBackendGetInterface(kTKPVersion);
    linux_interface = *backend;
    linux_interface.name = "linux";
    linux_interface.extension = linux_extension;
}

const TKPInterface *TKPLinuxGetInterface(uint32_t version) {
    if (version < kTKPVersion) return NULL;
    pthread_once(&interface_once, configure_interface);
    return &linux_interface;
}
