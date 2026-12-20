/* An authorized desktop service owns native output identities and its
 * configuration serial. Map both to PAL handles shared with SDL windows. */
static TKPBackendMonitorProvider service_monitor_providers[4];
static size_t service_monitor_provider_count;
static const TKPBackendMonitorProvider *service_monitor_provider;

static void service_monitor_register(const TKPBackendMonitorProvider *provider) {
    if (!provider || !provider->read || !provider->destroy) return;
    for (size_t i = 0; i < service_monitor_provider_count; ++i)
        if (service_monitor_providers[i].read == provider->read) return;
    if (service_monitor_provider_count < sizeof service_monitor_providers / sizeof *service_monitor_providers)
        service_monitor_providers[service_monitor_provider_count++] = *provider;
}
static const TKPMonitorSnapshot *service_native;
static TKPMonitorInfo *service_monitors;
static size_t service_monitor_count;
static double service_monitor_due;
static void service_monitor_publish(void);

static void service_monitor_dispose(TKPMonitorInfo *entries, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        free((void *)entries[i].name);
        free((void *)entries[i].modes);
    }
    free(entries);
}
static void service_monitor_clear(void) {
    if (service_native && service_monitor_provider)
        service_monitor_provider->destroy(service_native);
    service_native = NULL;
    service_monitor_dispose(service_monitors, service_monitor_count);
    service_monitors = NULL;
    service_monitor_count = 0;
}
static size_t service_monitor_index(TKPMonitorID id) {
    for (size_t i = 0; i < service_monitor_count; ++i)
        if (service_monitors[i].identifier == id)
            return i;
    return SIZE_MAX;
}
static size_t service_native_index(TKPMonitorID id) {
    if (service_native)
        for (size_t i = 0; i < service_native->count; ++i)
            if (service_native->monitors[i].identifier == id)
                return i;
    return SIZE_MAX;
}
static TKPMonitorInfo *service_monitor_info(TKPMonitorID id) {
    size_t i = service_monitor_index(id);
    return i < service_monitor_count ? &service_monitors[i] : NULL;
}
static void service_monitor_reissue_modes(void) {
    for (size_t i = 0; i < service_monitor_count; ++i) {
        TKPMonitorInfo *monitor = &service_monitors[i];
        for (size_t j = 0; j < monitor->modeCount; ++j) {
            TKPMonitorMode *mode = (TKPMonitorMode *)&monitor->modes[j];
            bool current = monitor->currentMode == mode->identifier;
            mode->identifier = ++next_identity;
            if (current)
                monitor->currentMode = mode->identifier;
        }
    }
}
static bool service_monitor_driver_available(void) {
    const char *driver = SDL_GetCurrentVideoDriver();
    if (!driver) return false;
    if (!strcmp(driver, "wayland")) return true;
#ifdef TKP_XRANDR
    // GNOME's X11 session owns the real RandR outputs and exposes the
    // same persistent DisplayConfig API. Keep Xwayland guest outputs read-only.
    const char *session = getenv("XDG_SESSION_TYPE");
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    return !strcmp(driver, "x11") && session && !strcmp(session, "x11") &&
           desktop && strstr(desktop, "GNOME") && randr_display && !randr_xwayland() && !randr_transaction;
#else
    return false;
#endif
}

static bool service_monitor_matches_desktop(const TKPMonitorSnapshot *snapshot) {
    const char *driver = SDL_GetCurrentVideoDriver();
    if (driver && !strcmp(driver, "wayland")) return true;
#ifdef TKP_XRANDR
    if (!driver || strcmp(driver, "x11") || !randr_display || snapshot->count != randr_monitor_count)
        return false;
    for (size_t i = 0; i < snapshot->count; ++i) {
        const TKPMonitorInfo *entry = &snapshot->monitors[i];
        bool found = false;
        for (size_t j = 0; j < randr_monitor_count; ++j) {
            const TKPMonitorInfo *native = &randr_monitors[j].info;
            if (!entry->name || !native->name || strcmp(entry->name, native->name) ||
                !strncmp(native->name, "XWAYLAND", 8) || entry->enabled != native->enabled) continue;
            if (entry->enabled && (entry->bounds.origin.x != native->bounds.origin.x ||
                entry->bounds.origin.y != native->bounds.origin.y || entry->bounds.size.width != native->bounds.size.width ||
                entry->bounds.size.height != native->bounds.size.height)) continue;
            found = true;
            break;
        }
        if (!found) return false;
    }
    return snapshot->count > 0;
#else
    (void)snapshot;
    return false;
#endif
}

