/* Native Wayland PAL acceptance against a real or nested compositor, and
 * against its deterministic fallback when no session is available. */
#include "TKPLoader.h"
#include "TKPDisplay.h"
#include "TKPMonitors.h"
#include "TKPScenes.h"
#include "TKPWindowing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test)                                                                                                    \
    do {                                                                                                               \
        if (!(test)) {                                                                                                 \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #test);                                                         \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)
static const TKPInterface *pal;
static const TKPScenesInterface *scenes;
static const TKPWindowingInterface *windows;
static const TKPDisplayInterface *display;
static uint64_t scene_request, window_request;
static TKPStatus scene_status, window_status;
static unsigned invalidated, frames;
static void event(void *ctx, const TKPEvent *event) {
    (void)ctx;
    (void)event;
}
static void scene_finished(void *ctx, uint64_t id, TKPSceneRef ref, TKPStatus status) {
    (void)ctx;
    (void)ref;
    scene_request = id;
    scene_status = status;
}
static void window_finished(void *ctx, uint64_t id, TKPWindowRef ref, TKPStatus status) {
    (void)ctx;
    (void)ref;
    window_request = id;
    window_status = status;
}
static void release(void *ctx, TKPSurfaceLeaseRef lease) {
    (void)ctx;
    windows->releaseSurface(lease);
    ++invalidated;
}
static void frame(void *ctx, double timestamp, double target) {
    (void)ctx;
    CHECK(target > timestamp);
    ++frames;
}
static TKPWindowInfo info(TKPWindowRef w) {
    TKPWindowInfo i = {.size = sizeof i};
    CHECK(windows->info(w, &i) == kTKPStatusSuccess);
    return i;
}
static void pump(void) {
    for (int i = 0; i < 30; i++)
        pal->pumpEvents(0.01);
}
static TKPSceneRef scene(uint64_t request, TKPSceneRole role, TKPMonitorID monitor) {
    TKPSceneConfiguration c = {.size = sizeof c, .role = role, .monitor = monitor};
    TKPSceneRef s = NULL;
    CHECK(scenes->create(request, &c, &s) == kTKPStatusSuccess && s);
    pump();
    CHECK(scene_request == request && scene_status == kTKPStatusSuccess);
    return s;
}
static TKPWindowRef window(uint64_t request, TKPSceneRef s, bool graphical) {
    TKPSceneWindowConfiguration c = {
        .size = sizeof c,
        .scene = s,
        .role = kTKPWindowRoleNormal,
        .window = {
            .size = sizeof c.window, .title = "Native Wayland PAL", .frame = {{0, 0}, {160, 100}}, .resizable = true}};
    TKPWindowRef w = NULL;
    CHECK(windows->createInScene(request, &c, &w) == kTKPStatusSuccess && w);
    pump();
    CHECK(window_request == request && window_status == kTKPStatusSuccess);
    double deadline = pal->monotonicTime() + 3;
    while (!info(w).ready && pal->monotonicTime() < deadline)
        pal->pumpEvents(0.02);
    CHECK(info(w).ready);
    if (graphical)
        CHECK(info(w).surfaceState == kTKPSurfaceStateReady);
    return w;
}
int main(int argc, char **argv) {
    CHECK(argc >= 2);
    bool graphical = argc > 2 && !strcmp(argv[2], "--two");
    TKPLibraryRef library = NULL;
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &pal, &library) == kTKPStatusSuccess);
    TKPHost host = {.size = sizeof host, .deliverEvent = event};
    CHECK(pal->initialize(&host) == kTKPStatusSuccess);
    const TKPMonitorsInterface *monitoring = pal->extension(kTKPMonitorsExtension, 1);
    scenes = pal->extension(kTKPScenesExtension, 1);
    windows = pal->extension(kTKPWindowingExtension, 1);
    display = pal->extension(kTKPDisplayExtension, 1);
    CHECK(monitoring && scenes && windows && display);
    const TKPMonitorSnapshot *snapshot = NULL;
    CHECK(monitoring->copySnapshot(&snapshot) == kTKPStatusSuccess && snapshot->count >= (graphical ? 2u : 1u));
    TKPMonitorID target = snapshot->monitors[graphical ? 1 : 0].identifier;
    TKPSurfaceKind kind;
    CHECK((pal->nativeDisplay(&kind) != NULL) == graphical);
    CHECK(kind == (graphical ? kTKPSurfaceWayland : kTKPSurfaceNone));
    TKPSceneHandler sh = {.size = sizeof sh, .finished = scene_finished};
    TKPWindowingHandler wh = {.size = sizeof wh, .finished = window_finished};
    CHECK(scenes->start(&sh) == kTKPStatusSuccess && windows->startSceneWindows(&wh) == kTKPStatusSuccess);
    TKPSceneRef interactive = scene(1, kTKPSceneRoleInteractive, 0),
                presentation = scene(2, kTKPSceneRolePresentation, target);
    TKPWindowRef first = window(3, interactive, graphical), second = window(4, interactive, graphical),
                 external = window(5, presentation, graphical);
    uint32_t red = 0xff0000ff, green = 0xff00ff00;
    TKPPixelBuffer pixels = {
        .size = sizeof pixels, .pixels = &red, .width = 1, .height = 1, .stride = 4, .format = kTKPPixelRgba8};
    CHECK(display->present(first, &pixels) == kTKPStatusSuccess);
    pixels.pixels = &green;
    CHECK(display->present(second, &pixels) == kTKPStatusSuccess &&
          display->present(external, &pixels) == kTKPStatusSuccess);
    pump();
    TKPWindowInfo saved = info(external);
    CHECK(saved.identifier && saved.actualMonitor == target);
    if (graphical) {
        void *a = pal->windowNativeSurface(first, &kind), *b = pal->windowNativeSurface(second, NULL),
             *c = pal->windowNativeSurface(external, NULL);
        CHECK(a && b && c && a != b && a != c && kind == kTKPSurfaceWayland);
        TKPNativeSurface surface = {.size = sizeof surface};
        TKPSurfaceLeaseRef lease = NULL;
        CHECK(windows->acquireSurface(external, release, NULL, &surface, &lease) == kTKPStatusSuccess &&
              surface.handle == c);
    }
    TKPDisplayLinkRef link = NULL;
    CHECK(display->linkCreateForMonitor(target, frame, NULL, &link) == kTKPStatusSuccess);
    display->linkStart(link);
    pump();
    CHECK(frames > 0 && display->linkTimingQuality(link) == kTKPDisplayTimingEstimated);
    CHECK(scenes->assignMonitor(6, presentation, 0) == kTKPStatusSuccess);
    pump();
    CHECK(scene_request == 6 && scene_status == kTKPStatusSuccess && !info(external).ready &&
          info(external).identifier == saved.identifier);
    if (graphical)
        CHECK(invalidated == 1);
    CHECK(info(first).ready && info(second).ready);
    CHECK(scenes->assignMonitor(7, presentation, target) == kTKPStatusSuccess);
    pump();
    CHECK(scene_request == 7 && scene_status == kTKPStatusSuccess && info(external).ready &&
          info(external).identifier == saved.identifier);
    CHECK(display->present(external, &pixels) == kTKPStatusSuccess);
    pump();
    CHECK(info(external).actualMonitor == target);
    if (graphical)
        CHECK(info(external).surfaceGeneration != saved.surfaceGeneration);
    display->linkDestroy(link);
    pal->windowDestroy(second);
    CHECK(info(first).ready);
    CHECK(scenes->destroy(8, presentation) == kTKPStatusSuccess);
    pump();
    CHECK(scene_request == 8 && scene_status == kTKPStatusSuccess);
    CHECK(scenes->destroy(9, interactive) == kTKPStatusSuccess);
    pump();
    CHECK(scene_request == 9 && scene_status == kTKPStatusSuccess);
    monitoring->destroySnapshot(snapshot);
    pal->shutdown();
    TKPLibraryClose(library);
    puts("Direct Wayland scene/monitor tests passed");
    return 0;
}
