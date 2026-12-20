/* Headless scene and monitor model. Compiled into the POSIX provider so the
 * contract is testable without a compositor, device or graphics framework. */

static const TKPSceneCapabilities scene_capabilities =
    kTKPSceneCapabilityInteractive | kTKPSceneCapabilityPresentation |
    kTKPSceneCapabilityMultipleWindows | kTKPSceneCapabilityReassign | kTKPSceneCapabilityActivate;
static const TKPWindowCapabilities scene_window_capabilities =
    kTKPWindowCapabilityIndependent | kTKPWindowCapabilityPosition |
    kTKPWindowCapabilityResize | kTKPWindowCapabilityMoveMonitor |
    kTKPWindowCapabilityInput | kTKPWindowCapabilitySoftwarePresentation;
static const TKPMonitorCapabilities monitor_capabilities =
    kTKPMonitorCapabilityModes | kTKPMonitorCapabilityPresentation | kTKPMonitorCapabilityInteractive;

static TKPSceneHandler scene_handler;
static TKPWindowingHandler scene_window_handler;
static uint64_t scene_subscription, window_subscription;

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

typedef struct monitor_task {
    uint64_t request;
    TKPMonitorResult result;
    TKPMonitorCompletion complete;
    void *context;
    struct monitor_task *next;
} monitor_task;
static monitor_task *monitor_tasks;

static void monitor_finish(void *context) {
    monitor_task *task = context;
    for (monitor_task **link = &monitor_tasks; *link; link = &(*link)->next) {
        if (*link == task) { *link = task->next; break; }
    }
    posix_monitor_snapshot actual;
    monitor_snapshot_fill(&actual);
    TKPMonitorReply reply = {
        .size = sizeof reply, .result = task->result, .actual = &actual.snapshot,
    };
    task->complete(task->context, task->request, &reply);
}

static TKPStatus monitor_configure(uint64_t request, const TKPMonitorRequest *configuration,
                                    TKPMonitorCompletion complete, void *context) {
    if (!started) return kTKPStatusUnavailable;
    if (!configuration || configuration->size < sizeof *configuration || !complete ||
        (unsigned)configuration->operation > kTKPMonitorOperationRollback ||
        (configuration->configurationCount && !configuration->configurations)) return kTKPStatusInvalid;
    if (configuration->configurationCount > 1) return kTKPStatusInvalid;
    if (configuration->configurationCount) {
        const TKPMonitorConfiguration *item = configuration->configurations;
        const TKPMonitorCapabilities valid_changes =
            kTKPMonitorCapabilityConfigureMode | kTKPMonitorCapabilityConfigurePosition |
            kTKPMonitorCapabilityConfigureScale | kTKPMonitorCapabilityConfigureRotation |
            kTKPMonitorCapabilityConfigurePrimary | kTKPMonitorCapabilityConfigureEnabled |
            kTKPMonitorCapabilityConfigureMirror;
        if (item->size < sizeof *item || !item->monitor || !item->changes || (item->changes & ~valid_changes))
            return kTKPStatusInvalid;
    }
    for (monitor_task *task = monitor_tasks; task; task = task->next)
        if (task->request == request) return kTKPStatusInvalid;
    /* The synthetic monitor cannot be reconfigured, but accepts a request
     * and reports the actual state, including stale revisions and cancellation. */
    monitor_task *task = calloc(1, sizeof *task);
    if (!task) return kTKPStatusNoMemory;
    task->request = request;
    task->complete = complete;
    task->context = context;
    if (configuration->revision != posix_topology_revision) task->result = kTKPMonitorResultStale;
    else if (configuration->configurationCount && configuration->configurations[0].monitor != posix_monitor) task->result = kTKPMonitorResultStale;
    else if (configuration->operation == kTKPMonitorOperationValidate && !configuration->configurationCount)
        task->result = kTKPMonitorResultSuccess;
    else task->result = kTKPMonitorResultUnsupported;
    TKPStatus status = posix_queue_callback(monitor_finish, task, free);
    if (status != kTKPStatusSuccess) { free(task); return status; }
    task->next = monitor_tasks;
    monitor_tasks = task;
    return kTKPStatusSuccess;
}

