/* wlr-output-management version 1 offers a compositor-authorized, atomic
 * test/apply protocol. Use a separate Wayland connection for configuration
 * so the same implementation can serve SDL and the direct Wayland backend. */
#include "wlr-output-client.h"
#include "wlr-output-protocol.inc"
#include <limits.h>
#include <wayland-client.h>

typedef struct wlr_mode wlr_mode;
typedef struct wlr_head wlr_head;
struct wlr_mode {
    struct zwlr_output_mode_v1 *proxy;
    wlr_head *head;
    TKPMonitorModeID id;
    uint64_t identity;
    int32_t width, height, refresh;
    bool preferred;
    wlr_mode *next;
};
struct wlr_head {
    struct zwlr_output_head_v1 *proxy;
    TKPMonitorID id;
    char *name, *description;
    bool enabled;
    int32_t x, y, transform;
    wl_fixed_t scale;
    wlr_mode *modes, *current;
    wlr_head *next;
};
typedef struct wlr_plan_item {
    TKPMonitorID head;
    uint64_t mode;
    bool enabled;
    int32_t x, y, transform;
    wl_fixed_t scale;
} wlr_plan_item;
typedef struct wlr_plan {
    size_t count;
    wlr_plan_item items[];
} wlr_plan;

static struct wl_display *wlr_display;
static struct wl_registry *wlr_registry;
static struct zwlr_output_manager_v1 *wlr_manager;
static uint32_t wlr_global, wlr_serial;
static bool wlr_ready, wlr_dirty, wlr_attempted;
static wlr_head *wlr_heads;
static TKPMonitorInfo *wlr_snapshot_entries;
static size_t wlr_snapshot_count;
static bool wlr_update_snapshot(void);
static void wlr_free_snapshot(TKPMonitorInfo *entries, size_t count);
static wlr_plan *wlr_saved, *wlr_applied;
static uint64_t wlr_transaction;
static TKPTimerRef wlr_timer;

