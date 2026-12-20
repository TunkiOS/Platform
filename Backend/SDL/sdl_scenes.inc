/* Native SDL window hosts for the shared logical scene model. All SDL calls
 * stay on the PAL/UI thread. Only acquisition and release use the PAL lock. */
struct __TKPSurfaceLease {
    TKPWindowRef window;
    TKPSurfaceInvalidation invalidate;
    void *context;
    bool notifying, released;
    TKPSurfaceLeaseRef next;
};
static pthread_cond_t surface_released = PTHREAD_COND_INITIALIZER;

static TKPStatus desktop_acquire_surface(TKPWindowRef window, TKPSurfaceInvalidation invalidate, void *context,
                                        TKPNativeSurface *surface, TKPSurfaceLeaseRef *out) {
    if (!invalidate || !surface || surface->size < sizeof *surface || !out) return kTKPStatusInvalid;
    TKPSurfaceLeaseRef lease = calloc(1, sizeof *lease);
    if (!lease) return kTKPStatusNoMemory;
    pthread_mutex_lock(&lock);
    if (!started || !window_known(window) || window->surface_state != kTKPSurfaceStateReady) {
        pthread_mutex_unlock(&lock);
        free(lease);
        return kTKPStatusUnavailable;
    }
    *lease = (struct __TKPSurfaceLease) {
        .window = window, .invalidate = invalidate, .context = context, .next = window->leases,
    };
    window->leases = lease;
    *surface = (TKPNativeSurface) {
        .size = sizeof *surface, .kind = kTKPSurfaceSDL, .handle = window->native,
        .generation = window->surface_generation,
        .pixelWidth = window->pixel_width, .pixelHeight = window->pixel_height,
    };
    *out = lease;
    pthread_mutex_unlock(&lock);
    return kTKPStatusSuccess;
}

static void desktop_release_surface(TKPSurfaceLeaseRef lease) {
    if (!lease) return;
    pthread_mutex_lock(&lock);
    if (lease->notifying) {
        lease->released = true;
        pthread_cond_signal(&surface_released);
    } else {
        TKPSurfaceLeaseRef *link = &lease->window->leases;
        while (*link != lease) link = &(*link)->next;
        *link = lease->next;
        free(lease);
    }
    pthread_mutex_unlock(&lock);
}

static void desktop_invalidate_surface(TKPWindowRef window) {
    pthread_mutex_lock(&lock);
    window->surface_state = kTKPSurfaceStateInvalidating;
    while (window->leases) {
        TKPSurfaceLeaseRef lease = window->leases;
        lease->notifying = true;
        pthread_mutex_unlock(&lock);
        lease->invalidate(lease->context, lease);
        pthread_mutex_lock(&lock);
        /* The callback must quiesce and release this lease. Release can run
         * on the renderer thread and does not wait for this callback. */
        while (!lease->released) pthread_cond_wait(&surface_released, &lock);
        window->leases = lease->next;
        free(lease);
    }
    window->surface_state = kTKPSurfaceStateUnavailable;
    pthread_mutex_unlock(&lock);
}

static bool desktop_publish_surface(TKPWindowRef window) {
    int width = 0, height = 0;
    if (!SDL_GetWindowSizeInPixels(native_window(window), &width, &height) || width <= 0 || height <= 0) {
        bool changed = window->surface_state == kTKPSurfaceStateReady;
        if (changed) desktop_invalidate_surface(window);
        return changed;
    }
    bool changed = window->surface_state != kTKPSurfaceStateReady ||
        window->pixel_width != (uint32_t)width || window->pixel_height != (uint32_t)height;
    if (!changed) return false;
    desktop_invalidate_surface(window);
    pthread_mutex_lock(&lock);
    window->pixel_width = (uint32_t)width;
    window->pixel_height = (uint32_t)height;
    window->surface_generation = ++next_identity;
    window->surface_state = kTKPSurfaceStateReady;
    pthread_mutex_unlock(&lock);
    return true;
}