static void monitor_cancel(uint64_t request) {
    for (monitor_task *task = monitor_tasks; task; task = task->next)
        if (task->request == request) { task->result = kTKPMonitorResultCanceled; return; }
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
    posix_monitor = ++next_identity;
    posix_mode = ++next_identity;
    posix_topology_revision = ++next_identity;
    default_scene = scene_allocate(kTKPSceneRoleInteractive, 0, NULL);
    if (!default_scene) return kTKPStatusNoMemory;
    default_scene->actual = posix_monitor;
    default_scene->state = kTKPSceneStateActive;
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

typedef enum window_task_kind { window_task_create, window_task_assign } window_task_kind;
typedef struct window_task {
    uint64_t request, subscription;
    window_task_kind kind;
    TKPWindowRef window;
    TKPMonitorID target;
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
    posix_monitor = posix_mode = 0;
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
    TKPSceneCapabilities capabilities = scene_capabilities;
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
    TKPWindowCapabilities capabilities = scene_window_capabilities;
    if (window->scene && window->scene->role == kTKPSceneRolePresentation) capabilities &= ~kTKPWindowCapabilityInput;
    *out = (TKPWindowInfo) {
        .size = sizeof *out, .identifier = window->identifier, .scene = window->scene,
        .preferredMonitor = window->preferred_monitor, .actualMonitor = window->actual_monitor,
        .capabilities = capabilities, .surfaceState = kTKPSurfaceStateUnavailable, .ready = window->ready,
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

static TKPSceneCapabilities scene_get_capabilities(void) { return scene_capabilities; }
static TKPSceneRef scene_default(void) { return started ? default_scene : NULL; }

static bool scene_request_pending(uint64_t request) {
    for (scene_task *task = scene_tasks; task; task = task->next)
        if (task->kind != scene_task_notification && task->request == request && task->subscription == scene_subscription) return true;
    return false;
}

static TKPStatus scene_apply_assignment(TKPSceneRef scene, TKPMonitorID preferred) {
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
}

static void scene_activate_now(TKPSceneRef scene, uint64_t subscription) {
    for (TKPSceneRef item = scenes; item; item = item->next) {
        if (item != scene && !item->retired && item->state == kTKPSceneStateActive) {
            item->state = kTKPSceneStateInactive;
            scene_report(item, subscription);
        }
    }
    scene->state = kTKPSceneStateActive;
}

static void scene_finish(void *context) {
    scene_task *task = context;
    for (scene_task **link = &scene_tasks; *link; link = &(*link)->next) {
        if (*link == task) { *link = task->next; break; }
    }
    TKPSceneRef scene = task->scene;
    TKPStatus status = kTKPStatusSuccess;
    if (!scene_known(scene)) status = kTKPStatusCanceled;
    else switch (task->kind) {
        case scene_task_create:
            scene->actual = posix_monitor;
            scene->state = kTKPSceneStateInactive;
            break;
        case scene_task_assign:
            status = scene_apply_assignment(scene, task->target);
            break;
        case scene_task_activate:
            scene_activate_now(scene, task->subscription);
            break;
        case scene_task_destroy: {
            for (;;) {
                TKPWindowRef child = NULL;
                for (TKPWindowRef item = windows; item; item = item->next) {
                    if (item->scene == scene) { child = item; break; }
                }
                if (!child) break;
                child->ready = false;
                child->actual_monitor = 0;
                scene_window_report(child, window_subscription);
                posix_window_destroy(child);
            }
            scene->actual = 0;
            scene->state = kTKPSceneStateDisconnected;
            break;
        }
        case scene_task_notification: break;
    }
    if (status == kTKPStatusSuccess) scene_report(scene, task->subscription);
    if (task->kind != scene_task_notification && task->subscription == scene_subscription && scene_handler.finished)
        scene_handler.finished(scene_handler.context, task->request, scene, status);
    if (task->kind == scene_task_destroy && status == kTKPStatusSuccess && scene_known(scene)) scene->retired = true;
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
    if (configuration->monitor && configuration->monitor != posix_monitor) return kTKPStatusStale;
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
    if (monitor && monitor != posix_monitor) return kTKPStatusStale;
    return scene_submit(scene_task_assign, request, scene, monitor);
}

static TKPStatus scene_activate(uint64_t request, TKPSceneRef scene) {
    if (!scene_known(scene) || scene->closing) return kTKPStatusInvalid;
    if (scene->role != kTKPSceneRoleInteractive) return kTKPStatusUnsupported;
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
        if (task->request == request && task->subscription == window_subscription) return true;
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
        if (task->kind == window_task_assign) window->preferred_monitor = task->target;
        window->actual_monitor = window->scene->actual;
        window->ready = window->actual_monitor != 0;
        scene_window_report(window, task->subscription);
        if (!window_known(window)) status = kTKPStatusCanceled;
    }
    if (task->subscription == window_subscription && scene_window_handler.finished)
        scene_window_handler.finished(scene_window_handler.context, task->request, window, status);
}

static TKPStatus scene_window_submit(window_task_kind kind, uint64_t request, TKPWindowRef window, TKPMonitorID target) {
    if (!scene_window_handler.finished || window_request_pending(request)) return kTKPStatusInvalid;
    window_task *task = calloc(1, sizeof *task);
    if (!task) return kTKPStatusNoMemory;
    *task = (window_task) { .request = request, .subscription = window_subscription, .kind = kind, .window = window, .target = target };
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
    if (configuration->monitor && configuration->monitor != posix_monitor) return kTKPStatusStale;
    if (configuration->parent && (!window_known(configuration->parent) || configuration->parent->scene != scene)) return kTKPStatusInvalid;
    if ((configuration->role == kTKPWindowRoleDialog || configuration->role == kTKPWindowRolePopup) && !configuration->parent)
        return kTKPStatusInvalid;
    TKPWindowRef window;
    TKPStatus status = posix_window_create(&configuration->window, &window);
    if (status != kTKPStatusSuccess) return status;
    window->scene = scene;
    window->parent = configuration->parent;
    window->role = configuration->role;
    window->preferred_monitor = configuration->monitor;
    window->actual_monitor = 0;
    window->ready = false;
    status = scene_window_submit(window_task_create, request, window, 0);
    if (status != kTKPStatusSuccess) { posix_window_destroy(window); return status; }
    *out = window;
    return kTKPStatusSuccess;
}

static TKPStatus scene_window_assign_monitor(uint64_t request, TKPWindowRef window, TKPMonitorID monitor) {
    if (!window_known(window) || window->scene->closing) return kTKPStatusInvalid;
    if (monitor && monitor != posix_monitor) return kTKPStatusStale;
    return scene_window_submit(window_task_assign, request, window, monitor);
}

static TKPStatus scene_window_prefer_mode(uint64_t request, TKPWindowRef window, TKPMonitorModeID mode, double refresh_rate) {
    (void)request; (void)mode; (void)refresh_rate;
    return window_known(window) ? kTKPStatusUnsupported : kTKPStatusInvalid;
}

static TKPStatus scene_window_acquire_surface(TKPWindowRef window, TKPSurfaceInvalidation invalidate, void *context,
                                              TKPNativeSurface *surface, TKPSurfaceLeaseRef *lease) {
    (void)invalidate; (void)context; (void)surface; (void)lease;
    pthread_mutex_lock(&lock);
    bool known = window_known(window);
    pthread_mutex_unlock(&lock);
    return known ? kTKPStatusUnsupported : kTKPStatusInvalid;
}

static void scene_window_release_surface(TKPSurfaceLeaseRef lease) { (void)lease; }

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
