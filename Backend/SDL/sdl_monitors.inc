/* SDL display identities belong to the active video session. Copy SDL's
 * enumeration into owned records, never retain its transient mode pointers. */
#ifdef TKP_XRANDR
#define TKP_NATIVE_MONITOR_CONFIGURATION
#include "../XRandR/randr.inc"
#include "../XRandR/monitors.inc"
#endif
#ifdef TKP_WLR
#ifndef TKP_NATIVE_MONITOR_CONFIGURATION
#define TKP_NATIVE_MONITOR_CONFIGURATION
#endif
#include "../OutputManagement/wlr.inc"
#endif

#ifdef TKP_SERVICE_MONITORS
#ifndef TKP_NATIVE_MONITOR_CONFIGURATION
#define TKP_NATIVE_MONITOR_CONFIGURATION
#endif
#include "../ServiceMonitors/monitors.inc"
#endif

typedef struct sdl_monitor {
    SDL_DisplayID native;
    TKPMonitorInfo info;
    SDL_DisplayMode *native_modes;
} sdl_monitor;

static sdl_monitor *sdl_monitors;
static size_t sdl_monitor_count;

static sdl_monitor *monitor_find(TKPMonitorID identifier) {
    for (size_t i = 0; i < sdl_monitor_count; ++i)
        if (sdl_monitors[i].info.identifier == identifier) return &sdl_monitors[i];
    return NULL;
}
static bool monitor_known(TKPMonitorID identifier) {
#ifdef TKP_XRANDR
    if (randr_display) return randr_monitor_by_id(identifier) != NULL;
#endif
#ifdef TKP_WLR
    if (wlr_ready) return wlr_info(identifier) != NULL;
#endif
#ifdef TKP_SERVICE_MONITORS
    if (service_native) return service_monitor_info(identifier) != NULL;
#endif
    return monitor_find(identifier) != NULL;
}
#if defined(TKP_XRANDR) || defined(TKP_WLR) || defined(TKP_SERVICE_MONITORS)
static bool monitor_available(TKPMonitorID identifier) {
#ifdef TKP_XRANDR
    if (randr_display) {
        randr_monitor *entry = randr_monitor_by_id(identifier);
        return entry && entry->info.enabled;
    }
#endif
#ifdef TKP_WLR
    if (wlr_ready) {
        TKPMonitorInfo *entry = wlr_info(identifier);
        return entry && entry->enabled;
    }
#endif
#ifdef TKP_SERVICE_MONITORS
    if (service_native) {
        TKPMonitorInfo *entry = service_monitor_info(identifier);
        return entry && entry->enabled;
    }
#endif
    return monitor_known(identifier);
}
#endif
static TKPMonitorID monitor_from_native(SDL_DisplayID native) {
    for (size_t i = 0; i < sdl_monitor_count; ++i)
        if (sdl_monitors[i].native == native) return sdl_monitors[i].info.identifier;
    return 0;
}
static double monitor_frame_duration(TKPMonitorID identifier) {
    sdl_monitor *monitor = monitor_find(identifier);
    return monitor && monitor->info.refreshRate > 0 ? 1.0 / monitor->info.refreshRate : 1.0 / 60.0;
}
static TKPRect monitor_rect(SDL_Rect rect) {
    return (TKPRect){{rect.x, rect.y}, {rect.w, rect.h}};
}
static void monitors_dispose(sdl_monitor *monitors, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        free((void *)monitors[i].info.name);
        free((void *)monitors[i].info.modes);
        free(monitors[i].native_modes);
    }
    free(monitors);
}

static bool mode_equal(const SDL_DisplayMode *left, const SDL_DisplayMode *right) {
    return left->w == right->w && left->h == right->h &&
        left->refresh_rate == right->refresh_rate && left->pixel_density == right->pixel_density &&
        left->refresh_rate_numerator == right->refresh_rate_numerator &&
        left->refresh_rate_denominator == right->refresh_rate_denominator &&
        left->format == right->format;
}