static wlr_head *wlr_find_head(TKPMonitorID identifier) {
    for (wlr_head *head = wlr_heads; head; head = head->next)
        if (head->id == identifier)
            return head;
    return NULL;
}
static wlr_head *wlr_find_name(const char *name) {
    if (!name)
        return NULL;
    for (wlr_head *head = wlr_heads; head; head = head->next)
        if (head->name && !strcmp(head->name, name))
            return head;
    return NULL;
}
static wlr_mode *wlr_find_mode(wlr_head *head, TKPMonitorModeID id) {
    if (!head)
        return NULL;
    for (wlr_mode *mode = head->modes; mode; mode = mode->next)
        if (mode->id == id)
            return mode;
    return NULL;
}
static wlr_mode *wlr_find_native_mode(wlr_head *head, uint64_t identity) {
    if (!head)
        return NULL;
    for (wlr_mode *mode = head->modes; mode; mode = mode->next)
        if (mode->identity == identity)
            return mode;
    return NULL;
}
static void wlr_mode_destroy(wlr_mode *mode) {
    if (mode->head->current == mode)
        mode->head->current = NULL;
    for (wlr_mode **link = &mode->head->modes; *link; link = &(*link)->next)
        if (*link == mode) {
            *link = mode->next;
            break;
        }
    zwlr_output_mode_v1_destroy(mode->proxy);
    free(mode);
}
static void wlr_head_destroy(wlr_head *head) {
    for (wlr_head **link = &wlr_heads; *link; link = &(*link)->next)
        if (*link == head) {
            *link = head->next;
            break;
        }
    while (head->modes)
        wlr_mode_destroy(head->modes);
    zwlr_output_head_v1_destroy(head->proxy);
    free(head->description);
    free(head->name);
    free(head);
}
static void wlr_mode_size(void *context, struct zwlr_output_mode_v1 *proxy, int32_t width, int32_t height) {
    (void)proxy;
    wlr_mode *mode = context;
    mode->width = width;
    mode->height = height;
}
static void wlr_mode_refresh(void *context, struct zwlr_output_mode_v1 *proxy, int32_t refresh) {
    (void)proxy;
    ((wlr_mode *)context)->refresh = refresh;
}
static void wlr_mode_preferred(void *context, struct zwlr_output_mode_v1 *proxy) {
    (void)proxy;
    ((wlr_mode *)context)->preferred = true;
}
static void wlr_mode_finished(void *context, struct zwlr_output_mode_v1 *proxy) {
    (void)proxy;
    wlr_mode_destroy(context);
}
static const struct zwlr_output_mode_v1_listener wlr_mode_listener = {
    .size = wlr_mode_size,
    .refresh = wlr_mode_refresh,
    .preferred = wlr_mode_preferred,
    .finished = wlr_mode_finished,
};
static void wlr_head_name(void *context, struct zwlr_output_head_v1 *proxy, const char *name) {
    (void)proxy;
    wlr_head *head = context;
    free(head->name);
    head->name = strdup(name);
}
static void wlr_head_description(void *context, struct zwlr_output_head_v1 *proxy, const char *description) {
    (void)proxy;
    wlr_head *head = context;
    free(head->description);
    head->description = strdup(description);
}
static void wlr_head_physical(void *context, struct zwlr_output_head_v1 *proxy, int32_t width, int32_t height) {
    (void)context;
    (void)proxy;
    (void)width;
    (void)height;
}
static void wlr_head_mode(void *context, struct zwlr_output_head_v1 *proxy, struct zwlr_output_mode_v1 *native) {
    (void)proxy;
    wlr_head *head = context;
    wlr_mode *mode = calloc(1, sizeof *mode);
    if (!mode) {
        zwlr_output_mode_v1_destroy(native);
        return;
    }
    mode->head = head;
    mode->proxy = native;
    mode->identity = ++next_identity;
    mode->next = head->modes;
    head->modes = mode;
    zwlr_output_mode_v1_add_listener(native, &wlr_mode_listener, mode);
}
static void wlr_head_enabled(void *context, struct zwlr_output_head_v1 *proxy, int32_t enabled) {
    (void)proxy;
    ((wlr_head *)context)->enabled = enabled != 0;
}
static void wlr_head_current(void *context, struct zwlr_output_head_v1 *proxy, struct zwlr_output_mode_v1 *current) {
    (void)proxy;
    wlr_head *head = context;
    head->current = NULL;
    for (wlr_mode *mode = head->modes; mode; mode = mode->next)
        if (mode->proxy == current) {
            head->current = mode;
            break;
        }
}
static void wlr_head_position(void *context, struct zwlr_output_head_v1 *proxy, int32_t x, int32_t y) {
    (void)proxy;
    wlr_head *head = context;
    head->x = x;
    head->y = y;
}
static void wlr_head_transform(void *context, struct zwlr_output_head_v1 *proxy, int32_t transform) {
    (void)proxy;
    ((wlr_head *)context)->transform = transform;
}
static void wlr_head_scale(void *context, struct zwlr_output_head_v1 *proxy, wl_fixed_t scale) {
    (void)proxy;
    ((wlr_head *)context)->scale = scale;
}
static void wlr_head_finished(void *context, struct zwlr_output_head_v1 *proxy) {
    (void)proxy;
    wlr_head_destroy(context);
}
static const struct zwlr_output_head_v1_listener wlr_head_listener = {
    .name = wlr_head_name,
    .description = wlr_head_description,
    .physical_size = wlr_head_physical,
    .mode = wlr_head_mode,
    .enabled = wlr_head_enabled,
    .current_mode = wlr_head_current,
    .position = wlr_head_position,
    .transform = wlr_head_transform,
    .scale = wlr_head_scale,
    .finished = wlr_head_finished,
};
static void wlr_manager_head(void *context, struct zwlr_output_manager_v1 *manager,
                             struct zwlr_output_head_v1 *native) {
    (void)context;
    (void)manager;
    wlr_head *head = calloc(1, sizeof *head);
    if (!head) {
        zwlr_output_head_v1_destroy(native);
        return;
    }
    head->proxy = native;
    head->scale = wl_fixed_from_int(1);
    head->id = ++next_identity;
    head->next = wlr_heads;
    wlr_heads = head;
    zwlr_output_head_v1_add_listener(native, &wlr_head_listener, head);
}
static void wlr_reissue_modes(void) {
    for (wlr_head *head = wlr_heads; head; head = head->next)
        for (wlr_mode *mode = head->modes; mode; mode = mode->next)
            mode->id = ++next_identity;
}
static void wlr_manager_done(void *context, struct zwlr_output_manager_v1 *manager, uint32_t serial) {
    (void)context;
    (void)manager;
    wlr_serial = serial;
    wlr_ready = true;
    wlr_dirty = true;
    wlr_reissue_modes();
    if (!wlr_update_snapshot())
        wlr_ready = false;
}
static void wlr_manager_finished(void *context, struct zwlr_output_manager_v1 *manager) {
    (void)context;
    zwlr_output_manager_v1_destroy(manager);
    wlr_manager = NULL;
    wlr_ready = false;
    wlr_dirty = true;
}
static const struct zwlr_output_manager_v1_listener wlr_manager_listener = {
    .head = wlr_manager_head,
    .done = wlr_manager_done,
    .finished = wlr_manager_finished,
};
static void wlr_registry_global(void *context, struct wl_registry *registry, uint32_t name, const char *interface,
                                uint32_t version) {
    (void)context;
    if (wlr_manager || strcmp(interface, zwlr_output_manager_v1_interface.name) || version < 1)
        return;
    wlr_manager = wl_registry_bind(registry, name, &zwlr_output_manager_v1_interface, 1);
    if (wlr_manager) {
        wlr_global = name;
        zwlr_output_manager_v1_add_listener(wlr_manager, &wlr_manager_listener, NULL);
    }
}
static void wlr_registry_remove(void *context, struct wl_registry *registry, uint32_t name) {
    (void)context;
    (void)registry;
    if (name == wlr_global) {
        wlr_ready = false;
        wlr_dirty = true;
    }
}
static const struct wl_registry_listener wlr_registry_listener = {
    .global = wlr_registry_global,
    .global_remove = wlr_registry_remove,
};

