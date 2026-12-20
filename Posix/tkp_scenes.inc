/* Shared logical scene/window lifecycle and asynchronous request dispatch.
 * Native providers supply the placement, surface and monitor operations. */

static const TKPSceneCapabilities scene_capabilities =
    kTKPSceneCapabilityInteractive | kTKPSceneCapabilityPresentation |
    kTKPSceneCapabilityMultipleWindows | kTKPSceneCapabilityReassign | kTKPSceneCapabilityActivate;
#ifndef TKP_NATIVE_DESKTOP
static const TKPWindowCapabilities scene_window_capabilities =
    kTKPWindowCapabilityIndependent | kTKPWindowCapabilityPosition |
    kTKPWindowCapabilityResize | kTKPWindowCapabilityMoveMonitor |
    kTKPWindowCapabilityInput | kTKPWindowCapabilitySoftwarePresentation;
static const TKPMonitorCapabilities monitor_capabilities =
    kTKPMonitorCapabilityModes | kTKPMonitorCapabilityPresentation | kTKPMonitorCapabilityInteractive;

#else
static TKPSceneCapabilities desktop_scene_capabilities(void);
static TKPWindowCapabilities desktop_window_capabilities(TKPWindowRef window);
static TKPStatus desktop_scene_assign(TKPSceneRef scene, TKPMonitorID preferred);
static TKPStatus desktop_scene_activate(TKPSceneRef scene);
static TKPStatus desktop_window_apply(TKPWindowRef window, TKPMonitorID preferred);
static TKPStatus desktop_window_mode(TKPWindowRef window, TKPMonitorModeID mode, double refresh);
static void desktop_window_destroy(TKPWindowRef window, bool report);
static TKPStatus desktop_acquire_surface(TKPWindowRef window, TKPSurfaceInvalidation invalidate, void *context,
                                        TKPNativeSurface *surface, TKPSurfaceLeaseRef *lease);
static void desktop_release_surface(TKPSurfaceLeaseRef lease);
#endif

static TKPSceneHandler scene_handler;
static TKPWindowingHandler scene_window_handler;
static uint64_t scene_subscription, window_subscription;

#ifndef TKP_NATIVE_DESKTOP
static bool monitor_known(TKPMonitorID monitor) { return monitor && monitor == posix_monitor; }
static bool monitor_mode_known(TKPMonitorID monitor, TKPMonitorModeID mode) { return monitor_known(monitor) && mode == posix_mode; }

typedef struct posix_monitor_snapshot {
    TKPMonitorSnapshot snapshot;
    TKPMonitorInfo monitor;
    TKPMonitorMode mode;
} posix_monitor_snapshot;

static void monitor_snapshot_fill(posix_monitor_snapshot *value) {
    value->mode = (TKPMonitorMode) {
        .size = sizeof value->mode, .identifier = posix_mode,
        .width = 1024, .height = 768, .refreshRate = 60, .preferred = true,
    };
    value->monitor = (TKPMonitorInfo) {
        .size = sizeof value->monitor, .identifier = posix_monitor, .name = "POSIX virtual monitor",
        .kind = kTKPMonitorKindVirtual, .capabilities = monitor_capabilities,
        .fields = kTKPMonitorFieldBounds | kTKPMonitorFieldWorkArea | kTKPMonitorFieldPixels |
                  kTKPMonitorFieldScale | kTKPMonitorFieldRefresh | kTKPMonitorFieldRotation |
                  kTKPMonitorFieldPrimary | kTKPMonitorFieldEnabled | kTKPMonitorFieldMirror,
        .bounds = {{0, 0}, {1024, 768}}, .workArea = {{0, 0}, {1024, 768}},
        .pixelWidth = 1024, .pixelHeight = 768, .scale = 1, .refreshRate = 60,
        .rotation = kTKPMonitorRotationNormal, .primary = true, .enabled = true,
        .currentMode = posix_mode, .modes = &value->mode, .modeCount = 1,
    };
    value->snapshot = (TKPMonitorSnapshot) {
        .size = sizeof value->snapshot, .revision = posix_topology_revision,
        .capabilities = monitor_capabilities, .monitors = &value->monitor, .count = 1,
    };
}

static TKPStatus monitor_copy_snapshot(const TKPMonitorSnapshot **out) {
    if (!out) return kTKPStatusInvalid;
    if (!started) return kTKPStatusUnavailable;
    posix_monitor_snapshot *value = malloc(sizeof *value);
    if (!value) return kTKPStatusNoMemory;
    monitor_snapshot_fill(value);
    *out = &value->snapshot;
    return kTKPStatusSuccess;
}

