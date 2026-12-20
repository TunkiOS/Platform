/* Wayland clients connect directly to the compositor. No desktop toolkit
 * frameworks are required. All protocol calls run on the PAL thread. */
#include "xdg-output-protocol.inc"
#include "xdg-shell-protocol.inc"
#include <limits.h>
#include <math.h>
#include <sys/mman.h>
#include <xkbcommon/xkbcommon.h>

typedef struct wayland_window wayland_window;
typedef struct wayland_buffer {
    struct wl_buffer *native;
    void *pixels;
    size_t length;
    wayland_window *host;
    struct wayland_buffer *next;
} wayland_buffer;
struct wayland_window {
    TKPWindowRef window;
    struct wl_surface *surface;
    struct xdg_surface *shell_surface;
    struct xdg_toplevel *toplevel;
    struct xdg_popup *popup;
    wayland_buffer *buffers;
    TKPMonitorID outputs[16];
    size_t count;
    int width, height, scale;
    bool configured, focused, fullscreen, maximized;
};
struct __TKPSurfaceLease {
    TKPWindowRef window;
    TKPSurfaceInvalidation invalidate;
    void *context;
    bool notifying, released;
    TKPSurfaceLeaseRef next;
};
static pthread_cond_t surface_released = PTHREAD_COND_INITIALIZER;
static TKPWatchRef wayland_watch;
static bool wayland_failed;
static char *wayland_application_id;
static struct wl_pointer *wayland_pointer;
static struct wl_keyboard *wayland_keyboard;
static struct wl_touch *wayland_touch;
static TKPWindowRef pointer_window, keyboard_window;
static TKPPoint pointer_location;
static TKPPointerButtons pointer_buttons;
static struct xkb_context *key_context;
static struct xkb_keymap *keymap;
static struct xkb_state *key_state;
static uint32_t key_serial;
static TKPTimerRef key_repeat_timer;
static uint32_t repeat_key;
static int repeat_rate, repeat_delay;
static struct {
    int32_t native_id;
    TKPWindowRef window;
    TKPPoint location;
    bool active;
} touches[16];

static wayland_window *host_window(TKPWindowRef w) { return w ? (wayland_window *)w->native : NULL; }
static TKPWindowRef surface_window(struct wl_surface *surface) {
    wayland_window *h = surface ? wl_surface_get_user_data(surface) : NULL;
    return h ? h->window : NULL;
}
static void flush_wayland(void) {
    if (!wayland_display)
        return;
    if (wl_display_flush(wayland_display) < 0 && errno != EAGAIN)
        wayland_failed = true;
}
static bool wayland_presentation(TKPWindowRef w) { return w->scene && w->scene->role == kTKPSceneRolePresentation; }
static void notify_window(TKPWindowRef w) {
    if (scene_window_handler.changed)
        (void)scene_window_submit(window_task_notification, 0, w, 0, 0, 0);
}
static void notify_scene(TKPSceneRef s) {
    if (scene_handler.changed)
        (void)scene_submit(scene_task_notification, 0, s, 0);
}