static void wlr_disconnect(void) {
    while (wlr_heads)
        wlr_head_destroy(wlr_heads);
    if (wlr_manager)
        zwlr_output_manager_v1_destroy(wlr_manager);
    if (wlr_registry)
        wl_registry_destroy(wlr_registry);
    if (wlr_display)
        wl_display_disconnect(wlr_display);
    wlr_free_snapshot(wlr_snapshot_entries, wlr_snapshot_count);
    wlr_snapshot_entries = NULL;
    wlr_snapshot_count = 0;
    wlr_display = NULL;
    wlr_registry = NULL;
    wlr_manager = NULL;
    wlr_ready = false;
    wlr_dirty = true;
}

/* Avoid an indefinitely blocked PAL event pump if the compositor fails to
 * answer. All operations use this connection on the PAL thread. */
static bool wlr_dispatch(double deadline) {
    if (wl_display_prepare_read(wlr_display) != 0)
        return wl_display_dispatch_pending(wlr_display) >= 0;
    bool needs_write = wl_display_flush(wlr_display) < 0;
    if (needs_write && errno != EAGAIN) {
        wl_display_cancel_read(wlr_display);
        return false;
    }
    double remaining = deadline - now_seconds();
    int timeout = remaining > 0 ? (int)ceil(remaining * 1000) : 0;
    struct pollfd descriptor = {.fd = wl_display_get_fd(wlr_display), .events = POLLIN | (needs_write ? POLLOUT : 0)};
    int status = poll(&descriptor, 1, timeout);
    if (status > 0 && (descriptor.revents & POLLIN)) {
        if (wl_display_read_events(wlr_display) < 0)
            return false;
    } else
        wl_display_cancel_read(wlr_display);
    if (status < 0 && errno != EINTR)
        return false;
    if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))
        return false;
    if (descriptor.revents & POLLOUT) {
        if (wl_display_flush(wlr_display) < 0 && errno != EAGAIN)
            return false;
    }
    return wl_display_dispatch_pending(wlr_display) >= 0;
}
static void wlr_sync_done(void *context, struct wl_callback *callback, uint32_t serial) {
    (void)callback;
    (void)serial;
    *(bool *)context = true;
}
static const struct wl_callback_listener wlr_sync_listener = {.done = wlr_sync_done};
static bool wlr_sync(void) {
    struct wl_callback *callback = wl_display_sync(wlr_display);
    if (!callback)
        return false;
    bool done = false;
    wl_callback_add_listener(callback, &wlr_sync_listener, &done);
    double deadline = now_seconds() + 3;
    while (!done && now_seconds() < deadline)
        if (!wlr_dispatch(deadline))
            break;
    wl_callback_destroy(callback);
    return done;
}
static bool wlr_connect(void) {
    if (wlr_display)
        return wlr_ready;
    if (wlr_attempted)
        return false;
    wlr_attempted = true;
    if (!getenv("WAYLAND_DISPLAY") && !getenv("WAYLAND_SOCKET"))
        return false;
    /* WAYLAND_SOCKET is an inherited one-shot file descriptor. Do not consume
     * the primary window provider's connection. */
    if (getenv("WAYLAND_SOCKET") && !getenv("WAYLAND_DISPLAY"))
        return false;
    if (getenv("WAYLAND_SOCKET"))
        return false;
    wlr_display = wl_display_connect(NULL);
    if (!wlr_display)
        return false;
    wlr_registry = wl_display_get_registry(wlr_display);
    if (!wlr_registry || wl_registry_add_listener(wlr_registry, &wlr_registry_listener, NULL) < 0 || !wlr_sync() ||
        !wlr_manager || !wlr_sync() || !wlr_ready) {
        wlr_disconnect();
        return false;
    }
    return true;
}