static void monitor_destroy_snapshot(const TKPMonitorSnapshot *snapshot) { free((void *)snapshot); }
#endif

typedef struct monitor_task {
    uint64_t request;
    bool canceled;
    TKPMonitorRequest configuration;
    TKPMonitorCompletion complete;
    void *context;
    struct monitor_task *next;
    TKPMonitorConfiguration items[];
} monitor_task;
static monitor_task *monitor_tasks;

#ifdef TKP_NATIVE_MONITOR_CONFIGURATION
static TKPMonitorResult desktop_monitor_configure(const TKPMonitorRequest *configuration, uint64_t *transaction);
#endif

static TKPMonitorResult monitor_execute(const TKPMonitorRequest *configuration, uint64_t *transaction) {
    if (configuration->revision != posix_topology_revision)
        return kTKPMonitorResultStale;
    for (size_t i = 0; i < configuration->configurationCount; ++i) {
        const TKPMonitorConfiguration *item = &configuration->configurations[i];
        if (!monitor_known(item->monitor) ||
            ((item->changes & kTKPMonitorCapabilityConfigureMode) && !monitor_mode_known(item->monitor, item->mode)) ||
            ((item->changes & kTKPMonitorCapabilityConfigureMirror) && item->mirrorSource && !monitor_known(item->mirrorSource)))
            return kTKPMonitorResultStale;
    }
    if (configuration->operation == kTKPMonitorOperationValidate && !configuration->configurationCount)
        return kTKPMonitorResultSuccess;
#ifdef TKP_NATIVE_MONITOR_CONFIGURATION
    return desktop_monitor_configure(configuration, transaction);
#else
    (void)transaction;
    return kTKPMonitorResultUnsupported;
#endif
}

static void monitor_finish(void *context) {
    monitor_task *task = context;
    for (monitor_task **link = &monitor_tasks; *link; link = &(*link)->next) {
        if (*link == task) { *link = task->next; break; }
    }
    uint64_t transaction = 0;
    TKPMonitorResult result = task->canceled ? kTKPMonitorResultCanceled : monitor_execute(&task->configuration, &transaction);
    const TKPMonitorSnapshot *actual = NULL;
    TKPStatus snapshot_status = monitor_copy_snapshot(&actual);
    if (snapshot_status != kTKPStatusSuccess && result == kTKPMonitorResultSuccess)
        result = kTKPMonitorResultFailed;
    TKPMonitorReply reply = {
        .size = sizeof reply, .result = result, .transaction = transaction, .actual = actual,
    };
    task->complete(task->context, task->request, &reply);
    monitor_destroy_snapshot(actual);
}

static TKPStatus monitor_configure(uint64_t request, const TKPMonitorRequest *configuration,
                                    TKPMonitorCompletion complete, void *context) {
    if (!started) return kTKPStatusUnavailable;
    if (!configuration || configuration->size < sizeof *configuration || !complete ||
        (unsigned)configuration->operation > kTKPMonitorOperationRollback ||
        (configuration->configurationCount && !configuration->configurations) ||
        !isfinite(configuration->confirmationDuration) || configuration->confirmationDuration < 0 ||
        configuration->configurationCount > (SIZE_MAX - sizeof(monitor_task)) / sizeof(TKPMonitorConfiguration))
        return kTKPStatusInvalid;
#ifndef TKP_NATIVE_DESKTOP
    if (configuration->configurationCount > 1) return kTKPStatusInvalid;
#endif
    bool terminal = configuration->operation == kTKPMonitorOperationConfirm ||
                    configuration->operation == kTKPMonitorOperationRollback;
    if (terminal ? (!configuration->transaction || configuration->configurationCount) : configuration->transaction != 0)
        return kTKPStatusInvalid;
    for (size_t i = 0; i < configuration->configurationCount; ++i) {
        const TKPMonitorConfiguration *item = &configuration->configurations[i];
        const TKPMonitorCapabilities valid_changes =
            kTKPMonitorCapabilityConfigureMode | kTKPMonitorCapabilityConfigurePosition |
            kTKPMonitorCapabilityConfigureScale | kTKPMonitorCapabilityConfigureRotation |
            kTKPMonitorCapabilityConfigurePrimary | kTKPMonitorCapabilityConfigureEnabled |
            kTKPMonitorCapabilityConfigureMirror;
        if (item->size < sizeof *item || !item->monitor || !item->changes || (item->changes & ~valid_changes) ||
            ((item->changes & kTKPMonitorCapabilityConfigurePosition) &&
                (!isfinite(item->position.x) || !isfinite(item->position.y))) ||
            ((item->changes & kTKPMonitorCapabilityConfigureScale) && (!isfinite(item->scale) || item->scale <= 0)) ||
            ((item->changes & kTKPMonitorCapabilityConfigureRotation) && (unsigned)item->rotation > kTKPMonitorRotationFlipped270) ||
            ((item->changes & kTKPMonitorCapabilityConfigureMirror) && item->monitor == item->mirrorSource))
            return kTKPStatusInvalid;
        for (size_t j = 0; j < i; ++j)
            if (configuration->configurations[j].monitor == item->monitor) return kTKPStatusInvalid;
    }
    for (monitor_task *task = monitor_tasks; task; task = task->next)
        if (task->request == request) return kTKPStatusInvalid;
    monitor_task *task = calloc(1, sizeof *task + configuration->configurationCount * sizeof *task->items);
    if (!task) return kTKPStatusNoMemory;
    task->request = request;
    task->complete = complete;
    task->context = context;
    task->configuration = *configuration;
    if (configuration->configurationCount)
        memcpy(task->items, configuration->configurations, configuration->configurationCount * sizeof *task->items);
    task->configuration.configurations = task->items;
    TKPStatus status = posix_queue_callback(monitor_finish, task, free);
    if (status != kTKPStatusSuccess) { free(task); return status; }
    task->next = monitor_tasks;
    monitor_tasks = task;
    return kTKPStatusSuccess;
}

