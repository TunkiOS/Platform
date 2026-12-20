/* Direct Wayland output enumeration. The compositor controls topology; the
 * PAL owns connection identities and immutable snapshots. */
#include "xdg-shell-client.h"
#include "xdg-output-client.h"
#include <math.h>
#ifdef TKP_WLR
#define TKP_NATIVE_MONITOR_CONFIGURATION
#include "../OutputManagement/wlr.inc"
#endif

typedef struct wayland_mode {
    uint32_t width, height, flags;
    int32_t refresh;
    struct wayland_mode *next;
} wayland_mode;

typedef struct wayland_output {
    uint32_t global;
    struct wl_output *native;
    struct zxdg_output_v1 *logical;
    TKPMonitorID id;
    char *name;
    int x, y, logical_x, logical_y, logical_width, logical_height;
    int scale, transform;
    bool position_known, logical_known, transform_known;
    wayland_mode *modes;
    struct wayland_output *next;
} wayland_output;

static struct wl_display *wayland_display;
static struct wl_registry *wayland_registry;
static struct wl_compositor *wayland_compositor;
static struct wl_shm *wayland_shm;
static struct wl_seat *wayland_seat;
static struct xdg_wm_base *wayland_shell;
static struct zxdg_output_manager_v1 *wayland_output_manager;
static wayland_output *outputs;
static bool outputs_dirty;
static TKPMonitorInfo *wayland_snapshot_monitors;
static size_t wayland_monitor_count;
static TKPMonitorID synthetic_monitor;
static void wayland_seat_ready(void);
static void wayland_seat_removed(void);

static wayland_output *output_find(TKPMonitorID id) {
    for (wayland_output *o = outputs; o; o = o->next)
        if (o->id == id)
            return o;
    return NULL;
}
static TKPMonitorID output_id(struct wl_output *native) {
    for (wayland_output *o = outputs; o; o = o->next)
        if (o->native == native)
            return o->id;
    return 0;
}
static void output_name(wayland_output *o, const char *name) {
    char *copy = copy_string(name ? name : "");
    if (copy) {
        free(o->name);
        o->name = copy;
        outputs_dirty = true;
    }
}
static void output_geometry(void *context, struct wl_output *native, int32_t x, int32_t y, int32_t pw, int32_t ph,
                            int32_t subpixel, const char *make, const char *model, int32_t transform) {
    (void)native;
    (void)pw;
    (void)ph;
    (void)subpixel;
    wayland_output *o = context;
    o->x = x;
    o->y = y;
    o->position_known = true;
    o->transform = transform;
    o->transform_known = true;
    if (!o->name)
        output_name(o, model && *model ? model : make);
    outputs_dirty = true;
}
static void output_mode(void *context, struct wl_output *native, uint32_t flags, int32_t width, int32_t height,
                        int32_t refresh) {
    (void)native;
    if (width <= 0 || height <= 0)
        return;
    wayland_output *o = context;
    wayland_mode *m = NULL;
    for (wayland_mode *item = o->modes; item; item = item->next) {
        if (flags & WL_OUTPUT_MODE_CURRENT)
            item->flags &= ~WL_OUTPUT_MODE_CURRENT;
        if (flags & WL_OUTPUT_MODE_PREFERRED)
            item->flags &= ~WL_OUTPUT_MODE_PREFERRED;
        if (item->width == (uint32_t)width && item->height == (uint32_t)height && item->refresh == refresh)
            m = item;
    }
    if (!m) {
        m = calloc(1, sizeof *m);
        if (!m)
            return;
        m->width = width;
        m->height = height;
        m->refresh = refresh;
        m->next = o->modes;
        o->modes = m;
    }
    m->flags = flags;
    outputs_dirty = true;
}
static void output_done(void *context, struct wl_output *native) {
    (void)context;
    (void)native;
    outputs_dirty = true;
}
static void output_scale(void *context, struct wl_output *native, int32_t scale) {
    (void)native;
    ((wayland_output *)context)->scale = scale > 0 ? scale : 1;
    outputs_dirty = true;
}
static void output_named(void *context, struct wl_output *native, const char *name) {
    (void)native;
    output_name(context, name);
}
static void output_description(void *context, struct wl_output *native, const char *description) {
    (void)context;
    (void)native;
    (void)description;
}
static const struct wl_output_listener output_listener = {.geometry = output_geometry,
                                                          .mode = output_mode,
                                                          .done = output_done,
                                                          .scale = output_scale,
                                                          .name = output_named,
                                                          .description = output_description};
