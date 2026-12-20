/* The separate scene, window and monitor contracts against the headless PAL. */
#include "TKP.h"
#include "TKPDisplay.h"
#include "TKPMonitors.h"
#include "TKPScenes.h"
#include "TKPWindowing.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define REQUIRE(condition) do { if (!(condition)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; } } while (0)
static pthread_t pump_thread;
static unsigned scene_completed, window_completed, monitor_completed, scene_changed, window_changed, frames, delivered;
static uint64_t last_scene_request, last_window_request, last_monitor_request;
static TKPStatus scene_status, window_status;
static TKPMonitorResult monitor_result;
static TKPSceneRef completed_scene;
static TKPWindowRef completed_window;
static TKPSceneState changed_state;
static TKPMonitorID reported_monitor;

static void event(void *context, const TKPEvent *value) {
    (void)context; (void)value;
    delivered++;
}
static void on_scene(void *context, TKPSceneRef scene, const TKPSceneInfo *info) {
    (void)context; (void)scene;
    assert(pthread_equal(pthread_self(), pump_thread));
    assert(info && info->size == sizeof *info);
    scene_changed++;
    changed_state = info->state;
}
static void on_scene_finished(void *context, uint64_t request, TKPSceneRef scene, TKPStatus status) {
    (void)context;
    assert(pthread_equal(pthread_self(), pump_thread));
    scene_completed++;
    last_scene_request = request; completed_scene = scene; scene_status = status;
}
static void on_window(void *context, TKPWindowRef window, const TKPWindowInfo *info) {
    (void)context; (void)window;
    assert(pthread_equal(pthread_self(), pump_thread));
    assert(info && info->size == sizeof *info);
    window_changed++;
}
static void on_window_finished(void *context, uint64_t request, TKPWindowRef window, TKPStatus status) {
    (void)context;
    assert(pthread_equal(pthread_self(), pump_thread));
    window_completed++;
    last_window_request = request; completed_window = window; window_status = status;
}
static void on_monitor_finished(void *context, uint64_t request, const TKPMonitorReply *reply) {
    (void)context;
    assert(pthread_equal(pthread_self(), pump_thread));
    assert(reply && reply->actual && reply->actual->count == 1);
    monitor_completed++;
    last_monitor_request = request; monitor_result = reply->result;
    reported_monitor = reply->actual->monitors[0].identifier;
}
static bool count_scene(void *context, TKPSceneRef scene, const TKPSceneInfo *info) {
    assert(scene && info && info->identifier);
    (*(unsigned *)context)++;
    return true;
}
static bool count_window(void *context, TKPWindowRef window) {
    assert(window);
    (*(unsigned *)context)++;
    return true;
}
static void frame(void *context, double timestamp, double target) {
    (void)context;
    assert(target > timestamp);
    frames++;
}
static void invalidated(void *context, TKPSurfaceLeaseRef lease) {
    (void)context; (void)lease;
    assert(!"headless windows have no native surfaces");
}