static void monitor_cancel(uint64_t request) {
    for (monitor_task *task = monitor_tasks; task; task = task->next)
        if (task->request == request) { task->canceled = true; return; }
}

static const TKPMonitorsInterface monitors_interface = {
    .size = sizeof(TKPMonitorsInterface), .version = kTKPMonitorsVersion,
    .copySnapshot = monitor_copy_snapshot, .destroySnapshot = monitor_destroy_snapshot,
    .configure = monitor_configure, .cancel = monitor_cancel,
};

static bool scene_known(TKPSceneRef scene) {
    for (TKPSceneRef item = scenes; item; item = item->next)
        if (item == scene) return !item->retired;
    return false;
}

static bool window_known(TKPWindowRef window) {
    for (TKPWindowRef item = windows; item; item = item->next)
        if (item == window) return true;
    return false;
}

static bool window_retired(TKPWindowRef window) {
    for (TKPWindowRef item = retired_windows; item; item = item->next)
        if (item == window) return true;
    return false;
}

static TKPSceneRef scene_allocate(TKPSceneRole role, TKPMonitorID preferred, const char *restoration) {
    TKPSceneRef scene = calloc(1, sizeof *scene);
    if (!scene) return NULL;
    if (restoration) {
        scene->restoration = copy_string(restoration);
        if (!scene->restoration) { free(scene); return NULL; }
    }
    scene->identifier = ++next_identity;
    scene->role = role;
    scene->preferred = preferred;
    scene->state = kTKPSceneStateConnecting;
    scene->next = scenes;
    scenes = scene;
    return scene;
}

static TKPStatus scene_system_initialize(void) {
    if (default_scene) return kTKPStatusSuccess;
#ifdef TKP_NATIVE_DESKTOP
    bool changed;
    TKPStatus status = monitors_refresh(0, &changed);
    if (status != kTKPStatusSuccess) return status;
#else
    posix_monitor = ++next_identity;
    posix_mode = ++next_identity;
    posix_topology_revision = ++next_identity;
#endif
    scene_session = ++next_identity;
    default_scene = scene_allocate(kTKPSceneRoleInteractive, 0, NULL);
    if (!default_scene) {
#ifdef TKP_NATIVE_DESKTOP
        monitors_shutdown();
#endif
        return kTKPStatusNoMemory;
    }
    default_scene->actual = posix_monitor;
#ifdef TKP_NATIVE_DESKTOP
    default_scene->state = kTKPSceneStateInactive;
#else
    default_scene->state = kTKPSceneStateActive;
#endif
    return kTKPStatusSuccess;
}

typedef enum scene_task_kind { scene_task_create, scene_task_destroy, scene_task_assign, scene_task_activate, scene_task_notification } scene_task_kind;
typedef struct scene_task {
    uint64_t request, subscription;
    scene_task_kind kind;
    TKPSceneRef scene;
    TKPMonitorID target;
    struct scene_task *next;
} scene_task;
static scene_task *scene_tasks;