static size_t wlr_head_count(void) {
    size_t count = 0;
    for (wlr_head *head = wlr_heads; head; head = head->next)
        ++count;
    return count;
}
static TKPMonitorCapabilities wlr_capabilities(const wlr_head *head) {
    TKPMonitorCapabilities caps = kTKPMonitorCapabilityTemporary;
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    // PureDarwin's Argon/neuswc advertises this protocol but its current
    // implementation only changes modes; position, scale and transform are
    // ignored and disabling an output is explicitly rejected.
    bool argon = desktop && !strcmp(desktop, "Argon");
    if (!argon)
        caps |= kTKPMonitorCapabilityConfigurePosition | kTKPMonitorCapabilityConfigureScale |
                kTKPMonitorCapabilityConfigureRotation;
    if (head->modes) {
        caps |= kTKPMonitorCapabilityModes | kTKPMonitorCapabilityConfigureMode;
        if (!argon)
            caps |= kTKPMonitorCapabilityConfigureEnabled;
    }
    if (head->enabled)
        caps |= kTKPMonitorCapabilityPresentation | kTKPMonitorCapabilityInteractive;
    return caps;
}
static bool wlr_monitor_info(wlr_head *head, TKPMonitorInfo *out) {
    *out = (TKPMonitorInfo){.size = sizeof *out,
                            .identifier = head->id,
                            .fields = kTKPMonitorFieldEnabled,
                            .capabilities = wlr_capabilities(head),
                            .enabled = head->enabled};
    out->name = strdup(head->name ? head->name : "");
    if (!out->name)
        return false;
    if (head->enabled) {
        out->fields |= kTKPMonitorFieldScale | kTKPMonitorFieldRotation;
        out->scale = wl_fixed_to_double(head->scale);
        out->rotation = (TKPMonitorRotation)head->transform;
        if (head->current && head->current->width > 0 && head->current->height > 0 && out->scale > 0) {
            wlr_mode *mode = head->current;
            bool swap = (head->transform & 1) != 0;
            out->pixelWidth = mode->width;
            out->pixelHeight = mode->height;
            out->bounds = (TKPRect){{head->x, head->y},
                                    {round((swap ? mode->height : mode->width) / out->scale),
                                     round((swap ? mode->width : mode->height) / out->scale)}};
            out->fields |= kTKPMonitorFieldBounds | kTKPMonitorFieldPixels;
            out->refreshRate = mode->refresh / 1000.0;
            if (mode->refresh > 0)
                out->fields |= kTKPMonitorFieldRefresh;
        }
    }
    for (wlr_mode *mode = head->modes; mode; mode = mode->next)
        if (mode->width > 0 && mode->height > 0)
            ++out->modeCount;
    if (out->modeCount) {
        TKPMonitorMode *modes = calloc(out->modeCount, sizeof *modes);
        if (!modes) {
            free((void *)out->name);
            out->name = NULL;
            return false;
        }
        out->modes = modes;
        size_t i = 0;
        for (wlr_mode *mode = head->modes; mode; mode = mode->next) {
            if (mode->width <= 0 || mode->height <= 0)
                continue;
            modes[i++] = (TKPMonitorMode){.size = sizeof *modes,
                                          .identifier = mode->id,
                                          .width = mode->width,
                                          .height = mode->height,
                                          .refreshRate = mode->refresh / 1000.0,
                                          .preferred = mode->preferred};
            if (head->enabled && mode == head->current)
                out->currentMode = mode->id;
        }
    }
    return true;
}