static int orientation_angle(SDL_DisplayOrientation orientation) {
    switch (orientation) {
    case SDL_ORIENTATION_LANDSCAPE: return 0;
    case SDL_ORIENTATION_PORTRAIT: return 1;
    case SDL_ORIENTATION_LANDSCAPE_FLIPPED: return 2;
    case SDL_ORIENTATION_PORTRAIT_FLIPPED: return 3;
    default: return -1;
    }
}

static uint32_t monitor_pixels(int size, float density) {
    return (uint32_t)(size * (density > 0 ? density : 1) + 0.5);
}
#ifdef TKP_WLR
static wlr_head *wlr_sdl_monitor(SDL_DisplayID native) {
    if (!wlr_ready) return NULL;
    const char *name = SDL_GetDisplayName(native);
    SDL_Rect bounds;
    if (!SDL_GetDisplayBounds(native, &bounds)) return NULL;
    wlr_head *named = wlr_find_name(name);
    if (named && named->enabled) return named;
    wlr_head *match = NULL;
    size_t matches = 0;
    for (wlr_head *head = wlr_heads; head; head = head->next) {
        TKPMonitorInfo *info = wlr_info(head->id);
        if (!info || !info->enabled || !(info->fields & kTKPMonitorFieldBounds)) continue;
        if (name && ((head->name && !strcmp(name, head->name)) ||
            (head->description && !strcmp(name, head->description)))) return head;
        TKPRect frame = info->bounds;
        if (bounds.x == frame.origin.x && bounds.y == frame.origin.y &&
            bounds.w == frame.size.width && bounds.h == frame.size.height) { match = head; ++matches; }
    }
    return matches == 1 ? match : NULL;
}
#endif

static bool monitor_read(sdl_monitor *record, SDL_DisplayID native) {
    record->native = native;
    TKPMonitorInfo *info = &record->info;
#ifdef TKP_XRANDR
    randr_monitor *randr = randr_sdl_monitor(native);
#endif
    info->size = sizeof *info;
    info->identifier = monitor_from_native(native);
#ifdef TKP_XRANDR
    if (randr) info->identifier = randr->info.identifier;
#endif
#ifdef TKP_WLR
    wlr_head *head = wlr_sdl_monitor(native);
    if (head) info->identifier = head->id;
#endif
#ifdef TKP_SERVICE_MONITORS
    TKPMonitorInfo *service = service_monitor_sdl(native);
    if (service) info->identifier = service->identifier;
#endif
    if (!info->identifier) info->identifier = ++next_identity;
    const char *name = SDL_GetDisplayName(native);
    if (name && !(info->name = copy_string(name))) return false;
    const char *driver = SDL_GetCurrentVideoDriver();
    if (driver && (!strcmp(driver, "dummy") || !strcmp(driver, "offscreen")))
        info->kind = kTKPMonitorKindVirtual;
    info->capabilities = kTKPMonitorCapabilityPresentation | kTKPMonitorCapabilityInteractive;
    info->fields = kTKPMonitorFieldPrimary | kTKPMonitorFieldEnabled;
    info->primary = native == SDL_GetPrimaryDisplay();
    info->enabled = true;
    SDL_Rect rect;
    if (SDL_GetDisplayBounds(native, &rect)) {
        info->bounds = monitor_rect(rect);
        info->fields |= kTKPMonitorFieldBounds;
    }
    if (SDL_GetDisplayUsableBounds(native, &rect)) {
        info->workArea = monitor_rect(rect);
        info->fields |= kTKPMonitorFieldWorkArea;
    }
    float scale = SDL_GetDisplayContentScale(native);
    if (scale > 0) { info->scale = scale; info->fields |= kTKPMonitorFieldScale; }
    int natural = orientation_angle(SDL_GetNaturalDisplayOrientation(native));
    int current = orientation_angle(SDL_GetCurrentDisplayOrientation(native));
    if (natural >= 0 && current >= 0) {
        info->rotation = (TKPMonitorRotation)((current - natural + 4) % 4);
        info->fields |= kTKPMonitorFieldRotation;
    }
    const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(native);
    const SDL_DisplayMode *desktop = SDL_GetDesktopDisplayMode(native);
    if (mode) {
        info->pixelWidth = monitor_pixels(mode->w, mode->pixel_density);
        info->pixelHeight = monitor_pixels(mode->h, mode->pixel_density);
        info->fields |= kTKPMonitorFieldPixels;
        if (mode->refresh_rate > 0) {
            info->refreshRate = mode->refresh_rate;
            info->fields |= kTKPMonitorFieldRefresh;
        }
    }
    int count = 0;
    SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(native, &count);
    size_t capacity = (count > 0 ? (size_t)count : 0) + (mode != NULL);
    if (capacity) {
        TKPMonitorMode *entries = calloc(capacity, sizeof *entries);
        record->native_modes = calloc(capacity, sizeof *record->native_modes);
        info->modes = entries;
        if (!entries || !record->native_modes) { SDL_free(modes); return false; }
        for (int i = 0; i < count; ++i) record->native_modes[info->modeCount++] = *modes[i];
        if (mode) {
            size_t i = 0;
            while (i < info->modeCount && !mode_equal(mode, &record->native_modes[i])) ++i;
            if (i == info->modeCount) record->native_modes[info->modeCount++] = *mode;
            /* Temporarily store index+1 until the revision's mode IDs are assigned. */
            info->currentMode = i + 1;
        }
        for (size_t i = 0; i < info->modeCount; ++i) {
            SDL_DisplayMode *entry = &record->native_modes[i];
            entry->internal = NULL;
            entries[i] = (TKPMonitorMode) {
                .size = sizeof *entries, .width = monitor_pixels(entry->w, entry->pixel_density),
                .height = monitor_pixels(entry->h, entry->pixel_density),
                .refreshRate = entry->refresh_rate,
                .preferred = desktop && mode_equal(desktop, entry),
            };
        }
        info->capabilities |= kTKPMonitorCapabilityModes;
        if (count > 0) info->capabilities |= kTKPMonitorCapabilityWindowPreference;
    }
    SDL_free(modes);
    return true;
}