typedef enum window_task_kind { window_task_create, window_task_assign, window_task_mode, window_task_notification } window_task_kind;
typedef struct window_task {
    uint64_t request, subscription;
    window_task_kind kind;
    TKPWindowRef window;
    TKPMonitorID target;
    TKPMonitorModeID mode;
    double refresh;
    struct window_task *next;
} window_task;
static window_task *window_tasks;

static void scene_system_shutdown(void) {
    while (retired_windows) {
        TKPWindowRef next = retired_windows->next;
        free(retired_windows);
        retired_windows = next;
    }
    while (scenes) {
        TKPSceneRef next = scenes->next;
        free(scenes->restoration);
        free(scenes);
        scenes = next;
    }
    default_scene = NULL;
#ifdef TKP_NATIVE_DESKTOP
    monitors_shutdown();
    posix_monitor = 0;
#else
    posix_monitor = posix_mode = 0;
#endif
    monitor_tasks = NULL;
    scene_tasks = NULL;
    window_tasks = NULL;
    memset(&scene_handler, 0, sizeof scene_handler);
    memset(&scene_window_handler, 0, sizeof scene_window_handler);
    ++scene_subscription;
    ++window_subscription;
}

static TKPStatus scene_info(TKPSceneRef scene, TKPSceneInfo *out) {
    if (!started) return kTKPStatusUnavailable;
    if (!out || out->size < sizeof *out || !scene_known(scene)) return kTKPStatusInvalid;
    size_t count = 0;
    for (TKPWindowRef window = windows; window; window = window->next)
        if (window->scene == scene) count++;
#ifdef TKP_NATIVE_DESKTOP
    TKPSceneCapabilities capabilities = desktop_scene_capabilities();
#else
    TKPSceneCapabilities capabilities = scene_capabilities;
#endif
    if (scene->role == kTKPSceneRolePresentation) capabilities &= ~(kTKPSceneCapabilityActivate | kTKPSceneCapabilityInteractive);
    else capabilities &= ~kTKPSceneCapabilityPresentation;
    *out = (TKPSceneInfo) {
        .size = sizeof *out, .identifier = scene->identifier, .role = scene->role,
        .state = scene->state, .capabilities = capabilities, .preferredMonitor = scene->preferred,
        .actualMonitor = scene->actual, .windowCount = count, .restorationIdentifier = scene->restoration,
    };
    return kTKPStatusSuccess;
}

static TKPStatus scene_window_info(TKPWindowRef window, TKPWindowInfo *out) {
    if (!started) return kTKPStatusUnavailable;
    if (!out || out->size < sizeof *out || !window_known(window)) return kTKPStatusInvalid;
#ifdef TKP_NATIVE_DESKTOP
    TKPWindowCapabilities capabilities = desktop_window_capabilities(window);
#else
    TKPWindowCapabilities capabilities = scene_window_capabilities;
#endif
    if (window->scene && window->scene->role == kTKPSceneRolePresentation) capabilities &= ~kTKPWindowCapabilityInput;
    *out = (TKPWindowInfo) {
        .size = sizeof *out, .identifier = window->identifier, .scene = window->scene,
        .preferredMonitor = window->preferred_monitor, .actualMonitor = window->actual_monitor,
        .capabilities = capabilities, .ready = window->ready,
#ifdef TKP_NATIVE_DESKTOP
        .surfaceState = window->surface_state, .surfaceGeneration = window->surface_generation,
#else
        .surfaceState = kTKPSurfaceStateUnavailable,
#endif
    };
    return kTKPStatusSuccess;
}

static void scene_report(TKPSceneRef scene, uint64_t subscription) {
    if (subscription != scene_subscription || !scene_handler.changed) return;
    TKPSceneInfo info = { .size = sizeof info };
    if (scene_info(scene, &info) == kTKPStatusSuccess)
        scene_handler.changed(scene_handler.context, scene, &info);
}

static void scene_window_report(TKPWindowRef window, uint64_t subscription) {
    if (subscription != window_subscription || !scene_window_handler.changed) return;
    TKPWindowInfo info = { .size = sizeof info };
    if (scene_window_info(window, &info) == kTKPStatusSuccess)
        scene_window_handler.changed(scene_window_handler.context, window, &info);
}