static TKPStatus desktop_acquire_surface(TKPWindowRef w, TKPSurfaceInvalidation cb, void *ctx, TKPNativeSurface *out,
                                         TKPSurfaceLeaseRef *lease) {
    if (!cb || !out || out->size < sizeof *out || !lease)
        return kTKPStatusInvalid;
    TKPSurfaceLeaseRef entry = calloc(1, sizeof *entry);
    if (!entry)
        return kTKPStatusNoMemory;
    pthread_mutex_lock(&lock);
    if (!started || !window_known(w) || w->surface_state != kTKPSurfaceStateReady || !host_window(w)) {
        pthread_mutex_unlock(&lock);
        free(entry);
        return kTKPStatusUnavailable;
    }
    *entry = (struct __TKPSurfaceLease){.window = w, .invalidate = cb, .context = ctx, .next = w->leases};
    w->leases = entry;
    *out = (TKPNativeSurface){.size = sizeof *out,
                              .kind = kTKPSurfaceWayland,
                              .handle = host_window(w)->surface,
                              .generation = w->surface_generation,
                              .pixelWidth = w->pixel_width,
                              .pixelHeight = w->pixel_height};
    *lease = entry;
    pthread_mutex_unlock(&lock);
    return kTKPStatusSuccess;
}
static void desktop_release_surface(TKPSurfaceLeaseRef lease) {
    if (!lease)
        return;
    pthread_mutex_lock(&lock);
    if (lease->notifying) {
        lease->released = true;
        pthread_cond_signal(&surface_released);
    } else {
        TKPSurfaceLeaseRef *link = &lease->window->leases;
        while (*link != lease)
            link = &(*link)->next;
        *link = lease->next;
        free(lease);
    }
    pthread_mutex_unlock(&lock);
}
static void invalidate(TKPWindowRef w) {
    pthread_mutex_lock(&lock);
    w->surface_state = kTKPSurfaceStateInvalidating;
    while (w->leases) {
        TKPSurfaceLeaseRef lease = w->leases;
        lease->notifying = true;
        pthread_mutex_unlock(&lock);
        lease->invalidate(lease->context, lease);
        pthread_mutex_lock(&lock);
        while (!lease->released)
            pthread_cond_wait(&surface_released, &lock);
        w->leases = lease->next;
        free(lease);
    }
    w->surface_state = kTKPSurfaceStateUnavailable;
    pthread_mutex_unlock(&lock);
}
static void publish(TKPWindowRef w) {
    wayland_window *h = host_window(w);
    if (!h || !h->configured || h->width <= 0 || h->height <= 0)
        return;
    uint32_t width = (uint32_t)h->width * h->scale, height = (uint32_t)h->height * h->scale;
    if (w->surface_state == kTKPSurfaceStateReady && w->pixel_width == width && w->pixel_height == height)
        return;
    invalidate(w);
    pthread_mutex_lock(&lock);
    w->pixel_width = width;
    w->pixel_height = height;
    w->surface_generation = ++next_identity;
    w->surface_state = kTKPSurfaceStateReady;
    pthread_mutex_unlock(&lock);
    notify_window(w);
}
static TKPSceneCapabilities desktop_scene_capabilities(void) {
    return wayland_display ? scene_capabilities & ~kTKPSceneCapabilityActivate : scene_capabilities;
}
static TKPWindowCapabilities desktop_window_capabilities(TKPWindowRef w) {
    if (!wayland_display)
        return kTKPWindowCapabilityIndependent | kTKPWindowCapabilityPosition | kTKPWindowCapabilityResize |
               kTKPWindowCapabilityMoveMonitor | kTKPWindowCapabilityInput | kTKPWindowCapabilitySoftwarePresentation;
    TKPWindowCapabilities result = kTKPWindowCapabilityIndependent | kTKPWindowCapabilityResize |
                                   kTKPWindowCapabilityNativeSurface | kTKPWindowCapabilitySoftwarePresentation;
    if (!wayland_presentation(w))
        result |= kTKPWindowCapabilityInput;
    if (wayland_presentation(w) || (host_window(w) && host_window(w)->fullscreen))
        result |= kTKPWindowCapabilityMoveMonitor;
    if (w->parent)
        result &= ~(kTKPWindowCapabilityIndependent | kTKPWindowCapabilityMoveMonitor);
    return result;
}
static void reconcile(TKPSceneRef scene) {
    if (!scene_known(scene) || scene->closing || scene->state == kTKPSceneStateDetached ||
        scene->state == kTKPSceneStateConnecting)
        return;
    bool any = false, mixed = false, active = false, visible = false;
    TKPMonitorID actual = 0, focused = 0;
    for (TKPWindowRef w = windows; w; w = w->next)
        if (w->scene == scene && w->ready) {
            if (!any)
                actual = w->actual_monitor;
            else if (actual != w->actual_monitor)
                mixed = true;
            any = true;
            visible |= w->visible;
            if (w->active) {
                active = true;
                focused = w->actual_monitor;
            }
        }
    if (active)
        actual = focused;
    else if (mixed)
        actual = 0;
    else if (!any)
        actual = scene->preferred ? scene->preferred : posix_monitor;
    TKPSceneState state = active            ? kTKPSceneStateActive
                          : any && !visible ? kTKPSceneStateBackground
                                            : kTKPSceneStateInactive;
    if (scene->state != state || scene->actual != actual) {
        scene->state = state;
        scene->actual = actual;
        notify_scene(scene);
    }
}
static void post_focus(TKPWindowRef w, bool focused) {
    if (!w || !window_known(w))
        return;
    w->active = focused && !wayland_presentation(w);
    TKPEvent event = {.size = sizeof event, .type = kTKPEventWindowFocus, .timestamp = now_seconds(), .window = w};
    event.u.focus.focused = w->active;
    posix_post_event(&event);
    reconcile(w->scene);
}
static void update_display(wayland_window *h) {
    TKPWindowRef w = h->window;
    TKPMonitorID actual = 0;
    int scale = 1;
    for (size_t i = 0; i < h->count; i++) {
        TKPMonitorInfo *m = monitor_find(h->outputs[i]);
        if (!m)
            continue;
        if (!actual || h->outputs[i] == w->scene->presentation_target)
            actual = h->outputs[i];
        if ((int)m->scale > scale)
            scale = (int)m->scale;
    }
    if (h->scale != scale) {
        h->scale = scale;
        if (wl_surface_get_version(h->surface) >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
            wl_surface_set_buffer_scale(h->surface, scale);
        TKPEvent event = {
            .size = sizeof event, .type = kTKPEventWindowScaleChanged, .timestamp = now_seconds(), .window = w};
        event.u.scale.scale = scale;
        posix_post_event(&event);
        publish(w);
    }
    if (w->actual_monitor != actual) {
        w->actual_monitor = actual;
        notify_window(w);
    }
    reconcile(w->scene);
}
static void surface_enter(void *context, struct wl_surface *surface, struct wl_output *output) {
    (void)surface;
    wayland_window *h = context;
    TKPMonitorID id = output_id(output);
    if (!id)
        return;
    for (size_t i = 0; i < h->count; i++)
        if (h->outputs[i] == id)
            return;
    if (h->count < sizeof h->outputs / sizeof h->outputs[0])
        h->outputs[h->count++] = id;
    update_display(h);
}
static void surface_leave(void *context, struct wl_surface *surface, struct wl_output *output) {
    (void)surface;
    wayland_window *h = context;
    TKPMonitorID id = output_id(output);
    for (size_t i = 0; i < h->count; i++)
        if (h->outputs[i] == id) {
            h->outputs[i] = h->outputs[--h->count];
            break;
        }
    update_display(h);
}
static const struct wl_surface_listener surface_listener = {.enter = surface_enter, .leave = surface_leave};
static void shell_configure(void *context, struct xdg_surface *surface, uint32_t serial) {
    wayland_window *h = context;
    TKPWindowRef w = h->window;
    xdg_surface_ack_configure(surface, serial);
    h->configured = true;
    w->ready = true;
    if (w->frame.size.width != h->width || w->frame.size.height != h->height) {
        w->frame.size = (TKPSize){h->width, h->height};
        post(kTKPEventWindowResized, w, fill_size, &w->frame.size);
    }
    publish(w);
    reconcile(w->scene);
    post(kTKPEventWindowRedraw, w, NULL, NULL);
}
static const struct xdg_surface_listener shell_surface_listener = {.configure = shell_configure};
static void toplevel_configure(void *context, struct xdg_toplevel *toplevel, int32_t width, int32_t height,
                               struct wl_array *states) {
    (void)toplevel;
    wayland_window *h = context;
    bool focused = false;
    h->fullscreen = h->maximized = false;
    uint32_t *state;
    wl_array_for_each(state, states) {
        if (*state == XDG_TOPLEVEL_STATE_ACTIVATED)
            focused = true;
        if (*state == XDG_TOPLEVEL_STATE_FULLSCREEN)
            h->fullscreen = true;
        if (*state == XDG_TOPLEVEL_STATE_MAXIMIZED)
            h->maximized = true;
    }
    if (width > 0)
        h->width = width;
    if (height > 0)
        h->height = height;
    if (focused != h->focused) {
        h->focused = focused;
        post_focus(h->window, focused);
    }
}
static void toplevel_close(void *context, struct xdg_toplevel *toplevel) {
    (void)toplevel;
    post(kTKPEventWindowCloseRequested, ((wayland_window *)context)->window, NULL, NULL);
}
static const struct xdg_toplevel_listener toplevel_listener = {.configure = toplevel_configure,
                                                               .close = toplevel_close};
static void popup_configure(void *context, struct xdg_popup *popup, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)popup;
    wayland_window *host = context;
    host->width = w;
    host->height = h;
    host->window->frame.origin = (TKPPoint){x, y};
}
static void popup_done(void *context, struct xdg_popup *popup) {
    (void)popup;
    post(kTKPEventWindowCloseRequested, ((wayland_window *)context)->window, NULL, NULL);
}
static const struct xdg_popup_listener popup_listener = {.configure = popup_configure, .popup_done = popup_done};