static bool monitor_equal(const sdl_monitor *previous, const sdl_monitor *updated) {
    const TKPMonitorInfo *a = &previous->info, *b = &updated->info;
    if (a->identifier != b->identifier || a->fields != b->fields || a->capabilities != b->capabilities ||
        a->primary != b->primary || a->pixelWidth != b->pixelWidth || a->pixelHeight != b->pixelHeight ||
        a->scale != b->scale || a->refreshRate != b->refreshRate || a->rotation != b->rotation ||
        memcmp(&a->bounds, &b->bounds, sizeof a->bounds) || memcmp(&a->workArea, &b->workArea, sizeof a->workArea) ||
        strcmp(a->name ? a->name : "", b->name ? b->name : "") || a->modeCount != b->modeCount) return false;
    for (size_t i = 0; i < a->modeCount; ++i) {
        if (!mode_equal(&previous->native_modes[i], &updated->native_modes[i]) ||
            a->modes[i].preferred != b->modes[i].preferred ||
            (a->currentMode == a->modes[i].identifier) != (b->currentMode == i + 1)) return false;
    }
    return true;
}

/* Reconcile only after SDL has pumped video changes. A removed ID cannot be
 * reused even if the new connection reports identical monitor metadata. */
static TKPStatus monitors_refresh(SDL_DisplayID removed, bool *changed) {
    int count = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&count);
    if (!ids || count < 0) { SDL_free(ids); return kTKPStatusUnavailable; }
    sdl_monitor *updated = count ? calloc((size_t)count, sizeof *updated) : NULL;
    if (count && !updated) { SDL_free(ids); return kTKPStatusNoMemory; }
    bool different = (size_t)count != sdl_monitor_count || !posix_topology_revision;
#ifdef TKP_XRANDR
    bool native_changed = false;
    if (randr_refresh_records(&native_changed)) different |= native_changed;
#endif
#ifdef TKP_WLR
    const char *driver = SDL_GetCurrentVideoDriver();
    if (driver && !strcmp(driver, "wayland")) (void)wlr_connect();
    bool wlr_changed = wlr_dirty;
    different |= wlr_changed;
    wlr_dirty = false;