int main(void) {
    pump_thread = pthread_self();
    const TKPInterface *pal = TKPGetInterface(kTKPVersion);
    REQUIRE(pal && pal->version == 1);
    TKPHost host = { .size = sizeof host, .deliverEvent = event };
    REQUIRE(pal->initialize(&host) == kTKPStatusSuccess);
    const TKPMonitorsInterface *monitors = pal->extension(kTKPMonitorsExtension, 1);
    const TKPScenesInterface *scenes = pal->extension(kTKPScenesExtension, 1);
    const TKPWindowingInterface *windows = pal->extension(kTKPWindowingExtension, 1);
    const TKPDisplayInterface *display = pal->extension(kTKPDisplayExtension, 1);
    REQUIRE(monitors && scenes && windows && display);
    REQUIRE(monitors->version == 1 && scenes->version == 1 && windows->version == 1 && display->version == 1);
    REQUIRE(!pal->extension(kTKPMonitorsExtension, 0) && !pal->extension(kTKPScenesExtension, 0));
    REQUIRE(pal->extension(kTKPMonitorsExtension, 2) == monitors && pal->extension(kTKPScenesExtension, 2) == scenes);

    const TKPMonitorSnapshot *snapshot = NULL, *later = NULL;
    REQUIRE(monitors->copySnapshot(&snapshot) == kTKPStatusSuccess && snapshot);
    REQUIRE(snapshot->size == sizeof *snapshot && snapshot->count == 1);
    TKPMonitorID monitor = snapshot->monitors[0].identifier;
    REQUIRE(pal->initialize(&host) == kTKPStatusSuccess);
    TKPMonitorModeID mode = snapshot->monitors[0].currentMode;
    REQUIRE(monitor && mode && snapshot->monitors[0].modeCount == 1);
    REQUIRE(snapshot->monitors[0].modes[0].identifier == mode);
    REQUIRE(snapshot->monitors[0].primary && snapshot->monitors[0].enabled);
    REQUIRE((snapshot->capabilities & kTKPMonitorCapabilityConfigureMode) == 0);
    REQUIRE(monitors->copySnapshot(&later) == kTKPStatusSuccess && later != snapshot);
    REQUIRE(later->revision == snapshot->revision && later->monitors[0].identifier == monitor);
    monitors->destroySnapshot(later);
    TKPDisplayInfo legacy_display = { .size = sizeof legacy_display };
    REQUIRE(pal->displayInfo(0, &legacy_display) == kTKPStatusSuccess);
    REQUIRE(legacy_display.frame.size.width == snapshot->monitors[0].bounds.size.width);

    TKPMonitorRequest request = { .size = sizeof request, .operation = kTKPMonitorOperationValidate, .revision = snapshot->revision };
    REQUIRE(monitors->configure(1, &request, on_monitor_finished, NULL) == kTKPStatusSuccess);
    REQUIRE(monitor_completed == 0);
    REQUIRE(monitors->configure(1, &request, on_monitor_finished, NULL) == kTKPStatusInvalid);
    pal->pumpEvents(0);
    REQUIRE(monitor_completed == 1 && monitor_result == kTKPMonitorResultSuccess && reported_monitor == monitor);
    TKPMonitorConfiguration config = {
        .size = sizeof config, .monitor = monitor, .changes = kTKPMonitorCapabilityConfigureMode, .mode = mode,
    };
    request.operation = kTKPMonitorOperationTemporary;
    request.configurations = &config; request.configurationCount = 1;
    REQUIRE(monitors->configure(2, &request, on_monitor_finished, NULL) == kTKPStatusSuccess);
    config.monitor = 999; /* Provider must have consumed all input before return. */
    pal->pumpEvents(0);
    REQUIRE(monitor_completed == 2 && last_monitor_request == 2 && monitor_result == kTKPMonitorResultUnsupported);
    config.monitor = monitor;
    request.revision++;
    REQUIRE(monitors->configure(3, &request, on_monitor_finished, NULL) == kTKPStatusSuccess);
    pal->pumpEvents(0);
    REQUIRE(monitor_completed == 3 && monitor_result == kTKPMonitorResultStale);
    request.revision = snapshot->revision;
    REQUIRE(monitors->configure(4, &request, on_monitor_finished, NULL) == kTKPStatusSuccess);
    monitors->cancel(4);
    pal->pumpEvents(0);
    REQUIRE(monitor_completed == 4 && monitor_result == kTKPMonitorResultCanceled);

    TKPSceneHandler scene_handler = { .size = sizeof scene_handler, .changed = on_scene, .finished = on_scene_finished };
    TKPWindowingHandler window_handler = { .size = sizeof window_handler, .changed = on_window, .finished = on_window_finished };
    REQUIRE(scenes->start(&scene_handler) == kTKPStatusSuccess && windows->startSceneWindows(&window_handler) == kTKPStatusSuccess);
    TKPSceneRef standard = scenes->defaultScene(), interactive = NULL, presentation = NULL;
    REQUIRE(standard && (scenes->capabilities() & kTKPSceneCapabilityMultipleWindows));
    unsigned count = 0;
    REQUIRE(scenes->enumerate(count_scene, &count) == kTKPStatusSuccess && count == 1);
    char restoration[] = "editor";
    TKPSceneConfiguration scene_config = {
        .size = sizeof scene_config, .role = kTKPSceneRoleInteractive, .monitor = monitor, .restorationIdentifier = restoration,
    };
    REQUIRE(scenes->create(10, &scene_config, &interactive) == kTKPStatusSuccess && interactive);
    REQUIRE(scenes->create(10, &scene_config, &presentation) == kTKPStatusInvalid);
    restoration[0] = 'X';
    TKPSceneInfo info = { .size = sizeof info };
    REQUIRE(scenes->info(interactive, &info) == kTKPStatusSuccess && info.state == kTKPSceneStateConnecting);
    TKPSceneID interactive_id = info.identifier;
    REQUIRE(!strcmp(info.restorationIdentifier, "editor"));
    scene_config.role = kTKPSceneRolePresentation;
    scene_config.restorationIdentifier = NULL;
    REQUIRE(scenes->create(11, &scene_config, &presentation) == kTKPStatusSuccess && presentation);
    REQUIRE(scene_completed == 0);
    pal->pumpEvents(0);
    REQUIRE(scene_completed == 2 && scene_status == kTKPStatusSuccess && completed_scene == presentation);
    REQUIRE(scenes->info(presentation, &info) == kTKPStatusSuccess && info.actualMonitor == monitor);
    REQUIRE((info.capabilities & kTKPSceneCapabilityInteractive) == 0);
    TKPSceneID presentation_id = info.identifier;
    REQUIRE(presentation_id != interactive_id);

    TKPSceneWindowConfiguration window_config = {
        .size = sizeof window_config, .window = {
            .size = sizeof(TKPWindowConfig), .title = "test", .frame = {{10,20},{320,240}}, .resizable = true,
        },
        .scene = interactive, .monitor = monitor, .role = kTKPWindowRoleNormal,
    };
    TKPWindowRef editor = NULL, tool = NULL, external = NULL, legacy = NULL;
    REQUIRE(windows->createInScene(20, &window_config, &editor) == kTKPStatusSuccess);
    TKPWindowInfo window_info = { .size = sizeof window_info };
    REQUIRE(windows->info(editor, &window_info) == kTKPStatusSuccess && !window_info.ready);
    TKPWindowID editor_id = window_info.identifier;
    window_config.parent = editor;
    window_config.role = kTKPWindowRoleDialog;
    REQUIRE(windows->createInScene(21, &window_config, &tool) == kTKPStatusSuccess);
    window_config.scene = presentation;
    REQUIRE(windows->createInScene(22, &window_config, &external) == kTKPStatusInvalid); /* cross-scene parent */
    window_config.parent = NULL;
    window_config.role = kTKPWindowRoleNormal;
    REQUIRE(windows->createInScene(22, &window_config, &external) == kTKPStatusSuccess);
    REQUIRE(pal->windowCreate(&window_config.window, &legacy) == kTKPStatusSuccess);
    REQUIRE(windows->info(legacy, &window_info) == kTKPStatusSuccess && window_info.scene == standard);
    REQUIRE(window_completed == 0);
    pal->pumpEvents(0);
    REQUIRE(window_completed == 3 && window_status == kTKPStatusSuccess);
    REQUIRE(windows->info(editor, &window_info) == kTKPStatusSuccess && window_info.ready && window_info.identifier == editor_id);
    REQUIRE(windows->info(tool, &window_info) == kTKPStatusSuccess && window_info.ready && window_info.identifier != editor_id);
    REQUIRE(windows->info(external, &window_info) == kTKPStatusSuccess && window_info.ready && window_info.actualMonitor == monitor);
    TKPWindowID external_id = window_info.identifier;
    REQUIRE((window_info.capabilities & kTKPWindowCapabilityInput) == 0);
    count = 0;
    REQUIRE(scenes->enumerateWindows(interactive, count_window, &count) == kTKPStatusSuccess && count == 2);

    REQUIRE(scenes->activate(30, interactive) == kTKPStatusSuccess);
    pal->pumpEvents(0);
    REQUIRE(scenes->info(interactive, &info) == kTKPStatusSuccess && info.state == kTKPSceneStateActive);
    REQUIRE(scenes->info(standard, &info) == kTKPStatusSuccess && info.state == kTKPSceneStateInactive);
    REQUIRE(scenes->activate(31, presentation) == kTKPStatusUnsupported);
    REQUIRE(scenes->assignMonitor(32, presentation, 0) == kTKPStatusSuccess);
    pal->pumpEvents(0);
    REQUIRE(scenes->info(presentation, &info) == kTKPStatusSuccess && info.state == kTKPSceneStateDetached && info.identifier == presentation_id);
    REQUIRE(windows->info(external, &window_info) == kTKPStatusSuccess && !window_info.ready && !window_info.actualMonitor && window_info.identifier == external_id);
    REQUIRE(windows->info(editor, &window_info) == kTKPStatusSuccess && window_info.ready);
    uint32_t pixel = 0;
    TKPPixelBuffer buffer = { .size = sizeof buffer, .pixels = &pixel, .width = 1, .height = 1, .stride = 4, .format = kTKPPixelBgra8 };
    REQUIRE(display->present(external, &buffer) == kTKPStatusUnavailable);
    REQUIRE(scenes->assignMonitor(33, presentation, monitor) == kTKPStatusSuccess);
    pal->pumpEvents(0);
    REQUIRE(windows->info(external, &window_info) == kTKPStatusSuccess && window_info.ready && window_info.identifier == external_id);
    REQUIRE(display->present(external, &buffer) == kTKPStatusSuccess);
    REQUIRE(scenes->assignMonitor(34, presentation, monitor + 100) == kTKPStatusStale);
    REQUIRE(windows->assignMonitor(35, external, monitor) == kTKPStatusSuccess);
    pal->pumpEvents(0);
    REQUIRE(last_window_request == 35 && completed_window == external && window_status == kTKPStatusSuccess);

    TKPNativeSurface native = { .size = sizeof native };
    TKPSurfaceLeaseRef lease = NULL;
    REQUIRE(windows->acquireSurface(external, invalidated, NULL, &native, &lease) == kTKPStatusUnsupported && !lease);
    REQUIRE(windows->preferMode(36, external, mode, 60) == kTKPStatusUnsupported);
    TKPDisplayLinkRef link = NULL;
    REQUIRE(display->linkCreateForMonitor(monitor, frame, NULL, &link) == kTKPStatusSuccess && link);
    REQUIRE(display->linkIsValid(link) && display->linkTimingQuality(link) == kTKPDisplayTimingEstimated);
    display->linkStart(link);
    for (int i = 0; i < 8 && !frames; ++i) pal->pumpEvents(0.025);
    REQUIRE(frames > 0);
    display->linkDestroy(link);
    REQUIRE(display->linkCreateForMonitor(monitor + 100, frame, NULL, &link) == kTKPStatusStale);

    window_config.scene = interactive;
    TKPWindowRef canceled = NULL;
    REQUIRE(windows->createInScene(40, &window_config, &canceled) == kTKPStatusSuccess);
    pal->windowRequestRedraw(canceled);
    unsigned events_before = delivered;
    pal->windowDestroy(canceled);
    pal->pumpEvents(0);
    REQUIRE(last_window_request == 40 && window_status == kTKPStatusCanceled && delivered == events_before);
    REQUIRE(windows->info(canceled, &window_info) == kTKPStatusInvalid);
    REQUIRE(scenes->destroy(41, interactive) == kTKPStatusSuccess);
    REQUIRE(scenes->assignMonitor(42, interactive, monitor) == kTKPStatusInvalid);
    pal->pumpEvents(0);
    REQUIRE(last_scene_request == 41 && scene_status == kTKPStatusSuccess && changed_state == kTKPSceneStateDisconnected);
    REQUIRE(scenes->info(interactive, &info) == kTKPStatusInvalid);
    REQUIRE(windows->info(editor, &window_info) == kTKPStatusInvalid && windows->info(tool, &window_info) == kTKPStatusInvalid);
    REQUIRE(windows->info(external, &window_info) == kTKPStatusSuccess && window_info.ready);

    REQUIRE(scenes->destroy(43, presentation) == kTKPStatusSuccess);
    pal->pumpEvents(0);
    REQUIRE(windows->info(external, &window_info) == kTKPStatusInvalid);
    REQUIRE(windows->info(legacy, &window_info) == kTKPStatusSuccess);
    pal->windowDestroy(legacy);
    REQUIRE(scene_changed > 0 && window_changed > 0);
    scenes->stop();
    windows->stopSceneWindows();
    pal->shutdown();

    /* Retained snapshots remain immutable and identifiers cannot alias a new session. */
    REQUIRE(snapshot->monitors[0].identifier == monitor);
    REQUIRE(pal->windowCreate(&window_config.window, &legacy) == kTKPStatusSuccess);
    REQUIRE(!scenes->defaultScene());
    REQUIRE(pal->initialize(&host) == kTKPStatusSuccess);
    REQUIRE(windows->info(legacy, &window_info) == kTKPStatusSuccess && window_info.scene == scenes->defaultScene());
    pal->windowDestroy(legacy);
    REQUIRE(monitors->copySnapshot(&later) == kTKPStatusSuccess && later->monitors[0].identifier != monitor);
    REQUIRE(display->linkCreateForMonitor(monitor, frame, NULL, &link) == kTKPStatusStale);
    monitors->destroySnapshot(later);
    monitors->destroySnapshot(snapshot);
    pal->shutdown();
    puts("scene and monitor PAL tests passed");
    return 0;
}