static TKPStatus scene_start(const TKPSceneHandler *handler) {
    if (!started) return kTKPStatusUnavailable;
    if (!handler || handler->size < sizeof *handler || !handler->finished) return kTKPStatusInvalid;
    if (scene_handler.finished) return kTKPStatusInvalid;
    scene_handler = *handler;
    ++scene_subscription;
    return kTKPStatusSuccess;
}

static void scene_stop(void) {
    memset(&scene_handler, 0, sizeof scene_handler);
    ++scene_subscription;
}

static TKPSceneCapabilities scene_get_capabilities(void) {
#ifdef TKP_NATIVE_DESKTOP
    return desktop_scene_capabilities();
#else
    return scene_capabilities;
#endif
}
static TKPSceneRef scene_default(void) { return started ? default_scene : NULL; }

static bool scene_request_pending(uint64_t request) {
    for (scene_task *task = scene_tasks; task; task = task->next)
        if (task->kind != scene_task_notification && task->request == request && task->subscription == scene_subscription) return true;
    return false;
}

static TKPStatus scene_apply_assignment(TKPSceneRef scene, TKPMonitorID preferred) {
    if (preferred && !monitor_known(preferred)) return kTKPStatusStale;
#ifdef TKP_NATIVE_DESKTOP
    return desktop_scene_assign(scene, preferred);
#else
    /* Materialize the callback targets before changing state: on allocation
     * failure the scene and its windows retain their previous assignment. */
    size_t count = 0;
    for (TKPWindowRef window = windows; window; window = window->next)
        if (window->scene == scene) count++;
    TKPWindowRef *snapshot = NULL;
    if (count && scene_window_handler.changed) {
        snapshot = calloc(count, sizeof *snapshot);
        if (!snapshot) return kTKPStatusNoMemory;
    }
    scene->preferred = preferred;
    scene->actual = scene->role == kTKPSceneRolePresentation && !preferred ? 0 : posix_monitor;
    if (!scene->actual) scene->state = kTKPSceneStateDetached;
    else if (scene->state == kTKPSceneStateDetached || scene->state == kTKPSceneStateConnecting)
        scene->state = kTKPSceneStateInactive;
    size_t index = 0;
    for (TKPWindowRef window = windows; window; window = window->next) {
        if (window->scene != scene) continue;
        window->actual_monitor = scene->actual;
        window->ready = scene->actual != 0;
        if (snapshot) snapshot[index++] = window;
    }
    if (snapshot) {
        uint64_t subscription = window_subscription;
        for (index = 0; index < count; ++index) scene_window_report(snapshot[index], subscription);
        free(snapshot);
    }
    return kTKPStatusSuccess;
#endif
}

#ifndef TKP_NATIVE_DESKTOP
static void scene_activate_now(TKPSceneRef scene, uint64_t subscription) {
    uint64_t session = scene_session;
    for (TKPSceneRef item = scenes; item; item = item->next) {
        if (item != scene && !item->retired && item->state == kTKPSceneStateActive) {
            item->state = kTKPSceneStateInactive;
            scene_report(item, subscription);
            if (!started || scene_session != session) return;
        }
    }
    scene->state = kTKPSceneStateActive;
}
#endif

static void scene_finish(void *context) {
    scene_task *task = context;
    for (scene_task **link = &scene_tasks; *link; link = &(*link)->next) {
        if (*link == task) { *link = task->next; break; }
    }
    TKPSceneRef scene = task->scene;
    uint64_t session = scene_session;
    TKPStatus status = kTKPStatusSuccess;
    if (!scene_known(scene)) status = kTKPStatusCanceled;
    else switch (task->kind) {
        case scene_task_create:
#ifdef TKP_NATIVE_DESKTOP
            if (scene->preferred && !monitor_known(scene->preferred)) {
                scene->state = kTKPSceneStateDetached;
                status = kTKPStatusStale;
            } else {
                scene->actual = scene->preferred ? scene->preferred : posix_monitor;
                if (scene->role == kTKPSceneRolePresentation) scene->presentation_target = scene->actual;
                scene->state = scene->actual ? kTKPSceneStateInactive : kTKPSceneStateDetached;
            }
#else
            scene->actual = posix_monitor;
            scene->state = kTKPSceneStateInactive;
#endif
            break;
        case scene_task_assign:
            status = scene_apply_assignment(scene, task->target);
            break;
        case scene_task_activate:
#ifdef TKP_NATIVE_DESKTOP
            status = desktop_scene_activate(scene);
#else
            scene_activate_now(scene, task->subscription);
#endif
            break;
        case scene_task_destroy: {
            for (;;) {
                TKPWindowRef child = NULL;
                for (TKPWindowRef item = windows; item; item = item->next) {
                    if (item->scene == scene) { child = item; break; }
                }
                if (!child) break;
#ifdef TKP_NATIVE_DESKTOP
                desktop_window_destroy(child, true);
#else
                child->ready = false;
                child->actual_monitor = 0;
                scene_window_report(child, window_subscription);
                posix_window_destroy(child);
#endif
                if (!started || scene_session != session) return;
            }
            scene->actual = 0;
            scene->state = kTKPSceneStateDisconnected;
            break;
        }
        case scene_task_notification: break;
    }
    if (!started || scene_session != session) return;
    if (scene_known(scene)) scene_report(scene, task->subscription);
    if (task->kind != scene_task_notification && task->subscription == scene_subscription && scene_handler.finished)
        scene_handler.finished(scene_handler.context, task->request, scene, status);
    if (started && scene_session == session && task->kind == scene_task_destroy && status == kTKPStatusSuccess && scene_known(scene)) scene->retired = true;
}