static bool desktop_wayland(void) {
    const char *driver = SDL_GetCurrentVideoDriver();
    return driver && !strcmp(driver, "wayland");
}
static bool desktop_presentation(TKPWindowRef window) {
    return window->scene && window->scene->role == kTKPSceneRolePresentation;
}
static TKPSceneCapabilities desktop_scene_capabilities(void) { return scene_capabilities; }
static TKPWindowCapabilities desktop_window_capabilities(TKPWindowRef window) {
    TKPWindowCapabilities result = kTKPWindowCapabilityIndependent | kTKPWindowCapabilityResize |
        kTKPWindowCapabilityNativeSurface | kTKPWindowCapabilitySoftwarePresentation;
    if (!desktop_wayland()) result |= kTKPWindowCapabilityPosition | kTKPWindowCapabilityMoveMonitor;
    else if (desktop_presentation(window) || (native_window(window) &&
        (SDL_GetWindowFlags(native_window(window)) & SDL_WINDOW_FULLSCREEN)))
        result |= kTKPWindowCapabilityMoveMonitor;
    sdl_monitor *monitor = monitor_find(window->actual_monitor);
    if (monitor && (monitor->info.capabilities & kTKPMonitorCapabilityWindowPreference))
        result |= kTKPWindowCapabilityModePreference;
    if (!desktop_presentation(window) && window->role != kTKPWindowRolePopup)
        result |= kTKPWindowCapabilityInput;
    if (window->parent) result &= ~(kTKPWindowCapabilityIndependent | kTKPWindowCapabilityMoveMonitor);
    return result;
}

static void desktop_notify_window(TKPWindowRef window) {
    if (scene_window_handler.changed)
        (void)scene_window_submit(window_task_notification, 0, window, 0, 0, 0);
}
static void desktop_notify_scene(TKPSceneRef scene) {
    if (scene_handler.changed) (void)scene_submit(scene_task_notification, 0, scene, 0);
}

/* A scene's actual display is its focused window's display, or the common
 * display of its windows. A scene spanning several outputs has no single
 * actual monitor unless one of its windows has focus. */
static void desktop_reconcile_scene(TKPSceneRef scene) {
    if (!scene_known(scene) || scene->state == kTKPSceneStateConnecting || scene->state == kTKPSceneStateDisconnected) return;
    if (scene->role == kTKPSceneRolePresentation && scene->state == kTKPSceneStateDetached) return;
    TKPMonitorID actual = 0, focused = 0;
    bool any = false, mixed = false, visible = false;
    for (TKPWindowRef window = windows; window; window = window->next) {
        if (window->scene != scene || !window->ready) continue;
        if (!any) actual = window->actual_monitor;
        else if (actual != window->actual_monitor) mixed = true;
        any = true;
        SDL_WindowFlags flags = SDL_GetWindowFlags(native_window(window));
        if (!(flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED))) visible = true;
        if (scene->role == kTKPSceneRoleInteractive && (flags & SDL_WINDOW_INPUT_FOCUS))
            focused = window->actual_monitor;
    }
    if (!any) {
        actual = monitor_known(scene->preferred) ? scene->preferred :
            (scene->role == kTKPSceneRoleInteractive ? posix_monitor : scene->actual);
    } else if (focused) actual = focused;
    else if (mixed) actual = 0;
    if (scene->role == kTKPSceneRolePresentation && !any) actual = monitor_find(scene->presentation_target) ? scene->presentation_target : 0;
    TKPSceneState next = focused ? kTKPSceneStateActive :
        any && !visible ? kTKPSceneStateBackground : kTKPSceneStateInactive;
    if (scene->state != next || scene->actual != actual) {
        scene->state = next;
        scene->actual = actual;
        desktop_notify_scene(scene);
    }
}

static bool desktop_wayland_fullscreen(SDL_Window *native, SDL_DisplayID output);

static void desktop_sync_window(TKPWindowRef window) {
    if (!native_window(window)) return;
    TKPMonitorID monitor = monitor_from_native(SDL_GetDisplayForWindow(native_window(window)));
    if (desktop_presentation(window)) {
        sdl_monitor *target = monitor_find(window->scene->presentation_target);
        if (target && monitor && monitor != target->info.identifier && !window->placement_retry && !window->parent) {
            /* SDL may recreate a Wayland native toplevel when it installs
             * the software-presentation renderer. Reassert the output once
             * on the mapped surface, then report the compositor's choice. */
            window->placement_retry = true;
            if (desktop_wayland()) {
                desktop_invalidate_surface(window);
                desktop_wayland_fullscreen(native_window(window), target->native);
            }
            else {
                int center = SDL_WINDOWPOS_CENTERED_DISPLAY(target->native);
                SDL_SetWindowPosition(native_window(window), center, center);
            }
            SDL_SyncWindow(native_window(window));
            monitor = monitor_from_native(SDL_GetDisplayForWindow(native_window(window)));
        } else if (target && monitor == target->info.identifier) window->placement_retry = false;
    }
    int x, y, width, height;
    if (SDL_GetWindowPosition(native_window(window), &x, &y)) window->frame.origin = (TKPPoint){x, y};
    if (SDL_GetWindowSize(native_window(window), &width, &height)) window->frame.size = (TKPSize){width, height};
    bool changed = monitor != window->actual_monitor;
    window->actual_monitor = monitor;
    if (desktop_publish_surface(window)) changed = true;
    if (changed) desktop_notify_window(window);
    desktop_reconcile_scene(window->scene);
}