static void logical_position(void *context, struct zxdg_output_v1 *logical, int32_t x, int32_t y) {
    (void)logical;
    wayland_output *o = context;
    o->logical_x = x;
    o->logical_y = y;
    outputs_dirty = true;
}
static void logical_size(void *context, struct zxdg_output_v1 *logical, int32_t w, int32_t h) {
    (void)logical;
    wayland_output *o = context;
    o->logical_width = w;
    o->logical_height = h;
    o->logical_known = w > 0 && h > 0;
    outputs_dirty = true;
}
static void logical_done(void *context, struct zxdg_output_v1 *logical) {
    (void)context;
    (void)logical;
    outputs_dirty = true;
}
static void logical_name(void *context, struct zxdg_output_v1 *logical, const char *name) {
    (void)logical;
    output_name(context, name);
}
static void logical_description(void *context, struct zxdg_output_v1 *logical, const char *description) {
    (void)context;
    (void)logical;
    (void)description;
}
static const struct zxdg_output_v1_listener logical_listener = {.logical_position = logical_position,
                                                                .logical_size = logical_size,
                                                                .done = logical_done,
                                                                .name = logical_name,
                                                                .description = logical_description};
static void bind_logical(wayland_output *o) {
    if (wayland_output_manager && !o->logical) {
        o->logical = zxdg_output_manager_v1_get_xdg_output(wayland_output_manager, o->native);
        if (o->logical)
            zxdg_output_v1_add_listener(o->logical, &logical_listener, o);
    }
}
static void output_dispose(wayland_output *o) {
    if (o->logical)
        zxdg_output_v1_destroy(o->logical);
    if (o->native) {
        if (wl_output_get_version(o->native) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
            wl_output_release(o->native);
        else
            wl_output_destroy(o->native);
    }
    while (o->modes) {
        wayland_mode *next = o->modes->next;
        free(o->modes);
        o->modes = next;
    }
    free(o->name);
    free(o);
}
static void shell_ping(void *context, struct xdg_wm_base *shell, uint32_t serial) {
    (void)context;
    xdg_wm_base_pong(shell, serial);
}
static const struct xdg_wm_base_listener shell_listener = {.ping = shell_ping};
static uint32_t seat_global;
static void registry_add(void *context, struct wl_registry *registry, uint32_t name, const char *interface,
                         uint32_t version) {
    (void)context;
    if (!strcmp(interface, wl_compositor_interface.name) && !wayland_compositor)
        wayland_compositor = wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
    else if (!strcmp(interface, wl_shm_interface.name) && !wayland_shm)
        wayland_shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    else if (!strcmp(interface, xdg_wm_base_interface.name) && !wayland_shell) {
        wayland_shell = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        if (wayland_shell)
            xdg_wm_base_add_listener(wayland_shell, &shell_listener, NULL);
    } else if (!strcmp(interface, wl_seat_interface.name) && !wayland_seat) {
        wayland_seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 5 ? version : 5);
        seat_global = name;
        wayland_seat_ready();
    } else if (!strcmp(interface, zxdg_output_manager_v1_interface.name) && !wayland_output_manager) {
        wayland_output_manager =
            wl_registry_bind(registry, name, &zxdg_output_manager_v1_interface, version < 3 ? version : 3);
        for (wayland_output *o = outputs; o; o = o->next)
            bind_logical(o);
    } else if (!strcmp(interface, wl_output_interface.name)) {
        wayland_output *o = calloc(1, sizeof *o);
        if (!o)
            return;
        o->native = wl_registry_bind(registry, name, &wl_output_interface, version < 4 ? version : 4);
        if (!o->native) {
            free(o);
            return;
        }
        o->global = name;
        o->scale = 1;
        o->id = ++next_identity;
        wayland_output **link = &outputs;
        while (*link)
            link = &(*link)->next;
        *link = o;
        wl_output_add_listener(o->native, &output_listener, o);
        bind_logical(o);
        outputs_dirty = true;
    }
}
static void registry_remove(void *context, struct wl_registry *registry, uint32_t name) {
    (void)context;
    (void)registry;
    for (wayland_output **link = &outputs; *link; link = &(*link)->next) {
        if ((*link)->global == name) {
            wayland_output *o = *link;
            *link = o->next;
            output_dispose(o);
            outputs_dirty = true;
            break;
        }
    }
    if (name == seat_global) {
        wayland_seat_removed();
        if (wayland_seat) {
            wl_seat_destroy(wayland_seat);
            wayland_seat = NULL;
        }
        seat_global = 0;
    }
}
static const struct wl_registry_listener registry_listener = {.global = registry_add, .global_remove = registry_remove};
static void free_snapshot_entries(TKPMonitorInfo *entries, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        free((void *)entries[i].name);
        free((void *)entries[i].modes);
    }
    free(entries);
}
static TKPStatus monitors_refresh(uint32_t removed, bool *changed) {
    (void)removed;
#ifdef TKP_WLR
    if (wayland_display) (void)wlr_connect();
    bool wlr_changed = wlr_dirty;
    wlr_dirty = false;
    if (wlr_changed) outputs_dirty = true;
    if (wlr_ready) {
        for (wayland_output *o = outputs; o; o = o->next) {
            wlr_head *head = wlr_find_name(o->name);
            if (head) o->id = head->id;
        }
    }
#endif
    if (!outputs_dirty && posix_topology_revision) {
        *changed = false;
        return kTKPStatusSuccess;
    }
    size_t count = 0;
    for (wayland_output *o = outputs; o; o = o->next)
        ++count;
    if (!wayland_display)
        count = 1;
    TKPMonitorInfo *entries = calloc(count, sizeof *entries);
    if (count && !entries)
        return kTKPStatusNoMemory;
    size_t index = 0;
    for (wayland_output *o = outputs; o; o = o->next) {
        TKPMonitorInfo *v = &entries[index++];
        v->size = sizeof *v;
        v->identifier = o->id;
        v->name = copy_string(o->name ? o->name : "Wayland output");
        if (!v->name) {
            free_snapshot_entries(entries, count);
            return kTKPStatusNoMemory;
        }
        v->capabilities = kTKPMonitorCapabilityPresentation | kTKPMonitorCapabilityInteractive;
        v->fields = kTKPMonitorFieldEnabled | kTKPMonitorFieldScale;
        v->enabled = true;
        v->scale = o->scale;
        if (o->transform_known) {
            v->fields |= kTKPMonitorFieldRotation;
            v->rotation = o->transform;
        }
        for (wayland_mode *m = o->modes; m; m = m->next)
            ++v->modeCount;
        TKPMonitorMode *modes = calloc(v->modeCount, sizeof *modes);
        v->modes = modes;
        if (v->modeCount && !modes) {
            free_snapshot_entries(entries, count);
            return kTKPStatusNoMemory;
        }
        if (v->modeCount)
            v->capabilities |= kTKPMonitorCapabilityModes;
        size_t j = 0;
        for (wayland_mode *m = o->modes; m; m = m->next) {
            modes[j] = (TKPMonitorMode){.size = sizeof *modes,
                                        .identifier = ++next_identity,
                                        .width = m->width,
                                        .height = m->height,
                                        .refreshRate = m->refresh / 1000.0,
                                        .preferred = (m->flags & WL_OUTPUT_MODE_PREFERRED) != 0};
            if (m->flags & WL_OUTPUT_MODE_CURRENT) {
                v->currentMode = modes[j].identifier;
                v->refreshRate = modes[j].refreshRate;
                bool rotate = (o->transform & 1) != 0;
                v->pixelWidth = rotate ? m->height : m->width;
                v->pixelHeight = rotate ? m->width : m->height;
                v->fields |= kTKPMonitorFieldPixels;
                if (v->refreshRate > 0)
                    v->fields |= kTKPMonitorFieldRefresh;
            }
            ++j;
        }
        if (o->logical_known) {
            v->bounds = (TKPRect){{o->logical_x, o->logical_y}, {o->logical_width, o->logical_height}};
            v->fields |= kTKPMonitorFieldBounds;
        } else if (o->position_known && v->pixelWidth) {
            v->bounds = (TKPRect){{o->x, o->y}, {v->pixelWidth / v->scale, v->pixelHeight / v->scale}};
            v->fields |= kTKPMonitorFieldBounds;
        }
    }
    if (!wayland_display) {
        TKPMonitorMode *mode = calloc(1, sizeof *mode);
        char *name = copy_string("POSIX virtual monitor");
        if (!mode || !name) {
            free(mode);
            free(name);
            free(entries);
            return kTKPStatusNoMemory;
        }
        if (!synthetic_monitor)
            synthetic_monitor = ++next_identity;
        TKPMonitorID id = synthetic_monitor;
        *mode = (TKPMonitorMode){.size = sizeof *mode,
                                 .identifier = ++next_identity,
                                 .width = 1024,
                                 .height = 768,
                                 .refreshRate = 60,
                                 .preferred = true};
        entries[0] =
            (TKPMonitorInfo){.size = sizeof *entries,
                             .identifier = id,
                             .name = name,
                             .kind = kTKPMonitorKindVirtual,
                             .fields = kTKPMonitorFieldBounds | kTKPMonitorFieldWorkArea | kTKPMonitorFieldPixels |
                                       kTKPMonitorFieldScale | kTKPMonitorFieldRefresh | kTKPMonitorFieldPrimary |
                                       kTKPMonitorFieldEnabled,
                             .capabilities = kTKPMonitorCapabilityModes | kTKPMonitorCapabilityPresentation |
                                             kTKPMonitorCapabilityInteractive,
                             .bounds = {{0, 0}, {1024, 768}},
                             .workArea = {{0, 0}, {1024, 768}},
                             .pixelWidth = 1024,
                             .pixelHeight = 768,
                             .scale = 1,
                             .refreshRate = 60,
                             .primary = true,
                             .enabled = true,
                             .currentMode = mode->identifier,
                             .modes = mode,
                             .modeCount = 1};
    }
    bool different = count != wayland_monitor_count || !posix_topology_revision;
#ifdef TKP_WLR
    different |= wlr_changed;
#endif
    for (size_t i = 0; i < count && !different; i++) {
        const TKPMonitorInfo *a = &wayland_snapshot_monitors[i], *b = &entries[i];
        different = a->identifier != b->identifier || a->fields != b->fields || a->capabilities != b->capabilities ||
                    a->scale != b->scale || a->rotation != b->rotation || a->pixelWidth != b->pixelWidth ||
                    a->pixelHeight != b->pixelHeight || a->refreshRate != b->refreshRate ||
                    a->modeCount != b->modeCount || memcmp(&a->bounds, &b->bounds, sizeof a->bounds) ||
                    strcmp(a->name ? a->name : "", b->name ? b->name : "");
        for (size_t j = 0; j < a->modeCount && !different; j++)
            different = a->modes[j].width != b->modes[j].width || a->modes[j].height != b->modes[j].height ||
                        a->modes[j].refreshRate != b->modes[j].refreshRate ||
                        a->modes[j].preferred != b->modes[j].preferred ||
                        (a->currentMode == a->modes[j].identifier) != (b->currentMode == b->modes[j].identifier);
    }
    if (!different) {
        free_snapshot_entries(entries, count);
        outputs_dirty = false;
        *changed = false;
        return kTKPStatusSuccess;
    }
#ifdef TKP_WLR
    if (wlr_ready && !wlr_changed) {
        wlr_reissue_modes();
        if (!wlr_update_snapshot()) wlr_ready = false;
    }
#endif
    free_snapshot_entries(wayland_snapshot_monitors, wayland_monitor_count);
    wayland_snapshot_monitors = entries;
    wayland_monitor_count = count;
    posix_monitor = count ? entries[0].identifier : 0;
    posix_topology_revision = ++next_identity;
    outputs_dirty = false;
    *changed = true;
    return kTKPStatusSuccess;
}
static TKPMonitorInfo *monitor_find(TKPMonitorID id) {
    for (size_t i = 0; i < wayland_monitor_count; i++)
        if (wayland_snapshot_monitors[i].identifier == id)
            return &wayland_snapshot_monitors[i];
    return NULL;
}
static bool monitor_known(TKPMonitorID id) {
#ifdef TKP_WLR
    if (wlr_ready) return wlr_info(id) != NULL;
#endif
    return monitor_find(id) != NULL;
}
#ifdef TKP_WLR
static bool monitor_available(TKPMonitorID id) {
    if (wlr_ready) {
        TKPMonitorInfo *info = wlr_info(id);
        return info && info->enabled;
    }
    return monitor_known(id);
}
#endif
static bool monitor_mode_known(TKPMonitorID id, TKPMonitorModeID mode) {
#ifdef TKP_WLR
    if (wlr_ready) return wlr_find_mode(wlr_find_head(id), mode) != NULL;
#endif
    TKPMonitorInfo *m = monitor_find(id);
    if (!m)
        return false;
    for (size_t i = 0; i < m->modeCount; i++)
        if (m->modes[i].identifier == mode)
            return true;
    return false;
}
static double monitor_frame_duration(TKPMonitorID id) {
    TKPMonitorInfo *m = monitor_find(id);
    return m && m->refreshRate > 0 ? 1 / m->refreshRate : 1.0 / 60;
}
static void monitor_destroy_snapshot(const TKPMonitorSnapshot *s) {
    if (!s)
        return;
    free_snapshot_entries((TKPMonitorInfo *)s->monitors, s->count);
    free((void *)s);
}
static TKPStatus monitor_copy_snapshot(const TKPMonitorSnapshot **out) {
    if (!out)
        return kTKPStatusInvalid;
    if (!started)
        return kTKPStatusUnavailable;
    TKPMonitorSnapshot *s = calloc(1, sizeof *s);
    if (!s)
        return kTKPStatusNoMemory;
    size_t count = wayland_monitor_count;
#ifdef TKP_WLR
    if (wlr_ready) count = wlr_snapshot_count;
#endif
    TKPMonitorInfo *entries = calloc(count, sizeof *entries);
    if (count && !entries) {
        free(s);
        return kTKPStatusNoMemory;
    }
    *s = (TKPMonitorSnapshot){
        .size = sizeof *s, .revision = posix_topology_revision, .monitors = entries, .count = count};
    for (size_t i = 0; i < count; i++) {
        TKPMonitorInfo *source = i < wayland_monitor_count ? &wayland_snapshot_monitors[i] : NULL;
#ifdef TKP_WLR
        if (wlr_ready) source = &wlr_snapshot_entries[i];
#endif
        entries[i] = *source;
        entries[i].name = source->name ? copy_string(source->name) : NULL;
        entries[i].modes = NULL;
        if (source->modeCount) {
            TKPMonitorMode *m = malloc(source->modeCount * sizeof *m);
            if (m)
                memcpy(m, source->modes, source->modeCount * sizeof *m);
            entries[i].modes = m;
        }
        if ((source->name && !entries[i].name) || (source->modeCount && !entries[i].modes)) {
            monitor_destroy_snapshot(s);
            return kTKPStatusNoMemory;
        }
        s->capabilities |= entries[i].capabilities;
    }
    *out = s;
    return kTKPStatusSuccess;
}
static void monitors_shutdown(void) {
    free_snapshot_entries(wayland_snapshot_monitors, wayland_monitor_count);
    wayland_snapshot_monitors = NULL;
    wayland_monitor_count = 0;
    posix_topology_revision = 0;
    synthetic_monitor = 0;
    outputs_dirty = true;
}