static TKPStatus scene_submit(scene_task_kind kind, uint64_t request, TKPSceneRef scene, TKPMonitorID target) {
    if (kind != scene_task_notification && (!scene_handler.finished || scene_request_pending(request)))
        return kTKPStatusInvalid;
    scene_task *task = calloc(1, sizeof *task);
    if (!task) return kTKPStatusNoMemory;
    *task = (scene_task) { .request = request, .subscription = scene_subscription, .kind = kind, .scene = scene, .target = target };
    TKPStatus status = posix_queue_callback(scene_finish, task, free);
    if (status != kTKPStatusSuccess) { free(task); return status; }
    task->next = scene_tasks;
    scene_tasks = task;
    return kTKPStatusSuccess;
}

static TKPStatus scene_create(uint64_t request, const TKPSceneConfiguration *configuration, TKPSceneRef *out) {
    if (!started) return kTKPStatusUnavailable;
    if (!configuration || configuration->size < sizeof *configuration || !out ||
        (unsigned)configuration->role > kTKPSceneRolePresentation || !scene_handler.finished ||
        scene_request_pending(request)) return kTKPStatusInvalid;
    if (configuration->monitor && !monitor_known(configuration->monitor)) return kTKPStatusStale;
    TKPSceneRef scene = scene_allocate(configuration->role, configuration->monitor, configuration->restorationIdentifier);
    if (!scene) return kTKPStatusNoMemory;
    TKPStatus status = scene_submit(scene_task_create, request, scene, configuration->monitor);
    if (status != kTKPStatusSuccess) { scenes = scene->next; free(scene->restoration); free(scene); return status; }
    *out = scene;
    return kTKPStatusSuccess;
}

static TKPStatus scene_destroy(uint64_t request, TKPSceneRef scene) {
    if (!scene_known(scene) || scene->closing || scene == default_scene) return kTKPStatusInvalid;
    TKPStatus status = scene_submit(scene_task_destroy, request, scene, 0);
    if (status == kTKPStatusSuccess) scene->closing = true;
    return status;
}

static TKPStatus scene_assign_monitor(uint64_t request, TKPSceneRef scene, TKPMonitorID monitor) {
    if (!scene_known(scene) || scene->closing) return kTKPStatusInvalid;
    if (monitor && !monitor_known(monitor)) return kTKPStatusStale;
    return scene_submit(scene_task_assign, request, scene, monitor);
}

static TKPStatus scene_activate(uint64_t request, TKPSceneRef scene) {
    if (!scene_known(scene) || scene->closing) return kTKPStatusInvalid;
    if (scene->role != kTKPSceneRoleInteractive || !(scene_get_capabilities() & kTKPSceneCapabilityActivate)) return kTKPStatusUnsupported;
    return scene_submit(scene_task_activate, request, scene, 0);
}

static TKPStatus scene_enumerate(bool (*callback)(void *, TKPSceneRef, const TKPSceneInfo *), void *context) {
    if (!started) return kTKPStatusUnavailable;
    if (!callback) return kTKPStatusInvalid;
    for (TKPSceneRef scene = scenes; scene; scene = scene->next) {
        TKPSceneInfo info = { .size = sizeof info };
        if (scene_info(scene, &info) == kTKPStatusSuccess && !callback(context, scene, &info)) break;
    }
    return kTKPStatusSuccess;
}