static void wlr_free_snapshot(TKPMonitorInfo *entries, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        free((void *)entries[i].name);
        free((void *)entries[i].modes);
    }
    free(entries);
}
static bool wlr_update_snapshot(void) {
    size_t count = wlr_head_count();
    TKPMonitorInfo *entries = calloc(count, sizeof *entries);
    if (count && !entries)
        return false;
    size_t i = 0;
    for (wlr_head *head = wlr_heads; head; head = head->next) {
        if (!wlr_monitor_info(head, &entries[i++])) {
            wlr_free_snapshot(entries, count);
            return false;
        }
    }
    wlr_free_snapshot(wlr_snapshot_entries, wlr_snapshot_count);
    wlr_snapshot_entries = entries;
    wlr_snapshot_count = count;
    return true;
}
static TKPMonitorInfo *wlr_info(TKPMonitorID identifier) {
    if (!wlr_ready)
        return NULL;
    for (size_t i = 0; i < wlr_snapshot_count; ++i)
        if (wlr_snapshot_entries[i].identifier == identifier)
            return &wlr_snapshot_entries[i];
    return NULL;
}
static wlr_plan *wlr_current_plan(void) {
    size_t count = wlr_head_count();
    wlr_plan *plan = calloc(1, sizeof *plan + count * sizeof *plan->items);
    if (!plan)
        return NULL;
    plan->count = count;
    size_t i = 0;
    for (wlr_head *head = wlr_heads; head; head = head->next) {
        wlr_mode *mode = head->current;
        if (!mode && !head->enabled) {
            for (mode = head->modes; mode && !mode->preferred; mode = mode->next) {
            }
            if (!mode)
                mode = head->modes;
        }
        plan->items[i++] = (wlr_plan_item){.head = head->id,
                                           .mode = mode ? mode->identity : 0,
                                           .enabled = head->enabled,
                                           .x = head->x,
                                           .y = head->y,
                                           .transform = head->transform,
                                           .scale = head->scale};
    }
    return plan;
}
static wlr_plan_item *wlr_plan_find(wlr_plan *plan, TKPMonitorID head) {
    if (!plan)
        return NULL;
    for (size_t i = 0; i < plan->count; ++i)
        if (plan->items[i].head == head)
            return &plan->items[i];
    return NULL;
}
static bool wlr_plan_equal(wlr_plan *a, wlr_plan *b) {
    if (!a || !b || a->count != b->count)
        return false;
    for (size_t i = 0; i < a->count; ++i) {
        wlr_plan_item *left = &a->items[i], *right = wlr_plan_find(b, left->head);
        if (!right || left->enabled != right->enabled)
            return false;
        if (left->enabled && (left->mode != right->mode || left->x != right->x || left->y != right->y ||
                              left->transform != right->transform || left->scale != right->scale))
            return false;
    }
    return true;
}
typedef struct wlr_reply {
    bool done;
    TKPMonitorResult result;
} wlr_reply;
static void wlr_success(void *context, struct zwlr_output_configuration_v1 *configuration) {
    (void)configuration;
    *(wlr_reply *)context = (wlr_reply){.done = true, .result = kTKPMonitorResultSuccess};
}
static void wlr_failed(void *context, struct zwlr_output_configuration_v1 *configuration) {
    (void)configuration;
    *(wlr_reply *)context = (wlr_reply){.done = true, .result = kTKPMonitorResultFailed};
}
static void wlr_canceled(void *context, struct zwlr_output_configuration_v1 *configuration) {
    (void)configuration;
    *(wlr_reply *)context = (wlr_reply){.done = true, .result = kTKPMonitorResultStale};
}
static const struct zwlr_output_configuration_v1_listener wlr_configuration_listener = {
    .succeeded = wlr_success,
    .failed = wlr_failed,
    .cancelled = wlr_canceled,
};

