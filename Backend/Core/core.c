/* Compile the shared POSIX implementation with a private entry point. Each
 * provider gets its own loop and opaque window records in its library. */
#include "TKPBackend.h"
#define TKP_POSIX_INTERNAL
#include "../../Posix/tkp_posix.c"

#ifdef TKP_SDL
#include "../SDL/sdl.inc"

static const void *sdl_extension(const char *name, uint32_t version) {
    if (!name || !version) return NULL;
    if (strcmp(name, kTKPInputExtension) == 0) return &sdl_input;
    if (strcmp(name, kTKPAudioExtension) == 0) return &sdl_audio;
    if (strcmp(name, kTKPDisplayExtension) == 0) return &sdl_display;
    if (strcmp(name, kTKPWindowingExtension) == 0) return &sdl_windowing;
    return posix_extension(name, version);
}

static TKPInterface sdl_interface;
static pthread_once_t interface_once = PTHREAD_ONCE_INIT;
static void configure_interface(void) {
    sdl_interface = posix_interface;
    sdl_interface.name = "sdl";
    sdl_interface.extension = sdl_extension;
    configure_sdl(&sdl_interface);
}
#elif defined(TKP_WAYLAND)
#include "../Wayland/wayland.inc"
static TKPInterface wayland_interface;
static pthread_once_t interface_once = PTHREAD_ONCE_INIT;
static void configure_interface(void) {
    wayland_interface = posix_interface;
    configure_wayland(&wayland_interface);
}
#endif

const TKPInterface *TKPBackendGetInterface(uint32_t version) {
    if (version < kTKPVersion) return NULL;
#ifdef TKP_SDL
    pthread_once(&interface_once, configure_interface);
    return &sdl_interface;
#elif defined(TKP_WAYLAND)
    pthread_once(&interface_once, configure_interface);
    return &wayland_interface;
#else
    return &posix_interface;
#endif
}

void TKPBackendSetMonitorProvider(const TKPBackendMonitorProvider *provider) {
#if defined(TKP_DESKTOP_SDL) && defined(TKP_SERVICE_MONITORS)
    service_monitor_provider = provider ? *provider : (TKPBackendMonitorProvider){0};
#else
    (void)provider;
#endif
}

void TKPBackendMonitorProviderChanged(void) {
#if defined(TKP_DESKTOP_SDL) && defined(TKP_SERVICE_MONITORS)
    if (started) service_monitor_publish();
#endif
}