static TKPStatus scene_enumerate_windows(TKPSceneRef scene, bool (*callback)(void *, TKPWindowRef), void *context) {
    if (!started) return kTKPStatusUnavailable;
    if (!callback || !scene_known(scene)) return kTKPStatusInvalid;
    size_t count = 0;
    for (TKPWindowRef item = windows; item; item = item->next) if (item->scene == scene) count++;
    if (!count) return kTKPStatusSuccess;
    TKPWindowRef *snapshot = calloc(count, sizeof *snapshot);
    if (!snapshot) return kTKPStatusNoMemory;
    size_t index = 0;
    for (TKPWindowRef item = windows; item; item = item->next) if (item->scene == scene) snapshot[index++] = item;
    for (index = 0; index < count; ++index)
        if (window_known(snapshot[index]) && !callback(context, snapshot[index])) break;
    free(snapshot);
    return kTKPStatusSuccess;
}

static const TKPScenesInterface scenes_interface = {
    .size = sizeof(TKPScenesInterface), .version = kTKPScenesVersion,
    .start = scene_start, .stop = scene_stop, .capabilities = scene_get_capabilities,
    .defaultScene = scene_default, .create = scene_create, .destroy = scene_destroy,
    .assignMonitor = scene_assign_monitor, .activate = scene_activate, .info = scene_info,
    .enumerate = scene_enumerate, .enumerateWindows = scene_enumerate_windows,
};

static TKPStatus scene_windows_start(const TKPWindowingHandler *handler) {
    if (!started) return kTKPStatusUnavailable;
    if (!handler || handler->size < sizeof *handler || !handler->finished || scene_window_handler.finished)
        return kTKPStatusInvalid;
    scene_window_handler = *handler;
    ++window_subscription;
    return kTKPStatusSuccess;
}

static void scene_windows_stop(void) {
    memset(&scene_window_handler, 0, sizeof scene_window_handler);
    ++window_subscription;
}

static bool window_request_pending(uint64_t request) {
    for (window_task *task = window_tasks; task; task = task->next)
        if (task->kind != window_task_notification && task->request == request && task->subscription == window_subscription) return true;
    return false;
}

static void scene_window_finish(void *context) {
    window_task *task = context;
    for (window_task **link = &window_tasks; *link; link = &(*link)->next) {
        if (*link == task) { *link = task->next; break; }
    }
    TKPWindowRef window = task->window;
    TKPStatus status = kTKPStatusSuccess;
    if (!window_known(window)) status = kTKPStatusCanceled;
    else {
#ifdef TKP_NATIVE_DESKTOP
        if (task->kind == window_task_create || task->kind == window_task_assign)
            status = desktop_window_apply(window, task->kind == window_task_create ? window->preferred_monitor : task->target);
        else if (task->kind == window_task_mode)
            status = desktop_window_mode(window, task->mode, task->refresh);
#else
        if (task->kind == window_task_assign) window->preferred_monitor = task->target;
        window->actual_monitor = window->scene->actual;
        window->ready = window->actual_monitor != 0;
#endif
        scene_window_report(window, task->subscription);
        if (!window_known(window)) status = kTKPStatusCanceled;
    }
    if (task->kind != window_task_notification && task->subscription == window_subscription && scene_window_handler.finished)
        scene_window_handler.finished(scene_window_handler.context, task->request, window, status);
}

static TKPStatus scene_window_submit(window_task_kind kind, uint64_t request, TKPWindowRef window, TKPMonitorID target,
                                     TKPMonitorModeID mode, double refresh) {
    if (kind != window_task_notification && (!scene_window_handler.finished || window_request_pending(request))) return kTKPStatusInvalid;
    window_task *task = calloc(1, sizeof *task);
    if (!task) return kTKPStatusNoMemory;
    *task = (window_task) { .request = request, .subscription = window_subscription, .kind = kind, .window = window, .target = target, .mode = mode, .refresh = refresh };
    TKPStatus status = posix_queue_callback(scene_window_finish, task, free);
    if (status != kTKPStatusSuccess) { free(task); return status; }
    task->next = window_tasks;
    window_tasks = task;
    return kTKPStatusSuccess;
}