static TKPMonitorResult wlr_send(wlr_plan *plan, bool test) {
    if (!wlr_ready || !wlr_manager || plan->count != wlr_head_count())
        return kTKPMonitorResultStale;
    size_t enabled = 0;
    for (size_t i = 0; i < plan->count; ++i) {
        wlr_plan_item *item = &plan->items[i];
        wlr_head *head = wlr_find_head(item->head);
        if (!head || (item->enabled && item->mode && !wlr_find_native_mode(head, item->mode)))
            return kTKPMonitorResultStale;
        if (item->enabled)
            ++enabled;
    }
    if (!enabled)
        return kTKPMonitorResultInvalid;
    struct zwlr_output_configuration_v1 *configuration =
        zwlr_output_manager_v1_create_configuration(wlr_manager, wlr_serial);
    if (!configuration)
        return kTKPMonitorResultUnavailable;
    wlr_reply reply = {.result = kTKPMonitorResultUnavailable};
    zwlr_output_configuration_v1_add_listener(configuration, &wlr_configuration_listener, &reply);
    bool valid = true;
    for (size_t i = 0; i < plan->count; ++i) {
        wlr_plan_item *item = &plan->items[i];
        wlr_head *head = wlr_find_head(item->head);
        if (!item->enabled) {
            zwlr_output_configuration_v1_disable_head(configuration, head->proxy);
            continue;
        }
        struct zwlr_output_configuration_head_v1 *target =
            zwlr_output_configuration_v1_enable_head(configuration, head->proxy);
        if (!target) {
            valid = false;
            break;
        }
        wlr_mode *mode = wlr_find_native_mode(head, item->mode);
        if (mode)
            zwlr_output_configuration_head_v1_set_mode(target, mode->proxy);
        zwlr_output_configuration_head_v1_set_position(target, item->x, item->y);
        zwlr_output_configuration_head_v1_set_transform(target, item->transform);
        zwlr_output_configuration_head_v1_set_scale(target, item->scale);
        zwlr_output_configuration_head_v1_destroy(target);
    }
    if (valid) {
        if (test)
            zwlr_output_configuration_v1_test(configuration);
        else
            zwlr_output_configuration_v1_apply(configuration);
        double deadline = now_seconds() + 3;
        while (!reply.done && now_seconds() < deadline && wlr_ready)
            if (!wlr_dispatch(deadline))
                break;
    }
    zwlr_output_configuration_v1_destroy(configuration);
    if (!wlr_sync()) {
        wlr_disconnect();
        return kTKPMonitorResultUnavailable;
    }
    return reply.result;
}

/* The compositor reports actual state after each completed test/apply. The
 * window backend uses this hook to reconcile its own wl_output/SDL records. */
static void wlr_publish(void);

static void wlr_clear_transaction(bool cancel_timer) {
    if (cancel_timer && wlr_timer)
        posix_timer_cancel(wlr_timer);
    wlr_timer = NULL;
    free(wlr_saved);
    free(wlr_applied);
    wlr_saved = wlr_applied = NULL;
    wlr_transaction = 0;
}
static TKPMonitorResult wlr_restore(void) {
    if (!wlr_display || !wlr_sync())
        return kTKPMonitorResultUnavailable;
    wlr_plan *current = wlr_current_plan();
    if (!wlr_plan_equal(current, wlr_applied)) {
        free(current);
        return kTKPMonitorResultStale;
    }
    free(current);
    TKPMonitorResult result = wlr_send(wlr_saved, false);
    if (result == kTKPMonitorResultSuccess) {
        current = wlr_current_plan();
        if (!wlr_plan_equal(current, wlr_saved))
            result = kTKPMonitorResultFailed;
        free(current);
    }
    return result;
}
static void wlr_timeout(void *context) {
    (void)context;
    wlr_timer = NULL;
    if (wlr_saved)
        (void)wlr_restore();
    wlr_clear_transaction(false);
    wlr_publish();
}