static void desktop_detach_window(TKPWindowRef window) {
    if (!native_window(window)) return;
    /* SDL destroys popup children with their parent. Invalidate each child's
     * generation first, keeping all logical handles for reattachment. */
    for (TKPWindowRef child = windows; child; child = child->next)
        if (child->parent == window) desktop_detach_window(child);
    TKPEvent focus = { .size = sizeof focus, .type = kTKPEventWindowFocus,
        .timestamp = now_seconds(), .window = window };
    focus.u.focus.focused = false;
    posix_post_event(&focus);
    window->mouse_buttons = 0;
    memset(window->fingers, 0, sizeof window->fingers);
    desktop_invalidate_surface(window);
    SDL_Window *native = native_window(window);
    window->native = NULL;
    window->ready = false;
    window->actual_monitor = 0;
    window->placement_retry = false;
    SDL_DestroyWindow(native);
    desktop_notify_window(window);
}

static void desktop_window_destroy(TKPWindowRef window, bool report) {
    if (!window_known(window)) return;
    TKPSceneRef scene = window->scene;
    uint64_t session = scene_session;
    /* Destroy logical children as well, matching SDL's popup ownership. */
    for (;;) {
        TKPWindowRef child = NULL;
        for (TKPWindowRef item = windows; item; item = item->next)
            if (item->parent == window) { child = item; break; }
        if (!child) break;
        desktop_window_destroy(child, report);
        if (!started || scene_session != session) return;
    }
    desktop_detach_window(window);
    if (report) scene_window_report(window, window_subscription);
    if (!started || scene_session != session) return;
    posix_window_destroy(window);
    desktop_reconcile_scene(scene);
}

/* Wayland has no toplevel position protocol. An explicit SDL fullscreen
 * mode carries the target output ID even while the surface is hidden. Use
 * the output's desktop mode, so this request does not change its resolution. */
static bool desktop_wayland_fullscreen(SDL_Window *native, SDL_DisplayID output) {
    const SDL_DisplayMode *desktop = SDL_GetDesktopDisplayMode(output);
    SDL_DisplayMode mode;
    if (desktop && SDL_GetClosestFullscreenDisplayMode(output, desktop->w, desktop->h, desktop->refresh_rate, true, &mode) &&
        mode.w == desktop->w && mode.h == desktop->h && SDL_SetWindowFullscreenMode(native, &mode))
        return SDL_SetWindowFullscreen(native, true);
    int center = SDL_WINDOWPOS_CENTERED_DISPLAY(output);
    SDL_SetWindowPosition(native, center, center);
    return SDL_SetWindowFullscreen(native, true);
}

static TKPStatus desktop_place_window(TKPWindowRef window, TKPMonitorID target) {
    if (!target) return kTKPStatusSuccess;
    sdl_monitor *monitor = monitor_find(target);
    if (!monitor) return kTKPStatusStale;
    SDL_Window *native = native_window(window);
    if (SDL_GetDisplayForWindow(native) == monitor->native) return kTKPStatusSuccess;
    bool fullscreen = (SDL_GetWindowFlags(native) & SDL_WINDOW_FULLSCREEN) != 0;
    if (window->parent || (desktop_wayland() && !desktop_presentation(window) && !fullscreen)) return kTKPStatusUnsupported;
    if (fullscreen && window->ready) desktop_invalidate_surface(window);
    if (fullscreen && SDL_GetWindowFullscreenMode(native) && !SDL_SetWindowFullscreenMode(native, NULL))
        return kTKPStatusUnavailable;
    int center = SDL_WINDOWPOS_CENTERED_DISPLAY(monitor->native);
    bool positioned = SDL_SetWindowPosition(native, center, center);
    if (desktop_wayland() && (desktop_presentation(window) || fullscreen))
        positioned = desktop_wayland_fullscreen(native, monitor->native);
    if (positioned) SDL_SyncWindow(native);
    window->actual_monitor = monitor_from_native(SDL_GetDisplayForWindow(native));
    return window->actual_monitor == target ? kTKPStatusSuccess : kTKPStatusUnsupported;
}