static TKPStatus scene_window_create(uint64_t request, const TKPSceneWindowConfiguration *configuration, TKPWindowRef *out) {
    if (!started) return kTKPStatusUnavailable;
    if (!configuration || configuration->size < sizeof *configuration || configuration->window.size < sizeof configuration->window ||
        !out || !scene_window_handler.finished || window_request_pending(request) ||
        (unsigned)configuration->role > kTKPWindowRoleUtility) return kTKPStatusInvalid;
    TKPSceneRef scene = configuration->scene ? configuration->scene : default_scene;
    if (!scene_known(scene) || scene->closing) return kTKPStatusInvalid;
    if (configuration->monitor && !monitor_known(configuration->monitor)) return kTKPStatusStale;
#ifdef TKP_NATIVE_DESKTOP
    if (configuration->role == kTKPWindowRolePopup &&
        (!(configuration->anchor.origin.x >= INT_MIN && configuration->anchor.origin.x <= INT_MAX) ||
         !(configuration->anchor.origin.y + configuration->anchor.size.height >= INT_MIN &&
           configuration->anchor.origin.y + configuration->anchor.size.height <= INT_MAX))) return kTKPStatusInvalid;
#endif
    if (configuration->parent && (!window_known(configuration->parent) || configuration->parent->scene != scene)) return kTKPStatusInvalid;
    if ((configuration->role == kTKPWindowRoleDialog || configuration->role == kTKPWindowRolePopup) && !configuration->parent)
        return kTKPStatusInvalid;
    TKPWindowRef window;
    TKPStatus status = posix_window_create(&configuration->window, &window);
    if (status != kTKPStatusSuccess) return status;
    window->scene = scene;
    window->parent = configuration->parent;
    window->role = configuration->role;
#ifdef TKP_NATIVE_DESKTOP
    window->anchor = configuration->anchor;
#endif
    window->preferred_monitor = configuration->monitor;
    window->actual_monitor = 0;
    window->ready = false;
    status = scene_window_submit(window_task_create, request, window, 0, 0, 0);
    if (status != kTKPStatusSuccess) { posix_window_destroy(window); return status; }
    *out = window;
    return kTKPStatusSuccess;
}

static TKPStatus scene_window_assign_monitor(uint64_t request, TKPWindowRef window, TKPMonitorID monitor) {
    if (!window_known(window) || window->scene->closing) return kTKPStatusInvalid;
    if (monitor && !monitor_known(monitor)) return kTKPStatusStale;
    return scene_window_submit(window_task_assign, request, window, monitor, 0, 0);
}

static TKPStatus scene_window_prefer_mode(uint64_t request, TKPWindowRef window, TKPMonitorModeID mode, double refresh_rate) {
#ifdef TKP_NATIVE_DESKTOP
    if (!window_known(window) || !(refresh_rate >= 0) || refresh_rate > 10000) return kTKPStatusInvalid;
    if (mode && !monitor_mode_known(window->actual_monitor, mode)) return kTKPStatusStale;
    return scene_window_submit(window_task_mode, request, window, 0, mode, refresh_rate);
#else
    (void)request; (void)mode; (void)refresh_rate;
    return window_known(window) ? kTKPStatusUnsupported : kTKPStatusInvalid;
#endif
}

static TKPStatus scene_window_acquire_surface(TKPWindowRef window, TKPSurfaceInvalidation invalidate, void *context,
                                              TKPNativeSurface *surface, TKPSurfaceLeaseRef *lease) {
#ifdef TKP_NATIVE_DESKTOP
    return desktop_acquire_surface(window, invalidate, context, surface, lease);
#else
    (void)invalidate; (void)context; (void)surface; (void)lease;
    pthread_mutex_lock(&lock);
    bool known = window_known(window);
    pthread_mutex_unlock(&lock);
    return known ? kTKPStatusUnsupported : kTKPStatusInvalid;
#endif
}

static void scene_window_release_surface(TKPSurfaceLeaseRef lease) {
#ifdef TKP_NATIVE_DESKTOP
    desktop_release_surface(lease);
#else
    (void)lease;
#endif
}

static void scene_window_activated(TKPWindowRef window) {
    if (!window_known(window) || !scene_known(window->scene) || window->scene->role != kTKPSceneRoleInteractive) return;
    TKPSceneRef scene = window->scene;
    for (TKPSceneRef item = scenes; item; item = item->next) {
        if (item != scene && !item->retired && item->state == kTKPSceneStateActive) {
            item->state = kTKPSceneStateInactive;
            if (scene_handler.changed) (void)scene_submit(scene_task_notification, 0, item, 0);
        }
    }
    if (scene->state != kTKPSceneStateActive) {
        scene->state = kTKPSceneStateActive;
        if (scene_handler.changed) (void)scene_submit(scene_task_notification, 0, scene, 0);
    }
}