static TKPMonitorResult wlr_configure(const TKPMonitorRequest *request, uint64_t *transaction) {
    if (!wlr_ready || !wlr_display)
        return kTKPMonitorResultUnsupported;
    if (request->operation == kTKPMonitorOperationPersistent ||
        (request->operation == kTKPMonitorOperationConfirm && request->persist))
        return kTKPMonitorResultUnsupported;
    if (!wlr_sync()) {
        wlr_disconnect();
        wlr_publish();
        return kTKPMonitorResultUnavailable;
    }
    if (wlr_dirty) {
        wlr_publish();
        return kTKPMonitorResultStale;
    }
    if (request->operation == kTKPMonitorOperationConfirm || request->operation == kTKPMonitorOperationRollback) {
        if (request->transaction != wlr_transaction || !wlr_transaction)
            return kTKPMonitorResultStale;
        TKPMonitorResult result;
        if (request->operation == kTKPMonitorOperationRollback)
            result = wlr_restore();
        else {
            wlr_plan *actual = wlr_current_plan();
            result = wlr_plan_equal(actual, wlr_applied) ? kTKPMonitorResultSuccess : kTKPMonitorResultStale;
            free(actual);
        }
        if (result == kTKPMonitorResultSuccess || result == kTKPMonitorResultStale)
            wlr_clear_transaction(true);
        wlr_publish();
        return result;
    }
    if (wlr_transaction && request->operation != kTKPMonitorOperationValidate)
        return kTKPMonitorResultUnavailable;
    wlr_plan *saved = wlr_current_plan(), *desired = wlr_current_plan();
    TKPMonitorResult result = kTKPMonitorResultFailed;
    if (!saved || !desired)
        goto finish;
    for (size_t i = 0; i < request->configurationCount; ++i) {
        const TKPMonitorConfiguration *change = &request->configurations[i];
        wlr_head *head = wlr_find_head(change->monitor);
        wlr_plan_item *item = wlr_plan_find(desired, change->monitor);
        if (!head || !item) {
            result = kTKPMonitorResultStale;
            goto finish;
        }
        if (change->changes & ~wlr_capabilities(head)) {
            result = kTKPMonitorResultUnsupported;
            goto finish;
        }
        if (change->changes & kTKPMonitorCapabilityConfigureEnabled)
            item->enabled = change->enabled;
        if (change->changes & kTKPMonitorCapabilityConfigureMode) {
            wlr_mode *mode = wlr_find_mode(head, change->mode);
            if (!mode) {
                result = kTKPMonitorResultStale;
                goto finish;
            }
            item->mode = mode->identity;
        }
        if (change->changes & kTKPMonitorCapabilityConfigurePosition) {
            if (change->position.x < INT32_MIN || change->position.x > INT32_MAX || change->position.y < INT32_MIN ||
                change->position.y > INT32_MAX || floor(change->position.x) != change->position.x ||
                floor(change->position.y) != change->position.y) {
                result = kTKPMonitorResultInvalid;
                goto finish;
            }
            item->x = (int32_t)change->position.x;
            item->y = (int32_t)change->position.y;
        }
        if (change->changes & kTKPMonitorCapabilityConfigureScale) {
            if (change->scale < 1.0 / 256 || change->scale > INT32_MAX / 256.0) {
                result = kTKPMonitorResultInvalid;
                goto finish;
            }
            item->scale = wl_fixed_from_double(change->scale);
        }
        if (change->changes & kTKPMonitorCapabilityConfigureRotation)
            item->transform = change->rotation;
    }
    result = wlr_send(desired, true);
    if (result != kTKPMonitorResultSuccess || request->operation == kTKPMonitorOperationValidate)
        goto finish;
    result = wlr_send(desired, false);
    if (result != kTKPMonitorResultSuccess)
        goto finish;
    wlr_applied = wlr_current_plan();
    bool matches = wlr_applied != NULL;
    for (size_t i = 0; matches && i < request->configurationCount; ++i) {
        const TKPMonitorConfiguration *change = &request->configurations[i];
        wlr_plan_item *actual = wlr_plan_find(wlr_applied, change->monitor);
        wlr_plan_item *target = wlr_plan_find(desired, change->monitor);
        matches = actual && target && actual->enabled == target->enabled;
        if (matches && target->enabled) {
            matches = (!(change->changes & kTKPMonitorCapabilityConfigureMode) || actual->mode == target->mode) &&
                      (!(change->changes & kTKPMonitorCapabilityConfigurePosition) ||
                       (actual->x == target->x && actual->y == target->y)) &&
                      (!(change->changes & kTKPMonitorCapabilityConfigureScale) || actual->scale == target->scale) &&
                      (!(change->changes & kTKPMonitorCapabilityConfigureRotation) || actual->transform == target->transform);
        }
    }
    wlr_saved = saved;
    saved = NULL;
    if (!matches || posix_timer_create(request->confirmationDuration > 0 ? request->confirmationDuration : 15,
                                           false, wlr_timeout, NULL, &wlr_timer) != kTKPStatusSuccess) {
        (void)wlr_send(wlr_saved, false);
        wlr_clear_transaction(false);
        result = kTKPMonitorResultFailed;
        goto finish;
    }
    wlr_transaction = ++next_identity;
    *transaction = wlr_transaction;
finish:
    free(saved);
    free(desired);
    wlr_publish();
    return result;
}
static void wlr_shutdown(void) {
    if (wlr_saved && wlr_display)
        (void)wlr_restore();
    wlr_clear_transaction(true);
    wlr_disconnect();
    wlr_attempted = false;
    wlr_dirty = false;
}