static TKPStatus desktop_create_native(TKPWindowRef window, TKPMonitorID target) {
    if (!valid_size(window->frame.size) || !valid_origin(window->frame.origin)) return kTKPStatusInvalid;
    sdl_monitor *monitor = target ? monitor_find(target) : NULL;
    if (target && !monitor) return kTKPStatusStale;
    if (window->parent && !native_window(window->parent)) return kTKPStatusUnavailable;

    int x = (int)window->frame.origin.x, y = (int)window->frame.origin.y;
    /* Explicit display hints also select the native X screen when the
     * server exposes several screen roots with overlapping coordinates. */
    if (monitor) x = y = SDL_WINDOWPOS_CENTERED_DISPLAY(monitor->native);
    SDL_PropertiesID props = SDL_CreateProperties();
    if (!props) return kTKPStatusNoMemory;
    SDL_WindowFlags flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (window->resizable) flags |= SDL_WINDOW_RESIZABLE;
    if (window->borderless || desktop_presentation(window)) flags |= SDL_WINDOW_BORDERLESS;
    if (desktop_presentation(window) || window->role == kTKPWindowRolePopup) flags |= SDL_WINDOW_NOT_FOCUSABLE;
    if (window->role == kTKPWindowRoleUtility) flags |= SDL_WINDOW_UTILITY;
    if (window->role == kTKPWindowRolePopup) {
        flags |= SDL_WINDOW_POPUP_MENU;
        x = (int)window->anchor.origin.x;
        y = (int)(window->anchor.origin.y + window->anchor.size.height);
    }
    bool configured =
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, flags) &&
        SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, window->title) &&
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, (int)window->frame.size.width) &&
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, (int)window->frame.size.height) &&
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, x) &&
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, y);
    if (configured && window->parent)
        configured = SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_PARENT_POINTER, native_window(window->parent));
    SDL_Window *native = configured ? SDL_CreateWindowWithProperties(props) : NULL;
    SDL_DestroyProperties(props);
    if (!native) return kTKPStatusUnavailable;
    window->native = native;
    if (!SDL_SetPointerProperty(SDL_GetWindowProperties(native), "tkp.window", window)) {
        desktop_detach_window(window);
        return kTKPStatusUnavailable;
    }
    if (monitor && desktop_wayland() && desktop_presentation(window) && !window->parent &&
        !desktop_wayland_fullscreen(native, monitor->native)) {
        desktop_detach_window(window);
        return kTKPStatusUnsupported;
    }
    TKPStatus status = window->parent ? kTKPStatusSuccess : desktop_place_window(window, target);
    if (status != kTKPStatusSuccess) { desktop_detach_window(window); return status; }
    if (monitor && !desktop_wayland() && !window->parent &&
        (monitor->info.fields & kTKPMonitorFieldBounds)) {
        TKPRect bounds = monitor->info.bounds;
        TKPPoint origin = window->frame.origin;
        if (origin.x >= bounds.origin.x && origin.y >= bounds.origin.y &&
            origin.x < bounds.origin.x + bounds.size.width && origin.y < bounds.origin.y + bounds.size.height)
            SDL_SetWindowPosition(native, (int)origin.x, (int)origin.y);
    }
    if (window->minimum.width || window->minimum.height)
        SDL_SetWindowMinimumSize(native, (int)window->minimum.width, (int)window->minimum.height);
    if (window->maximum.width || window->maximum.height)
        SDL_SetWindowMaximumSize(native, (int)window->maximum.width, (int)window->maximum.height);
    if (window->visible) {
        SDL_ShowWindow(native);
        if (monitor && desktop_wayland() && desktop_presentation(window) && !window->parent) SDL_SyncWindow(native);
    }
    window->ready = true;
    window->actual_monitor = monitor_from_native(SDL_GetDisplayForWindow(native));
    desktop_publish_surface(window);
    desktop_reconcile_scene(window->scene);
    return kTKPStatusSuccess;
}