static bool service_monitor_refresh(bool *changed) {
    if (!service_monitor_provider_count) return false;
    service_monitor_due = now_seconds() + (service_native ? 0.5 : 2);
    const TKPMonitorSnapshot *native = NULL;
    const TKPBackendMonitorProvider *failed = NULL;
    if (service_monitor_provider &&
        (service_monitor_provider->read(&native) != kTKPStatusSuccess || !native || !service_monitor_matches_desktop(native))) {
        if (native) service_monitor_provider->destroy(native);
        failed = service_monitor_provider;
        if (service_native) {
            service_monitor_clear();
            *changed = true;
        }
        service_monitor_provider = NULL;
        native = NULL;
    }
    if (!service_monitor_provider) {
        for (size_t i = 0; i < service_monitor_provider_count; ++i) {
            const TKPBackendMonitorProvider *candidate = &service_monitor_providers[i];
            if (candidate == failed) continue;
            if (candidate->read(&native) == kTKPStatusSuccess && native && service_monitor_matches_desktop(native)) {
                service_monitor_provider = candidate;
                break;
            }
            if (native) candidate->destroy(native);
            native = NULL;
        }
    }
    if (!service_monitor_provider || !native) return false;
    if (service_native && service_native->revision == native->revision) {
        service_monitor_provider->destroy(native);
        return true;
    }
    TKPMonitorInfo *entries = calloc(native->count, sizeof *entries);
    if (native->count && !entries) {
        service_monitor_provider->destroy(native);
        return false;
    }
    for (size_t i = 0; i < native->count; ++i) {
        const TKPMonitorInfo *source = &native->monitors[i];
        TKPMonitorInfo *entry = &entries[i];
        size_t previous = service_native_index(source->identifier);
        *entry = *source;
        entry->identifier = previous < service_monitor_count ? service_monitors[previous].identifier : ++next_identity;
#ifdef TKP_XRANDR
        if (randr_display && source->name) {
            for (size_t j = 0; j < randr_monitor_count; ++j)
                if (!strcmp(source->name, randr_monitors[j].info.name)) {
                    entry->identifier = randr_monitors[j].info.identifier;
                    break;
                }
        }
#endif
        entry->name = source->name ? strdup(source->name) : NULL;
        entry->modes = NULL;
        entry->currentMode = 0;
        if (source->modeCount) {
            TKPMonitorMode *modes = calloc(source->modeCount, sizeof *modes);
            if (modes) {
                for (size_t j = 0; j < source->modeCount; ++j) {
                    modes[j] = source->modes[j];
                    modes[j].identifier = ++next_identity;
                    if (source->currentMode == source->modes[j].identifier)
                        entry->currentMode = modes[j].identifier;
                }
            }
            entry->modes = modes;
        }
        if ((source->name && !entry->name) || (source->modeCount && !entry->modes)) {
            service_monitor_dispose(entries, native->count);
            service_monitor_provider->destroy(native);
            return false;
        }
    }
    for (size_t i = 0; i < native->count; ++i) {
        TKPMonitorID mirror = entries[i].mirrorSource;
        entries[i].mirrorSource = 0;
        if (!mirror)
            continue;
        for (size_t j = 0; j < native->count; ++j)
            if (native->monitors[j].identifier == mirror)
                entries[i].mirrorSource = entries[j].identifier;
    }
    service_monitor_clear();
    service_native = native;
    service_monitors = entries;
    service_monitor_count = native->count;
    *changed = true;
    return true;
}
static TKPMonitorInfo *service_monitor_sdl(SDL_DisplayID display) {
    if (!service_native)
        return NULL;
    SDL_Rect bounds;
    if (!SDL_GetDisplayBounds(display, &bounds))
        return NULL;
    const char *name = SDL_GetDisplayName(display);
    TKPMonitorInfo *match = NULL;
    size_t matches = 0;
    for (size_t i = 0; i < service_monitor_count; ++i) {
        TKPMonitorInfo *info = &service_monitors[i];
        if (!info->enabled || !(info->fields & kTKPMonitorFieldBounds))
            continue;
        if (name && info->name && !strcmp(name, info->name))
            return info;
        TKPRect frame = info->bounds;
        if (!info->mirrorSource && bounds.x == frame.origin.x && bounds.y == frame.origin.y &&
            bounds.w == frame.size.width && bounds.h == frame.size.height) {
            match = info;
            ++matches;
        }
    }
    return matches == 1 ? match : NULL;
}
static TKPMonitorModeID service_monitor_mode(TKPMonitorID monitor, TKPMonitorModeID mode) {
    size_t i = service_monitor_index(monitor);
    if (i >= service_monitor_count)
        return 0;
    for (size_t j = 0; j < service_monitors[i].modeCount; ++j)
        if (service_monitors[i].modes[j].identifier == mode)
            return service_native->monitors[i].modes[j].identifier;
    return 0;
}
static TKPMonitorResult service_monitor_configure(const TKPMonitorRequest *request, uint64_t *transaction) {
    if (!service_native || !service_monitor_provider->configure)
        return kTKPMonitorResultUnsupported;
    TKPMonitorRequest native_request = *request;
    native_request.revision = service_native->revision;
    TKPMonitorConfiguration *items = calloc(request->configurationCount, sizeof *items);
    if (request->configurationCount && !items)
        return kTKPMonitorResultFailed;
    native_request.configurations = items;
    TKPMonitorResult result = kTKPMonitorResultStale;
    for (size_t i = 0; i < request->configurationCount; ++i) {
        items[i] = request->configurations[i];
        size_t index = service_monitor_index(items[i].monitor);
        if (index >= service_monitor_count)
            goto finish;
        if (items[i].changes & kTKPMonitorCapabilityConfigureMode) {
            items[i].mode = service_monitor_mode(items[i].monitor, items[i].mode);
            if (!items[i].mode)
                goto finish;
        }
        if (items[i].changes & kTKPMonitorCapabilityConfigureMirror && items[i].mirrorSource) {
            size_t source = service_monitor_index(items[i].mirrorSource);
            if (source >= service_monitor_count)
                goto finish;
            items[i].mirrorSource = service_native->monitors[source].identifier;
        }
        items[i].monitor = service_native->monitors[index].identifier;
    }
    result = service_monitor_provider->configure(&native_request, transaction);
finish:
    free(items);
    service_monitor_publish();
    return result;
}
static void service_monitor_poll(void) {
    if (service_monitor_provider_count && now_seconds() >= service_monitor_due) {
        service_monitor_due = now_seconds() + 2;
        if (service_monitor_driver_available())
            service_monitor_publish();
    }
}
static void service_monitor_shutdown(void) {
    service_monitor_clear();
    service_monitor_provider = NULL;
    for (size_t i = 0; i < service_monitor_provider_count; ++i)
        if (service_monitor_providers[i].shutdown) service_monitor_providers[i].shutdown();
    service_monitor_due = 0;
}