#endif
#ifdef TKP_SERVICE_MONITORS
    bool service_changed = false;
    const char *service_driver = SDL_GetCurrentVideoDriver();
    if (service_driver && !strcmp(service_driver, "wayland")
#ifdef TKP_WLR
        && !wlr_ready
#endif
        ) (void)service_monitor_refresh(&service_changed);
    else if (service_native) { service_monitor_clear(); service_changed = true; }
    different |= service_changed;
#endif
    size_t actual = 0;
    for (int i = 0; i < count; ++i) {
        if (ids[i] == removed) continue;
        if (!monitor_read(&updated[actual], ids[i])) {
            SDL_free(ids);
            monitors_dispose(updated, (size_t)count);
            return kTKPStatusNoMemory;
        }
        if (actual >= sdl_monitor_count || !monitor_equal(&sdl_monitors[actual], &updated[actual])) different = true;
        ++actual;
    }
    SDL_free(ids);
    if (actual != sdl_monitor_count) different = true;
    if (!different) {
        monitors_dispose(updated, actual);
        *changed = false;
        return kTKPStatusSuccess;
    }
#ifdef TKP_XRANDR
    if (randr_display && !native_changed) randr_reissue_modes();
#endif
#ifdef TKP_WLR
    if (wlr_ready && !wlr_changed) {
        wlr_reissue_modes();
        if (!wlr_update_snapshot()) wlr_ready = false;
    }
#endif
#ifdef TKP_SERVICE_MONITORS
    if (service_native && !service_changed) service_monitor_reissue_modes();
#endif
    for (size_t i = 0; i < actual; ++i) {
        TKPMonitorInfo *info = &updated[i].info;
        size_t current = info->currentMode;
        info->currentMode = 0;
        for (size_t j = 0; j < info->modeCount; ++j) {
            TKPMonitorMode *mode = (TKPMonitorMode *)&info->modes[j];
            mode->identifier = ++next_identity;
#ifdef TKP_XRANDR
            randr_monitor *entry = randr_monitor_by_id(info->identifier);
            if (entry) {
                for (size_t k = 0; k < entry->info.modeCount; ++k) {
                    const TKPMonitorMode *native_mode = &entry->info.modes[k];
                    if (mode->width == native_mode->width && mode->height == native_mode->height &&
                        fabs(mode->refreshRate - native_mode->refreshRate) < 0.1) {
                        mode->identifier = native_mode->identifier;
                        break;
                    }
                }
            }
#endif
#ifdef TKP_WLR
            TKPMonitorInfo *head_info = wlr_info(info->identifier);
            if (head_info) {
                for (size_t k = 0; k < head_info->modeCount; ++k) {
                    const TKPMonitorMode *native_mode = &head_info->modes[k];
                    if (mode->width == native_mode->width && mode->height == native_mode->height &&
                        fabs(mode->refreshRate - native_mode->refreshRate) < 0.1) {
                        mode->identifier = native_mode->identifier;
                        break;
                    }
                }
            }
#endif
#ifdef TKP_SERVICE_MONITORS
            TKPMonitorInfo *service = service_monitor_info(info->identifier);
            if (service) {
                for (size_t k = 0; k < service->modeCount; ++k) {
                    const TKPMonitorMode *native_mode = &service->modes[k];
                    if (mode->width == native_mode->width && mode->height == native_mode->height &&
                        fabs(mode->refreshRate - native_mode->refreshRate) < 0.1) {
                        mode->identifier = native_mode->identifier;
                        break;
                    }
                }
            }
#endif
            if (current == j + 1) info->currentMode = mode->identifier;
        }
    }
    monitors_dispose(sdl_monitors, sdl_monitor_count);
    sdl_monitors = updated;
    sdl_monitor_count = actual;
    posix_monitor = monitor_from_native(SDL_GetPrimaryDisplay());
    if (!posix_monitor && actual) posix_monitor = updated[0].info.identifier;
    posix_topology_revision = ++next_identity;
    *changed = true;
    return kTKPStatusSuccess;
}

static void monitors_shutdown(void) {
    monitors_dispose(sdl_monitors, sdl_monitor_count);
    sdl_monitors = NULL;
    sdl_monitor_count = 0;
    posix_topology_revision = 0;
}