static void buffer_destroy(wayland_buffer *b) {
    wayland_buffer **link = &b->host->buffers;
    while (*link && *link != b)
        link = &(*link)->next;
    if (*link)
        *link = b->next;
    wl_buffer_destroy(b->native);
    munmap(b->pixels, b->length);
    free(b);
}
static void buffer_release(void *context, struct wl_buffer *native) {
    (void)native;
    buffer_destroy(context);
}
static const struct wl_buffer_listener buffer_listener = {.release = buffer_release};
static void clear_key_repeat(void) {
    if (key_repeat_timer) {
        posix_timer_cancel(key_repeat_timer);
        key_repeat_timer = NULL;
    }
    repeat_key = 0;
}
static void detach_window(TKPWindowRef w) {
    wayland_window *h = host_window(w);
    if (!h) {
        w->ready = false;
        w->actual_monitor = 0;
        return;
    }
    for (TKPWindowRef child = windows; child; child = child->next)
        if (child->parent == w)
            detach_window(child);
    if (keyboard_window == w) {
        keyboard_window = NULL;
        clear_key_repeat();
    }
    if (pointer_window == w) {
        pointer_window = NULL;
        pointer_buttons = 0;
    }
    for (size_t i = 0; i < 16; i++)
        if (touches[i].window == w)
            touches[i].active = false;
    post_focus(w, false);
    invalidate(w);
    if (h->popup)
        xdg_popup_destroy(h->popup);
    if (h->toplevel)
        xdg_toplevel_destroy(h->toplevel);
    if (h->shell_surface)
        xdg_surface_destroy(h->shell_surface);
    if (h->surface)
        wl_surface_destroy(h->surface);
    while (h->buffers)
        buffer_destroy(h->buffers);
    free(h);
    w->native = NULL;
    w->ready = false;
    w->actual_monitor = 0;
    notify_window(w);
    flush_wayland();
}
static void desktop_window_destroy(TKPWindowRef w, bool report) {
    if (!window_known(w))
        return;
    TKPSceneRef scene = w->scene;
    for (;;) {
        TKPWindowRef child = NULL;
        for (TKPWindowRef item = windows; item; item = item->next)
            if (item->parent == w) {
                child = item;
                break;
            }
        if (!child)
            break;
        desktop_window_destroy(child, report);
    }
    detach_window(w);
    if (report)
        scene_window_report(w, window_subscription);
    posix_window_destroy(w);
    reconcile(scene);
}
static bool valid_frame(TKPRect frame) {
    return isfinite(frame.origin.x) && isfinite(frame.origin.y) && frame.size.width > 0 && frame.size.height > 0 &&
           frame.size.width <= INT_MAX / 4 && frame.size.height <= INT_MAX / 4;
}
static TKPStatus create_native(TKPWindowRef w, TKPMonitorID target) {
    if (!valid_frame(w->frame))
        return kTKPStatusInvalid;
    if (!wayland_display) {
        w->ready = true;
        w->actual_monitor = target ? target : posix_monitor;
        return kTKPStatusSuccess;
    }
    if (!wayland_compositor || !wayland_shell)
        return kTKPStatusUnavailable;
    if (w->parent && (!host_window(w->parent) || !host_window(w->parent)->configured))
        return kTKPStatusUnavailable;
    wayland_window *h = calloc(1, sizeof *h);
    if (!h)
        return kTKPStatusNoMemory;
    h->window = w;
    h->width = (int)w->frame.size.width;
    h->height = (int)w->frame.size.height;
    h->scale = 1;
    w->native = h;
    h->surface = wl_compositor_create_surface(wayland_compositor);
    if (!h->surface) {
        detach_window(w);
        return kTKPStatusUnavailable;
    }
    wl_surface_set_user_data(h->surface, h);
    wl_surface_add_listener(h->surface, &surface_listener, h);
    h->shell_surface = xdg_wm_base_get_xdg_surface(wayland_shell, h->surface);
    if (!h->shell_surface) {
        detach_window(w);
        return kTKPStatusUnavailable;
    }
    xdg_surface_add_listener(h->shell_surface, &shell_surface_listener, h);
    if (w->role == kTKPWindowRolePopup) {
        if (!w->parent) {
            detach_window(w);
            return kTKPStatusInvalid;
        }
        struct xdg_positioner *p = xdg_wm_base_create_positioner(wayland_shell);
        if (!p) {
            detach_window(w);
            return kTKPStatusUnavailable;
        }
        xdg_positioner_set_size(p, h->width, h->height);
        xdg_positioner_set_anchor_rect(p, (int)w->anchor.origin.x, (int)w->anchor.origin.y,
                                       w->anchor.size.width > 0 ? (int)w->anchor.size.width : 1,
                                       w->anchor.size.height > 0 ? (int)w->anchor.size.height : 1);
        xdg_positioner_set_anchor(p, XDG_POSITIONER_ANCHOR_BOTTOM_LEFT);
        xdg_positioner_set_gravity(p, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
        h->popup = xdg_surface_get_popup(h->shell_surface, host_window(w->parent)->shell_surface, p);
        xdg_positioner_destroy(p);
        if (!h->popup) {
            detach_window(w);
            return kTKPStatusUnavailable;
        }
        xdg_popup_add_listener(h->popup, &popup_listener, h);
    } else {
        h->toplevel = xdg_surface_get_toplevel(h->shell_surface);
        if (!h->toplevel) {
            detach_window(w);
            return kTKPStatusUnavailable;
        }
        xdg_toplevel_add_listener(h->toplevel, &toplevel_listener, h);
        xdg_toplevel_set_title(h->toplevel, w->title);
        if (wayland_application_id)
            xdg_toplevel_set_app_id(h->toplevel, wayland_application_id);
        if (w->parent && host_window(w->parent)->toplevel)
            xdg_toplevel_set_parent(h->toplevel, host_window(w->parent)->toplevel);
        if (!w->resizable && !wayland_presentation(w)) {
            xdg_toplevel_set_min_size(h->toplevel, h->width, h->height);
            xdg_toplevel_set_max_size(h->toplevel, h->width, h->height);
        }
        if (wayland_presentation(w) && !w->parent) {
            wayland_output *output = output_find(target);
            if (!output) {
                detach_window(w);
                return kTKPStatusStale;
            }
            xdg_toplevel_set_fullscreen(h->toplevel, output->native);
        }
    }
    wl_surface_commit(h->surface);
    flush_wayland();
    return kTKPStatusSuccess;
}
static TKPStatus desktop_window_apply(TKPWindowRef w, TKPMonitorID preferred) {
    if (preferred && !monitor_known(preferred))
        return kTKPStatusStale;
    TKPSceneRef s = w->scene;
    if (wayland_presentation(w) && s->state == kTKPSceneStateDetached) {
        w->preferred_monitor = preferred;
        return kTKPStatusSuccess;
    }
    TKPMonitorID target = preferred ? preferred : s->preferred;
    if (wayland_presentation(w)) {
        target = s->presentation_target;
        if (preferred && preferred != target)
            return kTKPStatusUnsupported;
    }
    if (w->parent) {
        if (!host_window(w->parent) && wayland_display)
            return kTKPStatusUnavailable;
        target = w->parent->actual_monitor;
    }
    if (wayland_display && !wayland_presentation(w) && !w->parent && target && target != w->actual_monitor) {
        if (!host_window(w) || !host_window(w)->fullscreen)
            return kTKPStatusUnsupported;
        wayland_output *o = output_find(target);
        if (!o)
            return kTKPStatusStale;
        xdg_toplevel_set_fullscreen(host_window(w)->toplevel, o->native);
        flush_wayland();
    }
    w->preferred_monitor = preferred;
    return host_window(w) ? kTKPStatusSuccess : create_native(w, target);
}
static TKPStatus desktop_scene_assign(TKPSceneRef s, TKPMonitorID preferred) {
    TKPMonitorID target = preferred ? preferred : posix_monitor;
    bool presentation = s->role == kTKPSceneRolePresentation;
    if (presentation && !preferred)
        target = 0;
    /* Windows are linked newest first. Recreate parents before child popups. */
    size_t count = 0;
    for (TKPWindowRef w = windows; w; w = w->next)
        if (w->scene == s)
            ++count;
    TKPWindowRef *items = target && count ? calloc(count, sizeof *items) : NULL;
    if (target && count && !items)
        return kTKPStatusNoMemory;
    size_t i = count;
    if (items)
        for (TKPWindowRef w = windows; w; w = w->next)
            if (w->scene == s)
                items[--i] = w;
    if (presentation && target != s->presentation_target) {
        for (TKPWindowRef w = windows; w; w = w->next)
            if (w->scene == s)
                detach_window(w);
        s->presentation_target = target;
    }
    s->preferred = preferred;
    s->actual = target;
    s->state = target ? kTKPSceneStateInactive : kTKPSceneStateDetached;
    if (!target)
        return kTKPStatusSuccess;
    TKPStatus result = kTKPStatusSuccess;
    for (i = 0; i < count; ++i) {
        TKPStatus status = desktop_window_apply(items[i], 0);
        if (status != kTKPStatusSuccess)
            result = status;
        notify_window(items[i]);
    }
    free(items);
    reconcile(s);
    return result;
}
static TKPStatus desktop_scene_activate(TKPSceneRef scene) {
    if (!wayland_display) {
        scene->state = kTKPSceneStateActive;
        return kTKPStatusSuccess;
    }
    return kTKPStatusUnsupported; /* xdg activation needs a user serial and compositor authorization. */
}
static TKPStatus desktop_window_mode(TKPWindowRef w, TKPMonitorModeID mode, double rate) {
    (void)w;
    (void)mode;
    (void)rate;
    return kTKPStatusUnsupported;
}
static void topology_update(void) {
    bool changed = false;
    if (!outputs_dirty || monitors_refresh(0, &changed) != kTKPStatusSuccess || !changed)
        return;
    for (TKPSceneRef s = scenes; s; s = s->next)
        if (scene_known(s) && s->role == kTKPSceneRolePresentation && s->state != kTKPSceneStateDetached &&
            s->presentation_target && !monitor_available(s->presentation_target)) {
            s->actual = 0;
            s->state = kTKPSceneStateDetached;
            for (TKPWindowRef w = windows; w; w = w->next)
                if (w->scene == s)
                    detach_window(w);
            notify_scene(s);
        }
    for (TKPWindowRef w = windows; w; w = w->next)
        if (host_window(w))
            update_display(host_window(w));
    post(kTKPEventDisplaysChanged, NULL, NULL, NULL);
}

#ifdef TKP_WLR
static void wlr_publish(void) {
    /* The output manager and windowing connections are independent. The
     * configuration result is already authoritative; read pending wl_output
     * events before reconciling native surfaces. */
    if (wayland_display) {
        if (wl_display_dispatch_pending(wayland_display) < 0) wayland_failed = true;
    }
    outputs_dirty = true;
    topology_update();
}
static TKPMonitorResult desktop_monitor_configure(const TKPMonitorRequest *configuration, uint64_t *transaction) {
    return wlr_configure(configuration, transaction);
}
#endif

static TKPModifierFlags modifiers(void) {
    if (!key_state)
        return 0;
    return (xkb_state_mod_name_is_active(key_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0
                ? kTKPModifierShift
                : 0) |
           (xkb_state_mod_name_is_active(key_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0
                ? kTKPModifierControl
                : 0) |
           (xkb_state_mod_name_is_active(key_state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0 ? kTKPModifierAlt
                                                                                                    : 0) |
           (xkb_state_mod_name_is_active(key_state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0
                ? kTKPModifierCommand
                : 0);
}
static void pointer_event(TKPWindowRef w, TKPPointerKind kind, TKPPointerPhase phase, uint32_t id, TKPPoint point,
                          TKPPointerButtons buttons) {
    if (!w || !window_known(w) || wayland_presentation(w))
        return;
    TKPEvent event = {.size = sizeof event,
                      .type = kTKPEventPointer,
                      .timestamp = now_seconds(),
                      .window = w,
                      .modifiers = modifiers()};
    event.u.pointer = (typeof(event.u.pointer)){.phase = phase,
                                                .location = point,
                                                .pointerId = id,
                                                .kind = kind,
                                                .buttons = buttons,
                                                .pressure = buttons ? 1 : 0};
    posix_post_event(&event);
}
static void pointer_enter(void *ctx, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface, wl_fixed_t x,
                          wl_fixed_t y) {
    (void)ctx;
    (void)p;
    (void)serial;
    pointer_window = surface_window(surface);
    pointer_location = (TKPPoint){wl_fixed_to_double(x), wl_fixed_to_double(y)};
    pointer_event(pointer_window, kTKPPointerKindMouse, kTKPPointerEnter, 0, pointer_location, pointer_buttons);
}
static void pointer_leave(void *ctx, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface) {
    (void)ctx;
    (void)p;
    (void)serial;
    (void)surface;
    pointer_event(pointer_window, kTKPPointerKindMouse, kTKPPointerLeave, 0, pointer_location, pointer_buttons);
    pointer_window = NULL;
}
static void pointer_motion(void *ctx, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)ctx;
    (void)p;
    (void)time;
    pointer_location = (TKPPoint){wl_fixed_to_double(x), wl_fixed_to_double(y)};
    pointer_event(pointer_window, kTKPPointerKindMouse, kTKPPointerMove, 0, pointer_location, pointer_buttons);
}
static void pointer_button(void *ctx, struct wl_pointer *p, uint32_t serial, uint32_t time, uint32_t button,
                           uint32_t state) {
    (void)ctx;
    (void)p;
    (void)serial;
    (void)time;
    TKPPointerButtons bit = button == 0x110   ? kTKPPointerButtonPrimary
                            : button == 0x111 ? kTKPPointerButtonSecondary
                            : button == 0x112 ? kTKPPointerButtonMiddle
                                              : 0;
    TKPPointerButtons old = pointer_buttons;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED)
        pointer_buttons |= bit;
    else
        pointer_buttons &= ~bit;
    if (bit)
        pointer_event(pointer_window, kTKPPointerKindMouse,
                      !old && pointer_buttons   ? kTKPPointerDown
                      : old && !pointer_buttons ? kTKPPointerUp
                                                : kTKPPointerMove,
                      0, pointer_location, pointer_buttons);
}
static void pointer_axis(void *ctx, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)ctx;
    (void)p;
    (void)time;
    if (!pointer_window || wayland_presentation(pointer_window))
        return;
    TKPEvent event = {.size = sizeof event,
                      .type = kTKPEventScroll,
                      .timestamp = now_seconds(),
                      .window = pointer_window,
                      .modifiers = modifiers()};
    event.u.scroll.location = pointer_location;
    event.u.scroll.precise = true;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        event.u.scroll.dy = wl_fixed_to_double(value);
    else
        event.u.scroll.dx = wl_fixed_to_double(value);
    posix_post_event(&event);
}
static void pointer_frame(void *ctx, struct wl_pointer *p) {
    (void)ctx;
    (void)p;
}
static void pointer_source(void *ctx, struct wl_pointer *p, uint32_t source) {
    (void)ctx;
    (void)p;
    (void)source;
}
static void pointer_stop(void *ctx, struct wl_pointer *p, uint32_t time, uint32_t axis) {
    (void)ctx;
    (void)p;
    (void)time;
    (void)axis;
}
static void pointer_discrete(void *ctx, struct wl_pointer *p, uint32_t axis, int32_t discrete) {
    (void)ctx;
    (void)p;
    (void)axis;
    (void)discrete;
}
static const struct wl_pointer_listener pointer_listener = {.enter = pointer_enter,
                                                            .leave = pointer_leave,
                                                            .motion = pointer_motion,
                                                            .button = pointer_button,
                                                            .axis = pointer_axis,
                                                            .frame = pointer_frame,
                                                            .axis_source = pointer_source,
                                                            .axis_stop = pointer_stop,
                                                            .axis_discrete = pointer_discrete};
static void keyboard_keymap(void *ctx, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size) {
    (void)ctx;
    (void)k;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || !size) {
        close(fd);
        return;
    }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED)
        return;
    if (!key_context)
        key_context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (key_state)
        xkb_state_unref(key_state);
    if (keymap)
        xkb_keymap_unref(keymap);
    key_state = NULL;
    keymap = NULL;
    if (key_context)
        keymap = xkb_keymap_new_from_string(key_context, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (keymap)
        key_state = xkb_state_new(keymap);
}
static void keyboard_enter(void *ctx, struct wl_keyboard *k, uint32_t serial, struct wl_surface *surface,
                           struct wl_array *keys) {
    (void)ctx;
    (void)k;
    (void)keys;
    key_serial = serial;
    keyboard_window = surface_window(surface);
    post_focus(keyboard_window, true);
}
static void keyboard_leave(void *ctx, struct wl_keyboard *k, uint32_t serial, struct wl_surface *surface) {
    (void)ctx;
    (void)k;
    (void)serial;
    (void)surface;
    clear_key_repeat();
    post_focus(keyboard_window, false);
    keyboard_window = NULL;
}
static uint32_t usage_for_key(uint32_t key) {
    static const uint8_t usages[128] = {
        [1] = 41,    [2] = 30,   [3] = 31,   [4] = 32,   [5] = 33,   [6] = 34,   [7] = 35,   [8] = 36,    [9] = 37,
        [10] = 38,   [11] = 39,  [12] = 45,  [13] = 46,  [14] = 42,  [15] = 43,  [16] = 20,  [17] = 26,   [18] = 8,
        [19] = 21,   [20] = 23,  [21] = 28,  [22] = 24,  [23] = 12,  [24] = 18,  [25] = 19,  [26] = 47,   [27] = 48,
        [28] = 40,   [29] = 224, [30] = 4,   [31] = 22,  [32] = 7,   [33] = 9,   [34] = 10,  [35] = 11,   [36] = 13,
        [37] = 14,   [38] = 15,  [39] = 51,  [40] = 52,  [41] = 53,  [42] = 225, [43] = 49,  [44] = 29,   [45] = 27,
        [46] = 6,    [47] = 25,  [48] = 5,   [49] = 17,  [50] = 16,  [51] = 54,  [52] = 55,  [53] = 56,   [54] = 229,
        [55] = 85,   [56] = 226, [57] = 44,  [58] = 57,  [59] = 58,  [60] = 59,  [61] = 60,  [62] = 61,   [63] = 62,
        [64] = 63,   [65] = 64,  [66] = 65,  [67] = 66,  [68] = 67,  [69] = 83,  [70] = 71,  [71] = 95,   [72] = 96,
        [73] = 97,   [74] = 86,  [75] = 92,  [76] = 93,  [77] = 94,  [78] = 87,  [79] = 89,  [80] = 90,   [81] = 91,
        [82] = 98,   [83] = 99,  [87] = 68,  [88] = 69,  [96] = 88,  [97] = 228, [98] = 84,  [100] = 230, [102] = 74,
        [103] = 82,  [104] = 75, [105] = 80, [106] = 79, [107] = 77, [108] = 81, [109] = 78, [110] = 73,  [111] = 76,
        [125] = 227, [126] = 231};
    return key < sizeof usages ? usages[key] : 0;
}
static void send_key(uint32_t key, bool down, bool repeat) {
    if (!keyboard_window || !window_known(keyboard_window) || wayland_presentation(keyboard_window))
        return;
    uint32_t usage = usage_for_key(key);
    if (!usage)
        return;
    char chars[128] = {0};
    if (key_state)
        xkb_state_key_get_utf8(key_state, key + 8, chars, sizeof chars);
    TKPEvent event = {.size = sizeof event,
                      .type = kTKPEventKey,
                      .window = keyboard_window,
                      .timestamp = now_seconds(),
                      .modifiers = modifiers()};
    event.u.key =
        (typeof(event.u.key)){.keyCode = usage, .down = down, .repeat = repeat, .characters = *chars ? chars : NULL};
    posix_post_event(&event);
    if (down && keyboard_window->text_input && *chars &&
        !(event.modifiers & (kTKPModifierControl | kTKPModifierCommand))) {
        event.type = kTKPEventText;
        event.u.text.text = chars;
        posix_post_event(&event);
    }
}
static void repeat_tick(void *ignored) {
    (void)ignored;
    send_key(repeat_key, true, true);
}
static void repeat_start(void *ignored) {
    (void)ignored;
    key_repeat_timer = NULL;
    repeat_tick(NULL);
    if (repeat_rate > 0)
        posix_timer_create(1.0 / repeat_rate, true, repeat_tick, NULL, &key_repeat_timer);
}
static void keyboard_key(void *ctx, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key,
                         uint32_t state) {
    (void)ctx;
    (void)k;
    (void)time;
    key_serial = serial;
    bool down = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    send_key(key, down, false);
    if (!down && repeat_key == key)
        clear_key_repeat();
    if (down && repeat_rate > 0 && keymap && xkb_keymap_key_repeats(keymap, key + 8)) {
        clear_key_repeat();
        repeat_key = key;
        posix_timer_create(repeat_delay / 1000.0, false, repeat_start, NULL, &key_repeat_timer);
    }
}
static void keyboard_modifiers(void *ctx, struct wl_keyboard *k, uint32_t serial, uint32_t depressed, uint32_t latched,
                               uint32_t locked, uint32_t group) {
    (void)ctx;
    (void)k;
    key_serial = serial;
    if (key_state)
        xkb_state_update_mask(key_state, depressed, latched, locked, 0, 0, group);
}
static void keyboard_repeat(void *ctx, struct wl_keyboard *k, int32_t rate, int32_t delay) {
    (void)ctx;
    (void)k;
    repeat_rate = rate;
    repeat_delay = delay;
}
static const struct wl_keyboard_listener keyboard_listener = {.keymap = keyboard_keymap,
                                                              .enter = keyboard_enter,
                                                              .leave = keyboard_leave,
                                                              .key = keyboard_key,
                                                              .modifiers = keyboard_modifiers,
                                                              .repeat_info = keyboard_repeat};
static void touch_down(void *ctx, struct wl_touch *t, uint32_t serial, uint32_t time, struct wl_surface *surface,
                       int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)ctx;
    (void)t;
    (void)serial;
    (void)time;
    for (size_t i = 0; i < 16; i++)
        if (!touches[i].active) {
            touches[i] =
                (typeof(touches[i])){id, surface_window(surface), {wl_fixed_to_double(x), wl_fixed_to_double(y)}, true};
            pointer_event(touches[i].window, kTKPPointerKindTouch, kTKPPointerDown, (uint32_t)i + 1,
                          touches[i].location, kTKPPointerButtonPrimary);
            break;
        }
}
static void touch_up(void *ctx, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id) {
    (void)ctx;
    (void)t;
    (void)serial;
    (void)time;
    for (size_t i = 0; i < 16; i++)
        if (touches[i].active && touches[i].native_id == id) {
            pointer_event(touches[i].window, kTKPPointerKindTouch, kTKPPointerUp, (uint32_t)i + 1, touches[i].location,
                          0);
            touches[i].active = false;
            break;
        }
}
static void touch_motion(void *ctx, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)ctx;
    (void)t;
    (void)time;
    for (size_t i = 0; i < 16; i++)
        if (touches[i].active && touches[i].native_id == id) {
            touches[i].location = (TKPPoint){wl_fixed_to_double(x), wl_fixed_to_double(y)};
            pointer_event(touches[i].window, kTKPPointerKindTouch, kTKPPointerMove, (uint32_t)i + 1,
                          touches[i].location, kTKPPointerButtonPrimary);
            break;
        }
}
static void touch_frame(void *ctx, struct wl_touch *t) {
    (void)ctx;
    (void)t;
}
static void touch_cancel(void *ctx, struct wl_touch *t) {
    (void)ctx;
    (void)t;
    for (size_t i = 0; i < 16; i++)
        if (touches[i].active) {
            pointer_event(touches[i].window, kTKPPointerKindTouch, kTKPPointerCancel, (uint32_t)i + 1,
                          touches[i].location, 0);
            touches[i].active = false;
        }
}
static const struct wl_touch_listener touch_listener = {
    .down = touch_down, .up = touch_up, .motion = touch_motion, .frame = touch_frame, .cancel = touch_cancel};
