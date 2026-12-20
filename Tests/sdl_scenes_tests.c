/* Run against the shared SDL desktop provider (or a canonical desktop PAL).
 * SDL's dummy driver exercises the lifecycle without a graphics session.
 * Native compositor runs additionally verify multiple output placement. */
#include "TKPLoader.h"
#include "TKPDisplay.h"
#include "TKPMonitors.h"
#include "TKPScenes.h"
#include "TKPWindowing.h"
#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL %d: %s (SDL: %s)\n", __LINE__, #condition, SDL_GetError()); exit(1); } } while (0)

static const TKPInterface *pal;
static const TKPMonitorsInterface *monitors;
static const TKPScenesInterface *scenes;
static const TKPWindowingInterface *windows;
static const TKPDisplayInterface *display;
static pthread_t ui_thread;
static uint64_t scene_request, window_request;
static TKPStatus scene_status, window_status;
static TKPMonitorResult monitor_result;
static unsigned frames, input_events, display_events, scene_changes, window_changes;
static TKPWindowRef input_window;

static void event(void *context, const TKPEvent *value) {
    (void)context;
    if (value->type == kTKPEventDisplaysChanged) ++display_events;
    if (value->type == kTKPEventKey) { ++input_events; input_window = value->window; }
}
static void scene_changed(void *context, TKPSceneRef scene, const TKPSceneInfo *value) {
    (void)context; (void)scene;
    CHECK(pthread_equal(pthread_self(), ui_thread) && value->identifier);
    ++scene_changes;
}
static void window_changed(void *context, TKPWindowRef window, const TKPWindowInfo *value) {
    (void)context; (void)window;
    CHECK(pthread_equal(pthread_self(), ui_thread) && value->identifier);
    ++window_changes;
}
static void scene_finished(void *context, uint64_t request, TKPSceneRef scene, TKPStatus status) {
    (void)context; (void)scene;
    CHECK(pthread_equal(pthread_self(), ui_thread));
    scene_request = request;
    scene_status = status;
}
static void window_finished(void *context, uint64_t request, TKPWindowRef window, TKPStatus status) {
    (void)context; (void)window;
    CHECK(pthread_equal(pthread_self(), ui_thread));
    window_request = request;
    window_status = status;
}
static void monitor_finished(void *context, uint64_t request, const TKPMonitorReply *reply) {
    (void)context; (void)request;
    CHECK(pthread_equal(pthread_self(), ui_thread) && reply->actual);
    monitor_result = reply->result;
}
static void frame(void *context, double timestamp, double target) {
    (void)context;
    CHECK(target > timestamp && pthread_equal(pthread_self(), ui_thread));
    ++frames;
}
static void shutdown_callback(void *context) { (void)context; pal->shutdown(); }

static void pump(void) {
    for (int i = 0; i < 12; ++i) pal->pumpEvents(0.005);
}
static TKPWindowInfo info(TKPWindowRef window) {
    TKPWindowInfo value = { .size = sizeof value };
    CHECK(windows->info(window, &value) == kTKPStatusSuccess);
    return value;
}

static TKPSceneRef create_scene(uint64_t request, TKPSceneRole role, TKPMonitorID monitor) {
    TKPSceneConfiguration config = { .size = sizeof config, .role = role, .monitor = monitor };
    TKPSceneRef scene = NULL;
    CHECK(scenes->create(request, &config, &scene) == kTKPStatusSuccess && scene);
    CHECK(scene_request != request);
    pump();
    CHECK(scene_request == request && scene_status == kTKPStatusSuccess);
    return scene;
}
static TKPWindowRef create_window(uint64_t request, TKPSceneRef scene, TKPMonitorID monitor, TKPWindowRef parent) {
    TKPSceneWindowConfiguration config = {
        .size = sizeof config, .scene = scene, .monitor = monitor, .parent = parent,
        .role = parent ? kTKPWindowRoleDialog : kTKPWindowRoleNormal,
        .window = { .size = sizeof config.window, .title = "SDL native scenes", .frame = {{20, 20}, {160, 100}}, .resizable = true },
    };
    TKPWindowRef window = NULL;
    CHECK(windows->createInScene(request, &config, &window) == kTKPStatusSuccess && window);
    CHECK(!info(window).ready && window_request != request);
    pal->windowSetVisible(window, true);
    pump();
    if (window_status != kTKPStatusSuccess) fprintf(stderr, "Window request %llu status %d\n", (unsigned long long)request, window_status);
    CHECK(window_request == request && window_status == kTKPStatusSuccess && info(window).ready);
    return window;
}
static SDL_Window *surface(TKPWindowRef window) {
    TKPSurfaceKind kind;
    SDL_Window *native = pal->windowNativeSurface(window, &kind);
    CHECK(native && kind == kTKPSurfaceSDL);
    return native;
}