static TKPStatus desktop_window_apply(TKPWindowRef window, TKPMonitorID preferred) {
    if (preferred && !monitor_known(preferred)) return kTKPStatusStale;
    TKPSceneRef scene = window->scene;
    if (desktop_presentation(window)) {
        if (preferred && scene->presentation_target && preferred != scene->presentation_target) return kTKPStatusUnsupported;
        if (scene->state == kTKPSceneStateDetached) {
            window->preferred_monitor = preferred;
            return kTKPStatusSuccess;
        }
    }
    TKPMonitorID target = preferred ? preferred : scene->preferred;
    if (desktop_presentation(window)) target = scene->presentation_target;
    if (window->parent) {
        if (!window->parent->ready) {
            TKPStatus parent_status = desktop_window_apply(window->parent, 0);
            if (parent_status != kTKPStatusSuccess || !window->parent->ready) return kTKPStatusUnavailable;
        }
        target = window->parent->actual_monitor;
    }
    if (target && !monitor_known(target)) return kTKPStatusStale;
    window->preferred_monitor = preferred;
    if (!native_window(window)) return desktop_create_native(window, target);
    TKPStatus status = desktop_place_window(window, target ? target : posix_monitor);
    desktop_sync_window(window);
    return status;
}

static TKPStatus desktop_scene_assign(TKPSceneRef scene, TKPMonitorID preferred) {
    TKPMonitorID target = preferred ? preferred : posix_monitor;
    bool presentation = scene->role == kTKPSceneRolePresentation;
    if (presentation && !preferred) target = 0;
    /* Parents are created before their children. Materialize the targets
     * before making any changes, so allocation failure leaves state intact. */
    size_t count = 0;
    for (TKPWindowRef window = windows; window; window = window->next) if (window->scene == scene) ++count;
    TKPWindowRef *items = count ? calloc(count, sizeof *items) : NULL;
    if (count && !items) return kTKPStatusNoMemory;
    size_t index = count;
    for (TKPWindowRef window = windows; window; window = window->next)
        if (window->scene == scene) items[--index] = window;

    if (presentation && target != scene->presentation_target) {
        for (index = 0; index < count; ++index) desktop_detach_window(items[index]);
        scene->presentation_target = target;
    }
    scene->preferred = preferred;
    scene->actual = target;
    scene->state = target ? kTKPSceneStateInactive : kTKPSceneStateDetached;
    TKPStatus status = kTKPStatusSuccess;
    for (index = 0; index < count; ++index) {
        TKPWindowRef window = items[index];
        TKPStatus result = desktop_window_apply(window, presentation ? 0 : target);
        if (!presentation) window->preferred_monitor = 0;
        if (result != kTKPStatusSuccess) {
            if (presentation) desktop_detach_window(window);
            status = result;
        }
        desktop_notify_window(window);
    }
    free(items);
    desktop_reconcile_scene(scene);
    return status;
}

static TKPStatus desktop_scene_activate(TKPSceneRef scene) {
    for (TKPWindowRef window = windows; window; window = window->next) {
        if (window->scene != scene || !window->ready || window->role == kTKPWindowRolePopup) continue;
        if (!SDL_RaiseWindow(native_window(window))) return kTKPStatusUnavailable;
        SDL_SyncWindow(native_window(window));
        desktop_reconcile_scene(scene);
        return (SDL_GetWindowFlags(native_window(window)) & SDL_WINDOW_INPUT_FOCUS) ?
            kTKPStatusSuccess : kTKPStatusPermissionDenied;
    }
    return kTKPStatusUnavailable;
}