static void seat_capabilities(void *ctx, struct wl_seat *seat, uint32_t caps) {
    (void)ctx;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !wayland_pointer) {
        wayland_pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(wayland_pointer, &pointer_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && wayland_pointer) {
        wl_pointer_destroy(wayland_pointer);
        wayland_pointer = NULL;
        pointer_window = NULL;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !wayland_keyboard) {
        wayland_keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(wayland_keyboard, &keyboard_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && wayland_keyboard) {
        wl_keyboard_destroy(wayland_keyboard);
        wayland_keyboard = NULL;
        keyboard_leave(NULL, NULL, 0, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !wayland_touch) {
        wayland_touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(wayland_touch, &touch_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_TOUCH) && wayland_touch) {
        touch_cancel(NULL, NULL);
        wl_touch_destroy(wayland_touch);
        wayland_touch = NULL;
    }
}
static void seat_name(void *ctx, struct wl_seat *seat, const char *name) {
    (void)ctx;
    (void)seat;
    (void)name;
}
static const struct wl_seat_listener seat_listener = {.capabilities = seat_capabilities, .name = seat_name};
static void wayland_seat_ready(void) {
    if (wayland_seat)
        wl_seat_add_listener(wayland_seat, &seat_listener, NULL);
}
static void wayland_seat_removed(void) {
    seat_capabilities(NULL, wayland_seat, 0);
    if (key_state)
        xkb_state_unref(key_state);
    if (keymap)
        xkb_keymap_unref(keymap);
    if (key_context)
        xkb_context_unref(key_context);
    key_state = NULL;
    keymap = NULL;
    key_context = NULL;
    clear_key_repeat();
}

static void disconnect_wayland(void) {
    if (wayland_watch) {
        posix_unwatch_descriptor(wayland_watch);
        wayland_watch = NULL;
    }
    wayland_seat_removed();
    if (wayland_seat) {
        wl_seat_destroy(wayland_seat);
        wayland_seat = NULL;
    }
    while (outputs) {
        wayland_output *next = outputs->next;
        output_dispose(outputs);
        outputs = next;
    }
    if (wayland_output_manager) {
        zxdg_output_manager_v1_destroy(wayland_output_manager);
        wayland_output_manager = NULL;
    }
    if (wayland_shell) {
        xdg_wm_base_destroy(wayland_shell);
        wayland_shell = NULL;
    }
    if (wayland_shm) {
        wl_shm_destroy(wayland_shm);
        wayland_shm = NULL;
    }
    if (wayland_compositor) {
        wl_compositor_destroy(wayland_compositor);
        wayland_compositor = NULL;
    }
    if (wayland_registry) {
        wl_registry_destroy(wayland_registry);
        wayland_registry = NULL;
    }
    if (wayland_display) {
        wl_display_disconnect(wayland_display);
        wayland_display = NULL;
    }
    outputs_dirty = true;
    wayland_failed = false;
}
static void read_ready(void *ctx, int fd, TKPWatchEvents events) {
    (void)ctx;
    if (events & kTKPWatchError) {
        wayland_failed = true;
        return;
    }
    if (events & kTKPWatchReadable) {
        while (wl_display_prepare_read(wayland_display) != 0) {
            if (wl_display_dispatch_pending(wayland_display) < 0) {
                wayland_failed = true;
                return;
            }
        }
        struct pollfd check = {.fd = fd, .events = POLLIN};
        if (poll(&check, 1, 0) > 0 && (check.revents & POLLIN)) {
            if (wl_display_read_events(wayland_display) < 0)
                wayland_failed = true;
        } else
            wl_display_cancel_read(wayland_display);
        if (!wayland_failed && wl_display_dispatch_pending(wayland_display) < 0)
            wayland_failed = true;
    }
    topology_update();
    flush_wayland();
}
static TKPStatus wayland_initialize(const TKPHost *given) {
    if (started)
        return kTKPStatusInvalid;
    if (getenv("WAYLAND_DISPLAY") || getenv("WAYLAND_SOCKET")) {
        wayland_display = wl_display_connect(NULL);
        if (wayland_display) {
            wayland_registry = wl_display_get_registry(wayland_display);
            wl_registry_add_listener(wayland_registry, &registry_listener, NULL);
            if (wl_display_roundtrip(wayland_display) < 0 || wl_display_roundtrip(wayland_display) < 0 ||
                !wayland_compositor || !wayland_shell)
                disconnect_wayland();
        }
    }
    TKPStatus result = posix_initialize(given);
    if (result != kTKPStatusSuccess) {
#ifdef TKP_WLR
        wlr_shutdown();
#endif
        disconnect_wayland();
        return result;
    }
    if (wayland_display)
        posix_watch_descriptor(wl_display_get_fd(wayland_display), kTKPWatchReadable, read_ready, NULL, &wayland_watch);
    return kTKPStatusSuccess;
}
static void wayland_shutdown(void) {
    if (!started)
        return;
    for (TKPWindowRef w = windows; w; w = w->next)
        detach_window(w);
#ifdef TKP_WLR
    wlr_shutdown();
#endif
    disconnect_wayland();
    posix_shutdown();
    free(wayland_application_id);
    wayland_application_id = NULL;
}
static size_t wayland_pump(double timeout) {
    if (!started)
        return 0;
    double deadline = timeout < 0 ? -1 : now_seconds() + timeout;
    do {
#ifdef TKP_WLR
        if (wlr_display && !wlr_dispatch(now_seconds())) wlr_disconnect();
        if (wlr_dirty) wlr_publish();
#endif
        if (wayland_display && !wayland_failed) {
            if (wl_display_dispatch_pending(wayland_display) < 0)
                wayland_failed = true;
            topology_update();
            flush_wayland();
        }
        if (wayland_failed) {
            for (TKPWindowRef w = windows; w; w = w->next)
                detach_window(w);
#ifdef TKP_WLR
            wlr_shutdown();
#endif
            disconnect_wayland();
            topology_update();
        }
        double remaining = deadline < 0 ? -1 : fmax(0, deadline - now_seconds());
        double slice = wayland_display ? (remaining < 0 ? 0.01 : fmin(remaining, 0.01)) : remaining;
        size_t delivered = posix_pump_events(slice);
        if (delivered || !started)
            return delivered;
    } while (deadline < 0 || now_seconds() < deadline);
    return 0;
}
static void wayland_run(void) {
    if (!started)
        return;
    pthread_mutex_lock(&lock);
    stopping = false;
    pthread_mutex_unlock(&lock);
    for (;;) {
        wayland_pump(-1);
        pthread_mutex_lock(&lock);
        bool done = stopping;
        stopping = false;
        pthread_mutex_unlock(&lock);
        if (done || !started)
            return;
    }
}
static double wayland_deadline(void) {
    double due = posix_next_deadline();
    return wayland_display ? (due < 0 ? 0.01 : fmin(due, 0.01)) : due;
}

static TKPStatus wayland_window_create(const TKPWindowConfig *c, TKPWindowRef *out) {
    if (!c || c->size < sizeof *c || !out || !valid_frame(c->frame))
        return kTKPStatusInvalid;
    TKPWindowRef w;
    TKPStatus result = posix_window_create(c, &w);
    if (result != kTKPStatusSuccess)
        return result;
    result = desktop_window_apply(w, 0);
    if (result != kTKPStatusSuccess) {
        posix_window_destroy(w);
        return result;
    }
    *out = w;
    return kTKPStatusSuccess;
}
static void wayland_window_destroy(TKPWindowRef w) { desktop_window_destroy(w, false); }
static void wayland_title(TKPWindowRef w, const char *title) {
    if (!window_known(w))
        return;
    posix_window_set_title(w, title);
    wayland_window *h = host_window(w);
    if (h && h->toplevel)
        xdg_toplevel_set_title(h->toplevel, w->title);
    flush_wayland();
}
static void wayland_frame(TKPWindowRef w, TKPRect frame) {
    if (!window_known(w) || !valid_frame(frame))
        return;
    if (!wayland_display) {
        posix_window_set_frame(w, frame);
        return;
    }
    wayland_window *h = host_window(w);
    if (!h || h->fullscreen || h->maximized)
        return;
    h->width = (int)frame.size.width;
    h->height = (int)frame.size.height;
    w->frame.size = frame.size;
    xdg_surface_set_window_geometry(h->shell_surface, 0, 0, h->width, h->height);
    publish(w);
    post(kTKPEventWindowResized, w, fill_size, &w->frame.size);
    flush_wayland();
}
static void wayland_visible(TKPWindowRef w, bool visible) {
    if (!window_known(w))
        return;
    w->visible = visible;
    if (wayland_display) {
        if (!visible)
            detach_window(w);
        else if (!host_window(w))
            desktop_window_apply(w, w->preferred_monitor);
    }
    TKPEvent e = {.size = sizeof e, .type = kTKPEventWindowVisibility, .window = w, .timestamp = now_seconds()};
    e.u.visibility.visible = visible;
    posix_post_event(&e);
    reconcile(w->scene);
}
static void *window_surface(TKPWindowRef w, TKPSurfaceKind *kind) {
    struct wl_surface *surface =
        window_known(w) && w->surface_state == kTKPSurfaceStateReady && host_window(w) ? host_window(w)->surface : NULL;
    if (kind)
        *kind = surface ? kTKPSurfaceWayland : kTKPSurfaceNone;
    return surface;
}
static void *native_display(TKPSurfaceKind *kind) {
    if (kind)
        *kind = wayland_display ? kTKPSurfaceWayland : kTKPSurfaceNone;
    return wayland_display;
}
static size_t wayland_display_count(void) { return wayland_monitor_count; }
static TKPStatus wayland_display_info(size_t index, TKPDisplayInfo *out) {
    if (index >= wayland_monitor_count || !out || out->size < sizeof *out)
        return kTKPStatusInvalid;
    TKPMonitorInfo *m = &wayland_snapshot_monitors[index];
    out->frame = m->bounds;
    out->scale = m->scale > 0 ? m->scale : 1;
    out->refreshRate = m->refreshRate > 0 ? m->refreshRate : 60;
    return kTKPStatusSuccess;
}
static TKPStatus wayland_link_create(size_t index, void (*callback)(void *, double, double), void *context,
                                     TKPDisplayLinkRef *out) {
    if (index >= wayland_monitor_count)
        return kTKPStatusInvalid;
    return display_link_create_for_monitor(wayland_snapshot_monitors[index].identifier, callback, context, out);
}
static TKPStatus wayland_present(TKPWindowRef w, const TKPPixelBuffer *p) {
    if (!wayland_display)
        return display_present(w, p);
    if (!window_known(w) || !p || p->size < sizeof *p || !p->pixels || !p->width || !p->height ||
        p->stride < (size_t)p->width * 4 || (p->format != kTKPPixelBgra8 && p->format != kTKPPixelRgba8))
        return kTKPStatusInvalid;
    wayland_window *h = host_window(w);
    if (!h || !h->configured || !wayland_shm)
        return kTKPStatusUnavailable;
    pthread_mutex_lock(&lock);
    bool leased = w->leases != NULL;
    pthread_mutex_unlock(&lock);
    if (leased)
        return kTKPStatusUnavailable;
    unsigned outstanding = 0;
    for (wayland_buffer *b = h->buffers; b; b = b->next)
        ++outstanding;
    if (outstanding >= 3)
        return kTKPStatusUnavailable;
    uint32_t width = w->pixel_width, height = w->pixel_height;
    if (!width || !height || width > INT_MAX / 4 || height > INT_MAX / (width * 4))
        return kTKPStatusInvalid;
    size_t length = (size_t)width * height * 4;
    char path[] = "/tmp/tkp-wayland-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
        return kTKPStatusUnavailable;
    unlink(path);
    if (ftruncate(fd, length) != 0) {
        close(fd);
        return kTKPStatusUnavailable;
    }
    void *pixels = mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        close(fd);
        return kTKPStatusUnavailable;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(wayland_shm, fd, (int)length);
    close(fd);
    if (!pool) {
        munmap(pixels, length);
        return kTKPStatusUnavailable;
    }
    wayland_buffer *b = calloc(1, sizeof *b);
    if (!b) {
        wl_shm_pool_destroy(pool);
        munmap(pixels, length);
        return kTKPStatusNoMemory;
    }
    b->native = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!b->native) {
        munmap(pixels, length);
        free(b);
        return kTKPStatusUnavailable;
    }
    b->pixels = pixels;
    b->length = length;
    b->host = h;
    b->next = h->buffers;
    h->buffers = b;
    wl_buffer_add_listener(b->native, &buffer_listener, b);
    for (uint32_t y = 0; y < height; y++) {
        uint32_t *dst = (uint32_t *)pixels + (size_t)y * width;
        const uint8_t *src = (const uint8_t *)p->pixels + (size_t)((uint64_t)y * p->height / height) * p->stride;
        for (uint32_t x = 0; x < width; x++) {
            const uint8_t *c = src + ((uint64_t)x * p->width / width) * 4;
            dst[x] = ((uint32_t)c[3] << 24) | ((uint32_t)c[p->format == kTKPPixelRgba8 ? 0 : 2] << 16) |
                     ((uint32_t)c[1] << 8) | c[p->format == kTKPPixelRgba8 ? 2 : 0];
        }
    }
    pthread_mutex_lock(&lock);
    if (w->leases) {
        pthread_mutex_unlock(&lock);
        buffer_destroy(b);
        return kTKPStatusUnavailable;
    }
    wl_surface_attach(h->surface, b->native, 0, 0);
    if (wl_surface_get_version(h->surface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
        wl_surface_damage_buffer(h->surface, 0, 0, width, height);
    else
        wl_surface_damage(h->surface, 0, 0, h->width, h->height);
    wl_surface_commit(h->surface);
    pthread_mutex_unlock(&lock);
    w->visible = true;
    flush_wayland();
    return kTKPStatusSuccess;
}
static TKPStatus wayland_present_surface(TKPWindowRef w) {
    if (!window_known(w) || !w->ready)
        return kTKPStatusUnavailable;
    w->visible = true;
    flush_wayland();
    return kTKPStatusSuccess;
}
static const TKPDisplayInterface wayland_display_table = {.size = sizeof(TKPDisplayInterface),
                                                          .version = kTKPDisplayVersion,
                                                          .linkCreate = wayland_link_create,
                                                          .linkStart = display_link_start,
                                                          .linkStop = display_link_stop,
                                                          .linkDestroy = display_link_destroy,
                                                          .linkFrameDuration = display_link_frame_duration,
                                                          .present = wayland_present,
                                                          .presentSurface = wayland_present_surface,
                                                          .linkCreateForMonitor = display_link_create_for_monitor,
                                                          .linkTimingQuality = display_link_timing_quality,
                                                          .linkIsValid = display_link_is_valid};
static TKPStatus wayland_state(TKPWindowRef w, TKPWindowState state, int32_t index) {
    if (!wayland_display)
        return windowing_set_state(w, state, index);
    wayland_window *h = window_known(w) ? host_window(w) : NULL;
    if (!h || !h->toplevel || index < -1 || (unsigned)state > kTKPWindowStateFullscreen)
        return kTKPStatusInvalid;
    if (state == kTKPWindowStateFullscreen) {
        wayland_output *o = index >= 0 && (size_t)index < wayland_monitor_count
                                ? output_find(wayland_snapshot_monitors[index].identifier)
                                : NULL;
        if (index >= 0 && !o)
            return kTKPStatusInvalid;
        xdg_toplevel_set_fullscreen(h->toplevel, o ? o->native : NULL);
    } else {
        if (h->fullscreen)
            xdg_toplevel_unset_fullscreen(h->toplevel);
        if (state == kTKPWindowStateMaximized)
            xdg_toplevel_set_maximized(h->toplevel);
        else if (state == kTKPWindowStateMinimized)
            xdg_toplevel_set_minimized(h->toplevel);
        else if (h->maximized)
            xdg_toplevel_unset_maximized(h->toplevel);
    }
    flush_wayland();
    return kTKPStatusSuccess;
}
static TKPWindowState wayland_get_state(TKPWindowRef w) {
    wayland_window *h = window_known(w) ? host_window(w) : NULL;
    return h                 ? h->fullscreen  ? kTKPWindowStateFullscreen
                               : h->maximized ? kTKPWindowStateMaximized
                                              : kTKPWindowStateNormal
           : window_known(w) ? w->state
                             : kTKPWindowStateNormal;
}
static void wayland_limits(TKPWindowRef w, TKPSize min, TKPSize max) {
    wayland_window *h = window_known(w) ? host_window(w) : NULL;
    if (h && h->toplevel && min.width >= 0 && min.height >= 0 && max.width >= 0 && max.height >= 0) {
        xdg_toplevel_set_min_size(h->toplevel, min.width, min.height);
        xdg_toplevel_set_max_size(h->toplevel, max.width, max.height);
        flush_wayland();
    }
}
static bool wayland_active(TKPWindowRef w) { return window_known(w) && w->active; }
static double wayland_scale(TKPWindowRef w) {
    wayland_window *h = window_known(w) ? host_window(w) : NULL;
    return h ? h->scale : 1;
}
static void wayland_set_application_id(const char *identifier) {
    char *value = strdup(identifier ? identifier : "");
    if (!value)
        return;
    free(wayland_application_id);
    wayland_application_id = value;
    for (TKPWindowRef w = windows; w; w = w->next) {
        wayland_window *h = host_window(w);
        if (h && h->toplevel)
            xdg_toplevel_set_app_id(h->toplevel, value);
    }
    flush_wayland();
}
static const TKPWindowingInterface wayland_windowing = {.size = sizeof(TKPWindowingInterface),
                                                        .version = kTKPWindowingVersion,
                                                        .setState = wayland_state,
                                                        .getState = wayland_get_state,
                                                        .setSizeLimits = wayland_limits,
                                                        .setApplicationId = wayland_set_application_id,
                                                        .isActive = wayland_active,
                                                        .scale = wayland_scale,
                                                        .startSceneWindows = scene_windows_start,
                                                        .stopSceneWindows = scene_windows_stop,
                                                        .createInScene = scene_window_create,
                                                        .info = scene_window_info,
                                                        .assignMonitor = scene_window_assign_monitor,
                                                        .preferMode = scene_window_prefer_mode,
                                                        .acquireSurface = scene_window_acquire_surface,
                                                        .releaseSurface = scene_window_release_surface};
static const void *wayland_extension(const char *name, uint32_t version) {
    if (!name || !version)
        return NULL;
    if (!strcmp(name, kTKPDisplayExtension))
        return &wayland_display_table;
    if (!strcmp(name, kTKPWindowingExtension))
        return &wayland_windowing;
    return posix_extension(name, version);
}
static void configure_wayland(TKPInterface *table) {
    table->name = "wayland";
    table->initialize = wayland_initialize;
    table->shutdown = wayland_shutdown;
    table->pumpEvents = wayland_pump;
    table->run = wayland_run;
    table->nextDeadline = wayland_deadline;
    table->windowCreate = wayland_window_create;
    table->windowDestroy = wayland_window_destroy;
    table->windowSetTitle = wayland_title;
    table->windowSetFrame = wayland_frame;
    table->windowSetVisible = wayland_visible;
    table->windowNativeSurface = window_surface;
    table->nativeDisplay = native_display;
    table->displayCount = wayland_display_count;
    table->displayInfo = wayland_display_info;
    table->extension = wayland_extension;
}