typedef struct fixture {
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    TKPWindowRef window;
    TKPNativeSurface surface;
    TKPSurfaceLeaseRef lease;
    bool acquired, invalidating, released;
} fixture;

static void invalidated(void *context, TKPSurfaceLeaseRef lease) {
    fixture *state = context;
    CHECK(pthread_equal(pthread_self(), ui_thread) && lease == state->lease);
    TKPNativeSurface unavailable = { .size = sizeof unavailable };
    TKPSurfaceLeaseRef denied = NULL;
    CHECK(windows->acquireSurface(state->window, invalidated, context, &unavailable, &denied) == kTKPStatusUnavailable);
    pthread_mutex_lock(&state->mutex);
    state->invalidating = true;
    pthread_cond_signal(&state->condition);
    while (!state->released) pthread_cond_wait(&state->condition, &state->mutex);
    pthread_mutex_unlock(&state->mutex);
}
static void *render(void *context) {
    fixture *state = context;
    state->surface.size = sizeof state->surface;
    CHECK(windows->acquireSurface(state->window, invalidated, state, &state->surface, &state->lease) == kTKPStatusSuccess);
    pthread_mutex_lock(&state->mutex);
    state->acquired = true;
    pthread_cond_signal(&state->condition);
    while (!state->invalidating) pthread_cond_wait(&state->condition, &state->mutex);
    windows->releaseSurface(state->lease);
    state->released = true;
    pthread_cond_signal(&state->condition);
    pthread_mutex_unlock(&state->mutex);
    return NULL;
}
static void inject_display(uint32_t type, SDL_DisplayID native) {
    SDL_Event event = {0};
    event.type = type;
    event.display.displayID = native;
    CHECK(SDL_PushEvent(&event));
    pump();
}
static void inject_key(SDL_Window *native) {
    SDL_Event event = {0};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.windowID = SDL_GetWindowID(native);
    event.key.scancode = SDL_SCANCODE_A;
    event.key.key = SDLK_A;
    event.key.down = true;
    CHECK(SDL_PushEvent(&event));
    pump();
}