static TKPStatus desktop_window_mode(TKPWindowRef window, TKPMonitorModeID mode, double refresh) {
    if (!window->ready) return kTKPStatusUnavailable;
    sdl_monitor *monitor = monitor_find(window->actual_monitor);
    if (!monitor) return kTKPStatusStale;
    SDL_Window *native = native_window(window);
    bool fullscreen = (SDL_GetWindowFlags(native) & SDL_WINDOW_FULLSCREEN) != 0;
    if (!mode && !refresh) {
        if (fullscreen) desktop_invalidate_surface(window);
        bool accepted = SDL_SetWindowFullscreenMode(native, NULL);
        desktop_sync_window(window);
        return accepted ? kTKPStatusSuccess : kTKPStatusUnavailable;
    }
    size_t selected = monitor->info.modeCount;
    double best = HUGE_VAL;
    for (size_t i = 0; i < monitor->info.modeCount; ++i) {
        if (mode && monitor->info.modes[i].identifier == mode) { selected = i; break; }
        if (!mode && monitor->info.modes[i].width == monitor->info.pixelWidth &&
            monitor->info.modes[i].height == monitor->info.pixelHeight &&
            monitor->info.modes[i].refreshRate > 0) {
            double difference = fabs(monitor->info.modes[i].refreshRate - refresh);
            if (difference < best) { best = difference; selected = i; }
        }
    }
    if (selected == monitor->info.modeCount) return mode ? kTKPStatusStale : kTKPStatusUnsupported;
    int count = 0;
    SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(monitor->native, &count);
    bool matched = false, accepted = false;
    for (int i = 0; i < count; ++i) {
        if (!mode_equal(modes[i], &monitor->native_modes[selected]) ||
            (mode && refresh && fabs(modes[i]->refresh_rate - refresh) > 0.01)) continue;
        matched = true;
        if (fullscreen) desktop_invalidate_surface(window);
        accepted = SDL_SetWindowFullscreenMode(native, modes[i]);
        break;
    }
    SDL_free(modes);
    if (!matched) return kTKPStatusUnsupported;
    if (accepted) SDL_SyncWindow(native);
    desktop_sync_window(window);
    return accepted ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static void desktop_topology_changed(SDL_DisplayID removed) {
    bool changed = false;
    if (monitors_refresh(removed, &changed) != kTKPStatusSuccess || !changed) return;
    for (TKPSceneRef scene = scenes; scene; scene = scene->next) {
        if (scene->retired || scene->state == kTKPSceneStateConnecting) continue;
        if (scene->role == kTKPSceneRolePresentation && scene->state != kTKPSceneStateDetached && scene->presentation_target && !monitor_find(scene->presentation_target)) {
            scene->actual = 0;
            scene->state = kTKPSceneStateDetached;
            for (TKPWindowRef window = windows; window; window = window->next)
                if (window->scene == scene) desktop_detach_window(window);
            desktop_notify_scene(scene);
        }
    }
    for (TKPWindowRef window = windows; window; window = window->next) desktop_sync_window(window);
    for (TKPSceneRef scene = scenes; scene; scene = scene->next) desktop_reconcile_scene(scene);
}

#ifdef TKP_XRANDR
static void randr_publish(void) {
    uint64_t revision = posix_topology_revision;
    SDL_PumpEvents();
    desktop_topology_changed(0);
    if (revision != posix_topology_revision) {
        TKPEvent event = {.size = sizeof event, .type = kTKPEventDisplaysChanged};
        posix_post_event(&event);
    }
}

#endif
#ifdef TKP_WLR
static void wlr_publish(void) {
    uint64_t revision = posix_topology_revision;
    SDL_PumpEvents();
    desktop_topology_changed(0);
    if (revision != posix_topology_revision) {
        TKPEvent event = {.size = sizeof event, .type = kTKPEventDisplaysChanged};
        posix_post_event(&event);
    }
}
#endif
#ifdef TKP_SERVICE_MONITORS
static void service_monitor_publish(void) {
    uint64_t revision = posix_topology_revision;
    SDL_PumpEvents();
    desktop_topology_changed(0);
    if (revision != posix_topology_revision) {
        TKPEvent event = {.size = sizeof event, .type = kTKPEventDisplaysChanged};
        posix_post_event(&event);
    }
}
#endif
#ifdef TKP_NATIVE_MONITOR_CONFIGURATION
static TKPMonitorResult desktop_monitor_configure(const TKPMonitorRequest *configuration, uint64_t *transaction) {
#ifdef TKP_XRANDR
    if (randr_display) return randr_configure(configuration, transaction);
#endif
#ifdef TKP_WLR
    if (wlr_ready) return wlr_configure(configuration, transaction);
#endif
#ifdef TKP_SERVICE_MONITORS
    if (service_native) return service_monitor_configure(configuration, transaction);
#endif
    return kTKPMonitorResultUnsupported;
}
#endif