static void monitor_destroy_snapshot(const TKPMonitorSnapshot *snapshot) {
    if (!snapshot) return;
    for (size_t i = 0; i < snapshot->count; ++i) {
        free((void *)snapshot->monitors[i].name);
        free((void *)snapshot->monitors[i].modes);
    }
    free((void *)snapshot->monitors);
    free((void *)snapshot);
}
static TKPStatus monitor_copy_snapshot(const TKPMonitorSnapshot **out) {
    if (!out) return kTKPStatusInvalid;
    if (!started) return kTKPStatusUnavailable;
    TKPMonitorSnapshot *snapshot = calloc(1, sizeof *snapshot);
    if (!snapshot) return kTKPStatusNoMemory;
    size_t count = sdl_monitor_count;
#ifdef TKP_XRANDR
    if (randr_display) count = randr_monitor_count;
#endif
#ifdef TKP_WLR
    if (wlr_ready) count = wlr_snapshot_count;
#endif
#ifdef TKP_SERVICE_MONITORS
    if (service_native) count = service_monitor_count;
#endif
    TKPMonitorInfo *entries = calloc(count, sizeof *entries);
    if (count && !entries) { free(snapshot); return kTKPStatusNoMemory; }
    snapshot->size = sizeof *snapshot;
    snapshot->revision = posix_topology_revision;
    snapshot->monitors = entries;
    snapshot->count = count;
    for (size_t i = 0; i < count; ++i) {
        const TKPMonitorInfo *source = i < sdl_monitor_count ? &sdl_monitors[i].info : NULL;
#ifdef TKP_XRANDR
        if (randr_display) source = &randr_monitors[i].info;
#endif
#ifdef TKP_WLR
        if (wlr_ready) source = &wlr_snapshot_entries[i];
#endif
#ifdef TKP_SERVICE_MONITORS
        if (service_native) source = &service_monitors[i];
#endif
        entries[i] = *source;
#if defined(TKP_XRANDR) || defined(TKP_WLR) || defined(TKP_SERVICE_MONITORS)
        if (source != (i < sdl_monitor_count ? &sdl_monitors[i].info : NULL)) {
            sdl_monitor *match = monitor_find(source->identifier);
            if (match) {
                if (!(entries[i].fields & kTKPMonitorFieldScale)) entries[i].scale = match->info.scale;
                if (!(entries[i].fields & kTKPMonitorFieldWorkArea)) entries[i].workArea = match->info.workArea;
                entries[i].fields |= match->info.fields & (kTKPMonitorFieldWorkArea | kTKPMonitorFieldScale);
                entries[i].capabilities |= match->info.capabilities & kTKPMonitorCapabilityWindowPreference;
            }
        }
#endif
        entries[i].name = source->name ? copy_string(source->name) : NULL;
        entries[i].modes = NULL;
        if (source->modeCount) {
            TKPMonitorMode *modes = malloc(source->modeCount * sizeof *modes);
            if (modes) memcpy(modes, source->modes, source->modeCount * sizeof *modes);
            entries[i].modes = modes;
        }
        if ((source->name && !entries[i].name) || (source->modeCount && !entries[i].modes)) {
            monitor_destroy_snapshot(snapshot);
            return kTKPStatusNoMemory;
        }
        snapshot->capabilities |= entries[i].capabilities;
    }
    *out = snapshot;
    return kTKPStatusSuccess;
}

static bool monitor_mode_known(TKPMonitorID monitor, TKPMonitorModeID mode) {
#ifdef TKP_XRANDR
    if (randr_display) return randr_mode_id(monitor, mode, NULL);
#endif
#ifdef TKP_WLR
    if (wlr_ready) return wlr_find_mode(wlr_find_head(monitor), mode) != NULL;
#endif
#ifdef TKP_SERVICE_MONITORS
    if (service_native) return service_monitor_mode(monitor, mode) != 0;
#endif
    sdl_monitor *entry = monitor_find(monitor);
    if (!entry) return false;
    for (size_t i = 0; i < entry->info.modeCount; ++i)
        if (entry->info.modes[i].identifier == mode) return true;
    return false;
}