int main(int argc, char **argv) {
    CHECK(argc >= 2);
    bool two = argc > 2 && strcmp(argv[2], "--two") == 0;
    TKPLibraryRef library = NULL;
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &pal, &library) == kTKPStatusSuccess);
    ui_thread = pthread_self();
    TKPHost host = { .size = sizeof host, .deliverEvent = event };
    CHECK(pal->initialize(&host) == kTKPStatusSuccess);
    monitors = pal->extension(kTKPMonitorsExtension, 1);
    scenes = pal->extension(kTKPScenesExtension, 1);
    windows = pal->extension(kTKPWindowingExtension, 1);
    display = pal->extension(kTKPDisplayExtension, 1);
    CHECK(monitors && scenes && windows && display && windows->acquireSurface && display->linkCreateForMonitor);
    const TKPMonitorSnapshot *initial = NULL, *again = NULL;
    CHECK(monitors->copySnapshot(&initial) == kTKPStatusSuccess && initial->count >= (two ? 2u : 1u));
    CHECK(monitors->copySnapshot(&again) == kTKPStatusSuccess && again->revision == initial->revision);
    CHECK(initial->count == pal->displayCount());
    monitors->destroySnapshot(again);

    TKPMonitorID primary = initial->monitors[0].identifier;
    TKPMonitorID target = initial->monitors[two ? 1 : 0].identifier;
    CHECK(primary && target && (!two || primary != target));
    CHECK(initial->monitors[0].pixelWidth && initial->monitors[0].pixelHeight);
    TKPDisplayInfo legacy = { .size = sizeof legacy };
    CHECK(pal->displayInfo(0, &legacy) == kTKPStatusSuccess);
    CHECK(legacy.frame.size.width == initial->monitors[0].bounds.size.width);
    CHECK(!(initial->capabilities & kTKPMonitorCapabilityTemporary));
    TKPMonitorRequest validate = { .size = sizeof validate, .revision = initial->revision, .operation = kTKPMonitorOperationValidate };
    CHECK(monitors->configure(1, &validate, monitor_finished, NULL) == kTKPStatusSuccess);
    pump();
    CHECK(monitor_result == kTKPMonitorResultSuccess);

    TKPSceneHandler sh = { .size = sizeof sh, .finished = scene_finished, .changed = scene_changed };
    TKPWindowingHandler wh = { .size = sizeof wh, .finished = window_finished, .changed = window_changed };
    CHECK(scenes->start(&sh) == kTKPStatusSuccess && windows->startSceneWindows(&wh) == kTKPStatusSuccess);
    TKPSceneRef interactive = create_scene(1, kTKPSceneRoleInteractive, 0);
    TKPSceneRef presentation = create_scene(2, kTKPSceneRolePresentation, target);
    TKPWindowRef first = create_window(3, interactive, 0, NULL);
    TKPWindowRef second = create_window(4, interactive, 0, NULL);
    TKPWindowRef separate = create_window(5, presentation, target, NULL);
    TKPWindowInfo saved = info(separate);
    CHECK(saved.actualMonitor == target && saved.surfaceState == kTKPSurfaceStateReady);
    CHECK(info(first).identifier != info(second).identifier && info(first).scene == info(second).scene);
    CHECK(surface(first) != surface(second) && surface(first) != surface(separate));
    CHECK(!(saved.capabilities & kTKPWindowCapabilityInput));
    TKPSceneInfo scene = { .size = sizeof scene };
    CHECK(scenes->info(interactive, &scene) == kTKPStatusSuccess && scene.windowCount == 2);
    SDL_DisplayID native_target = SDL_GetDisplayForWindow(surface(separate));
    if (two) {
        CHECK(SDL_GetDisplayForWindow(surface(first)) != native_target);
        TKPMonitorID first_monitor = info(first).actualMonitor;
        bool movable = (info(first).capabilities & kTKPWindowCapabilityMoveMonitor) != 0;
        CHECK(windows->assignMonitor(30, first, target) == kTKPStatusSuccess);
        pump();
        CHECK(window_request == 30);
        if (movable) {
            CHECK(window_status == kTKPStatusSuccess && info(first).actualMonitor == target);
            CHECK(windows->assignMonitor(31, first, first_monitor) == kTKPStatusSuccess);
            pump();
            CHECK(window_request == 31 && window_status == kTKPStatusSuccess && info(first).actualMonitor == first_monitor);
        } else CHECK(window_status == kTKPStatusUnsupported && info(first).actualMonitor == first_monitor);
    }
    if (info(first).capabilities & kTKPWindowCapabilityModePreference) {
        TKPMonitorID actual = info(first).actualMonitor;
        for (size_t i = 0; i < initial->count; ++i) if (initial->monitors[i].identifier == actual) {
            CHECK(initial->monitors[i].modeCount);
            CHECK(windows->preferMode(33, first, initial->monitors[i].modes[0].identifier, 0) == kTKPStatusSuccess);
            pump();
            CHECK(window_request == 33 && window_status == kTKPStatusSuccess);
            CHECK(windows->preferMode(34, first, 0, 0) == kTKPStatusSuccess);
            pump();
            CHECK(window_request == 34 && window_status == kTKPStatusSuccess);
        }
    }
    TKPWindowRef dialog = create_window(32, interactive, 0, first);
    CHECK(info(dialog).actualMonitor == info(first).actualMonitor);
    pal->windowDestroy(dialog);
    CHECK(info(first).ready);
    CHECK(scene_changes && window_changes);
    inject_key(surface(first));
    CHECK(input_events == 1 && input_window == first);
    inject_key(surface(separate));
    CHECK(input_events == 1);

    uint32_t red = 0xff0000ff, green = 0xff00ff00;
    TKPPixelBuffer pixels = { .size = sizeof pixels, .pixels = &red, .width = 1, .height = 1, .stride = 4, .format = kTKPPixelRgba8 };
    CHECK(display->present(first, &pixels) == kTKPStatusSuccess);
    pixels.pixels = &green;
    CHECK(display->present(separate, &pixels) == kTKPStatusSuccess);
    SDL_Surface *a = SDL_GetWindowSurface(surface(first)), *b = SDL_GetWindowSurface(surface(separate));
    uint8_t r, g, blue, alpha;
    CHECK(a && b && SDL_ReadSurfacePixel(a, 0, 0, &r, &g, &blue, &alpha) && r == 255 && g == 0);
    CHECK(SDL_ReadSurfacePixel(b, 0, 0, &r, &g, &blue, &alpha) && r == 0 && g == 255);

    pump();
    saved = info(separate);
    CHECK(saved.actualMonitor == target && saved.ready);
    fixture lease = { .mutex = PTHREAD_MUTEX_INITIALIZER, .condition = PTHREAD_COND_INITIALIZER, .window = separate };
    pthread_t renderer;
    CHECK(pthread_create(&renderer, NULL, render, &lease) == 0);
    pthread_mutex_lock(&lease.mutex);
    while (!lease.acquired) pthread_cond_wait(&lease.condition, &lease.mutex);
    pthread_mutex_unlock(&lease.mutex);
    CHECK(lease.surface.handle == surface(separate) && lease.surface.generation == saved.surfaceGeneration &&
          lease.surface.pixelWidth && lease.surface.pixelHeight);

    TKPDisplayLinkRef link = NULL;
    CHECK(display->linkCreateForMonitor(target, frame, NULL, &link) == kTKPStatusSuccess);
    CHECK(display->linkIsValid(link) && display->linkTimingQuality(link) == kTKPDisplayTimingEstimated);
    if (initial->monitors[two ? 1 : 0].refreshRate > 0) {
        double expected = 1.0 / initial->monitors[two ? 1 : 0].refreshRate;
        double actual = display->linkFrameDuration(link);
        CHECK(actual > expected - 0.000001 && actual < expected + 0.000001);
    }
    display->linkStart(link);
    pump();
    CHECK(frames > 0);
    if (two) CHECK(info(separate).actualMonitor == target);
    pthread_mutex_lock(&lease.mutex);
    CHECK(!lease.released);
    pthread_mutex_unlock(&lease.mutex);

    /* Inject SDL's native display-removal event, exercising ID reuse and
     * detachment even when the test compositor cannot physically hotplug. */
    unsigned changes_before = window_changes, displays_before = display_events;
    inject_display(SDL_EVENT_DISPLAY_REMOVED, native_target);
    if (!(window_changes > changes_before && display_events > displays_before)) fprintf(stderr, "changes windows %u -> %u displays %u -> %u ready %d actual %llu valid %d\n", changes_before, window_changes, displays_before, display_events, info(separate).ready, (unsigned long long)info(separate).actualMonitor, display->linkIsValid(link));
    CHECK(window_changes > changes_before && display_events > displays_before);
    CHECK(pthread_join(renderer, NULL) == 0 && lease.released);
    CHECK(!display->linkIsValid(link));
    CHECK(scenes->info(presentation, &scene) == kTKPStatusSuccess && scene.state == kTKPSceneStateDetached);
    CHECK(!info(separate).ready && !info(separate).actualMonitor && info(separate).identifier == saved.identifier);
    CHECK(info(first).ready && info(second).ready);
    CHECK(display->present(separate, &pixels) == kTKPStatusUnavailable);
    CHECK(initial->monitors[two ? 1 : 0].identifier == target);
    CHECK(monitors->copySnapshot(&again) == kTKPStatusSuccess && again->revision != initial->revision && again->count + 1 == initial->count);
    monitors->destroySnapshot(again);
    unsigned before = frames;
    pump();
    CHECK(frames == before);
    display->linkDestroy(link);
    CHECK(scenes->assignMonitor(6, presentation, target) == kTKPStatusStale);
    CHECK(monitors->configure(2, &validate, monitor_finished, NULL) == kTKPStatusSuccess);
    pump();
    CHECK(monitor_result == kTKPMonitorResultStale);

    inject_display(SDL_EVENT_DISPLAY_ADDED, native_target);
    CHECK(monitors->copySnapshot(&again) == kTKPStatusSuccess && again->count == initial->count);
    TKPMonitorID replacement = 0;
    for (size_t i = 0; i < again->count; ++i) {
        bool old = false;
        for (size_t j = 0; j < initial->count; ++j)
            if (again->monitors[i].identifier == initial->monitors[j].identifier) old = true;
        if (!old) replacement = again->monitors[i].identifier;
    }
    CHECK(replacement && replacement != target);
    CHECK(scenes->assignMonitor(7, presentation, replacement) == kTKPStatusSuccess);
    pump();
    CHECK(scene_request == 7 && scene_status == kTKPStatusSuccess);
    CHECK(info(separate).ready && info(separate).actualMonitor == replacement &&
          info(separate).identifier == saved.identifier && info(separate).surfaceGeneration != saved.surfaceGeneration);
    if (initial->monitors[two ? 1 : 0].currentMode)
        CHECK(windows->preferMode(35, separate, initial->monitors[two ? 1 : 0].currentMode, 0) == kTKPStatusStale);
    CHECK(display->present(separate, &pixels) == kTKPStatusSuccess);
    TKPNativeSurface recreated = { .size = sizeof recreated };
    TKPSurfaceLeaseRef released = NULL;
    CHECK(windows->acquireSurface(separate, invalidated, &lease, &recreated, &released) == kTKPStatusSuccess);
    CHECK(recreated.generation != lease.surface.generation);
    windows->releaseSurface(released);

    pal->windowDestroy(second);
    CHECK(info(first).ready);
    CHECK(scenes->destroy(8, presentation) == kTKPStatusSuccess);
    pump();
    CHECK(scene_request == 8 && scene_status == kTKPStatusSuccess);
    CHECK(scenes->destroy(9, interactive) == kTKPStatusSuccess);
    pump();
    CHECK(scene_request == 9 && scene_status == kTKPStatusSuccess);
    monitors->destroySnapshot(initial);
    monitors->destroySnapshot(again);

    TKPWindowConfig legacy_config = { .size = sizeof legacy_config, .title = "legacy", .frame = {{0,0}, {160,100}} };
    TKPWindowRef legacy_window = NULL;
    CHECK(pal->windowCreate(&legacy_config, &legacy_window) == kTKPStatusSuccess && info(legacy_window).scene == scenes->defaultScene());
    fixture shutdown_lease = { .mutex = PTHREAD_MUTEX_INITIALIZER, .condition = PTHREAD_COND_INITIALIZER, .window = legacy_window };
    CHECK(pthread_create(&renderer, NULL, render, &shutdown_lease) == 0);
    pthread_mutex_lock(&shutdown_lease.mutex);
    while (!shutdown_lease.acquired) pthread_cond_wait(&shutdown_lease.condition, &shutdown_lease.mutex);
    pthread_mutex_unlock(&shutdown_lease.mutex);
    pal->shutdown();
    CHECK(pthread_join(renderer, NULL) == 0 && shutdown_lease.released);
    pthread_cond_destroy(&shutdown_lease.condition);
    pthread_mutex_destroy(&shutdown_lease.mutex);
    pthread_cond_destroy(&lease.condition);
    pthread_mutex_destroy(&lease.mutex);

    /* A shutdown during dispatch discards the rest of the old event batch. */
    CHECK(pal->initialize(&host) == kTKPStatusSuccess);
    CHECK(scenes->start(&sh) == kTKPStatusSuccess);
    CHECK(pal->postCallback(shutdown_callback, NULL) == kTKPStatusSuccess);
    TKPSceneConfiguration canceled = { .size = sizeof canceled, .role = kTKPSceneRoleInteractive };
    TKPSceneRef abandoned = NULL;
    CHECK(scenes->create(100, &canceled, &abandoned) == kTKPStatusSuccess);
    pump();
    CHECK(scene_request != 100);
    CHECK(pal->initialize(&host) == kTKPStatusSuccess);
    CHECK(monitors->copySnapshot(&again) == kTKPStatusSuccess && again->count);
    CHECK(again->monitors[0].identifier != primary);
    monitors->destroySnapshot(again);
    pal->shutdown();
    TKPLibraryClose(library);
    puts("SDL scene/monitor tests passed");
    return 0;
}
