/* Native monitor snapshots include connected but disabled connectors. SDL
 * still owns windows and its independent fullscreen mode preferences. */
typedef struct randr_monitor {
    RROutput output;
    RRCrtc crtc;
    TKPMonitorInfo info;
    RRMode *modes;
} randr_monitor;

static randr_monitor *randr_monitors;
static size_t randr_monitor_count;
static Time randr_serial, randr_timestamp;
static bool randr_authority;
static randr_plan *randr_rollback_plan, *randr_applied_plan;
static TKPTimerRef randr_timer;
static uint64_t randr_transaction;

static randr_monitor *randr_monitor_by_id(TKPMonitorID id) {
    for (size_t i = 0; i < randr_monitor_count; ++i)
        if (randr_monitors[i].info.identifier == id)
            return &randr_monitors[i];
    return NULL;
}

static randr_monitor *randr_monitor_by_output(RROutput output) {
    for (size_t i = 0; i < randr_monitor_count; ++i)
        if (randr_monitors[i].output == output)
            return &randr_monitors[i];
    return NULL;
}

static void randr_monitors_dispose(randr_monitor *entries, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        free((void *)entries[i].info.name);
        free((void *)entries[i].info.modes);
        free(entries[i].modes);
    }
    free(entries);
}

/* Nontrivial RandR transforms and panning are owned by the existing desktop
 * until the PAL can preserve their full state in a transaction. */
static bool randr_xwayland(void) {
    int opcode, event, error;
    return XQueryExtension(randr_display, "XWAYLAND", &opcode, &event, &error);
}

static bool randr_can_configure(const randr_state *state) {
    // Xwayland's RandR outputs describe the compositor's exposed desktop,
    // while monitor changes belong to the Wayland compositor itself.
    if (randr_xwayland())
        return false;
    for (int i = 0; i < state->resources->noutput; ++i) {
        const XRROutputInfo *output = state->outputs[i];
        if (output->nameLen >= 8 && !strncmp(output->name, "XWAYLAND", 8))
            return false;
    }
    for (int i = 0; i < state->resources->ncrtc; ++i) {
        if (!state->crtcs[i]->mode)
            continue;
        XRRCrtcTransformAttributes *attributes = NULL;
        if (XRRGetCrtcTransform(randr_display, state->resources->crtcs[i], &attributes) && attributes) {
            bool identity = true;
            for (int row = 0; row < 3; ++row)
                for (int column = 0; column < 3; ++column)
                    if (attributes->currentTransform.matrix[row][column] != (row == column ? 65536 : 0))
                        identity = false;
            XFree(attributes);
            if (!identity)
                return false;
        }
        XRRPanning *panning = XRRGetPanning(randr_display, state->resources, state->resources->crtcs[i]);
        if (panning) {
            bool active = panning->width || panning->height;
            XRRFreePanning(panning);
            if (active)
                return false;
        }
    }
    return true;
}

static bool randr_monitor_read(randr_monitor *record, const randr_state *state, int index, bool authority) {
    XRROutputInfo *output = state->outputs[index];
    record->output = state->resources->outputs[index];
    record->crtc = output->crtc;
    randr_monitor *previous = randr_monitor_by_output(record->output);
    TKPMonitorInfo *info = &record->info;
    info->size = sizeof *info;
    info->identifier = previous && previous->info.identifier ? previous->info.identifier : ++next_identity;
    info->name = strndup(output->name, (size_t)output->nameLen);
    if (!info->name)
        return false;
    info->fields = kTKPMonitorFieldEnabled | kTKPMonitorFieldPrimary | kTKPMonitorFieldMirror;
    info->primary = state->primary == record->output;
    info->modeCount = (size_t)output->nmode;
    XRRCrtcInfo *crtc = randr_crtc(state, output->crtc);
    info->enabled = crtc && crtc->mode;
    if (info->enabled) {
        info->fields |= kTKPMonitorFieldBounds | kTKPMonitorFieldRotation | kTKPMonitorFieldPixels;
        info->bounds = (TKPRect){{crtc->x, crtc->y}, {crtc->width, crtc->height}};
        const XRRModeInfo *current = randr_mode(state, crtc->mode);
        if (current) {
            info->pixelWidth = current->width;
            info->pixelHeight = current->height;
            info->refreshRate = randr_refresh(current);
            if (info->refreshRate > 0)
                info->fields |= kTKPMonitorFieldRefresh;
        }
        info->rotation = randr_rotation_value(crtc->rotation);
        info->capabilities |= kTKPMonitorCapabilityPresentation | kTKPMonitorCapabilityInteractive;
    }
    if (info->modeCount) {
        info->modes = calloc(info->modeCount, sizeof *info->modes);
        record->modes = calloc(info->modeCount, sizeof *record->modes);
        if (!info->modes || !record->modes)
            return false;
        for (size_t i = 0; i < info->modeCount; ++i) {
            const XRRModeInfo *mode = randr_mode(state, output->modes[i]);
            if (!mode)
                return false;
            record->modes[i] = mode->id;
            ((TKPMonitorMode *)info->modes)[i] = (TKPMonitorMode){.size = sizeof(TKPMonitorMode),
                                                                  .width = mode->width,
                                                                  .height = mode->height,
                                                                  .refreshRate = randr_refresh(mode),
                                                                  .preferred = i < (size_t)output->npreferred};
            if (crtc && mode->id == crtc->mode)
                info->currentMode = i + 1;
        }
        info->capabilities |= kTKPMonitorCapabilityModes;
        if (authority && output->ncrtc) {
            info->capabilities |= kTKPMonitorCapabilityConfigureMode | kTKPMonitorCapabilityConfigurePosition |
                                  kTKPMonitorCapabilityConfigureEnabled | kTKPMonitorCapabilityConfigurePrimary |
                                  kTKPMonitorCapabilityTemporary;
            for (int i = 0; i < output->ncrtc; ++i) {
                XRRCrtcInfo *possible = randr_crtc(state, output->crtcs[i]);
                if (possible && possible->rotations != RR_Rotate_0)
                    info->capabilities |= kTKPMonitorCapabilityConfigureRotation;
            }
            for (int i = 0; i < state->resources->noutput; ++i) {
                XRROutputInfo *peer = state->outputs[i];
                if (peer == output || peer->connection != RR_Connected || !peer->ncrtc)
                    continue;
                for (int j = 0; j < peer->nmode; ++j)
                    if (randr_mirror_mode(state, output, peer->modes[j])) {
                        info->capabilities |= kTKPMonitorCapabilityConfigureMirror;
                        break;
                    }
            }
        }
    }
    return true;
}

static bool randr_monitor_equal(const randr_monitor *old, const randr_monitor *entry) {
    const TKPMonitorInfo *a = &old->info, *b = &entry->info;
    if (old->output != entry->output || old->crtc != entry->crtc || a->identifier != b->identifier ||
        strcmp(a->name, b->name) || a->fields != b->fields || a->capabilities != b->capabilities ||
        a->primary != b->primary || a->enabled != b->enabled || a->rotation != b->rotation ||
        a->mirrorSource != b->mirrorSource || a->pixelWidth != b->pixelWidth || a->pixelHeight != b->pixelHeight ||
        memcmp(&a->bounds, &b->bounds, sizeof a->bounds) || a->modeCount != b->modeCount)
        return false;
    for (size_t i = 0; i < a->modeCount; ++i)
        if (old->modes[i] != entry->modes[i] || a->modes[i].width != b->modes[i].width ||
            a->modes[i].height != b->modes[i].height || a->modes[i].refreshRate != b->modes[i].refreshRate ||
            a->modes[i].preferred != b->modes[i].preferred ||
            (a->currentMode == a->modes[i].identifier) != (b->currentMode == i + 1))
            return false;
    return true;
}

static void randr_reissue_modes(void) {
    for (size_t i = 0; i < randr_monitor_count; ++i) {
        TKPMonitorInfo *info = &randr_monitors[i].info;
        for (size_t j = 0; j < info->modeCount; ++j) {
            TKPMonitorMode *mode = (TKPMonitorMode *)&info->modes[j];
            bool current = info->currentMode == mode->identifier;
            mode->identifier = ++next_identity;
            if (current)
                info->currentMode = mode->identifier;
        }
    }
}

static bool randr_refresh_records(bool *changed) {
    if (!randr_open())
        return false;
    randr_state *state = randr_read();
    if (!state)
        return false;
    randr_error = 0;
    randr_previous_error = XSetErrorHandler(randr_error_handler);
    bool authority = randr_can_configure(state);
    XSync(randr_display, False);
    XSetErrorHandler(randr_previous_error);
    if (randr_error)
        authority = false;
    randr_monitor *entries = calloc((size_t)state->resources->noutput, sizeof *entries);
    if (state->resources->noutput && !entries) {
        randr_state_destroy(state);
        return false;
    }
    size_t count = 0;
    bool valid = true;
    for (int i = 0; i < state->resources->noutput; ++i) {
        if (state->outputs[i]->connection != RR_Connected && !state->outputs[i]->crtc)
            continue;
        if (!randr_monitor_read(&entries[count++], state, i, authority)) {
            valid = false;
            break;
        }
    }
    if (!valid) {
        randr_monitors_dispose(entries, count);
        randr_state_destroy(state);
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!entries[i].info.enabled)
            continue;
        size_t source = i;
        for (size_t j = 0; j < count; ++j)
            if (entries[j].info.enabled && entries[j].output < entries[source].output &&
                !memcmp(&entries[i].info.bounds, &entries[j].info.bounds, sizeof(TKPRect)))
                source = j;
        if (source != i)
            entries[i].info.mirrorSource = entries[source].info.identifier;
    }
    bool different = count != randr_monitor_count || randr_serial != state->resources->configTimestamp ||
                     randr_timestamp != state->resources->timestamp || randr_authority != authority;
    for (size_t i = 0; !different && i < count; ++i) {
        randr_monitor *old = randr_monitor_by_output(entries[i].output);
        if (!old || !randr_monitor_equal(old, &entries[i]))
            different = true;
    }
    randr_serial = state->resources->configTimestamp;
    randr_timestamp = state->resources->timestamp;
    randr_authority = authority;
    randr_state_destroy(state);
    if (different) {
        randr_monitors_dispose(randr_monitors, randr_monitor_count);
        randr_monitors = entries;
        randr_monitor_count = count;
        for (size_t i = 0; i < count; ++i) {
            TKPMonitorInfo *info = &entries[i].info;
            size_t current = info->currentMode;
            info->currentMode = 0;
            for (size_t j = 0; j < info->modeCount; ++j) {
                TKPMonitorMode *mode = (TKPMonitorMode *)&info->modes[j];
                mode->identifier = ++next_identity;
                if (current == j + 1)
                    info->currentMode = mode->identifier;
            }
        }
        *changed = true;
    } else
        randr_monitors_dispose(entries, count);
    return true;
}

/* SDL 3.2 exposes no public RandR connector ID. Match a connector by name
 * first, then by unique active CRTC bounds. Ambiguous mirrored outputs resolve
 * to the CRTC's source connector for legacy window/display placement. */
static randr_monitor *randr_sdl_monitor(SDL_DisplayID display) {
    SDL_Rect bounds;
    if (!SDL_GetDisplayBounds(display, &bounds))
        return NULL;
    const char *name = SDL_GetDisplayName(display);
    randr_monitor *match = NULL;
    size_t matches = 0;
    for (size_t i = 0; i < randr_monitor_count; ++i) {
        randr_monitor *entry = &randr_monitors[i];
        if (!entry->info.enabled || !(entry->info.fields & kTKPMonitorFieldBounds))
            continue;
        TKPRect frame = entry->info.bounds;
        if (frame.origin.x != bounds.x || frame.origin.y != bounds.y || frame.size.width != bounds.w ||
            frame.size.height != bounds.h)
            continue;
        if (name && !strcmp(name, entry->info.name))
            return entry;
        if (!entry->info.mirrorSource) {
            ++matches;
            match = entry;
        }
    }
    return matches == 1 ? match : NULL;
}

static bool randr_mode_id(TKPMonitorID monitor, TKPMonitorModeID mode, RRMode *out) {
    randr_monitor *entry = randr_monitor_by_id(monitor);
    if (!entry)
        return false;
    for (size_t i = 0; i < entry->info.modeCount; ++i) {
        if (entry->info.modes[i].identifier == mode) {
            if (out)
                *out = entry->modes[i];
            return true;
        }
    }
    return false;
}

static void randr_clear_transaction(bool cancel_timer) {
    if (cancel_timer && randr_timer)
        posix_timer_cancel(randr_timer);
    randr_timer = NULL;
    randr_plan_destroy(randr_rollback_plan);
    randr_plan_destroy(randr_applied_plan);
    randr_rollback_plan = randr_applied_plan = NULL;
    randr_transaction = 0;
}

static TKPMonitorResult randr_restore_locked(const randr_plan *saved, const randr_plan *applied) {
    randr_state *state = randr_read();
    if (!state)
        return kTKPMonitorResultUnavailable;
    randr_plan *current = randr_plan_current(state);
    TKPMonitorResult result = kTKPMonitorResultStale;
    if (current && randr_can_configure(state) && (!applied || randr_plan_equal(current, applied))) {
        result = randr_apply(state, saved);
        if (result == kTKPMonitorResultSuccess) {
            randr_state *actual = randr_read();
            randr_plan *verified = actual ? randr_plan_current(actual) : NULL;
            if (!randr_plan_equal(verified, saved))
                result = kTKPMonitorResultFailed;
            randr_plan_destroy(verified);
            randr_state_destroy(actual);
        }
    }
    randr_plan_destroy(current);
    randr_state_destroy(state);
    return result;
}

static void randr_begin(void) {
    XSync(randr_display, False);
    randr_error = 0;
    randr_previous_error = XSetErrorHandler(randr_error_handler);
    XGrabServer(randr_display);
}

static void randr_end(void) {
    XUngrabServer(randr_display);
    XSync(randr_display, False);
    XSetErrorHandler(randr_previous_error);
}

/* Declared in the SDL layer. It refreshes the monitor snapshot and reconciles
 * scene placement after the server has been released. */
static void randr_publish(void);

static void randr_timeout(void *context) {
    (void)context;
    randr_timer = NULL;
    if (!randr_rollback_plan || !randr_display)
        return;
    randr_begin();
    (void)randr_restore_locked(randr_rollback_plan, randr_applied_plan);
    randr_end();
    randr_clear_transaction(false);
    randr_publish();
}

static TKPMonitorResult randr_configure(const TKPMonitorRequest *request, uint64_t *transaction) {
    if (!randr_display)
        return kTKPMonitorResultUnsupported;
    if (!randr_authority && request->operation != kTKPMonitorOperationRollback &&
        request->operation != kTKPMonitorOperationConfirm)
        return kTKPMonitorResultUnsupported;
    if (request->operation == kTKPMonitorOperationPersistent ||
        (request->operation == kTKPMonitorOperationConfirm && request->persist))
        return kTKPMonitorResultUnsupported;
    if (request->operation == kTKPMonitorOperationConfirm || request->operation == kTKPMonitorOperationRollback) {
        if (request->transaction != randr_transaction || !randr_transaction)
            return kTKPMonitorResultStale;
        randr_begin();
        TKPMonitorResult result;
        if (request->operation == kTKPMonitorOperationRollback) {
            result = randr_restore_locked(randr_rollback_plan, randr_applied_plan);
        } else {
            randr_state *state = randr_read();
            randr_plan *actual = state ? randr_plan_current(state) : NULL;
            result = state && randr_can_configure(state) && randr_plan_equal(actual, randr_applied_plan)
                         ? kTKPMonitorResultSuccess : kTKPMonitorResultStale;
            randr_plan_destroy(actual);
            randr_state_destroy(state);
        }
        randr_end();
        if (result == kTKPMonitorResultSuccess || result == kTKPMonitorResultStale)
            randr_clear_transaction(true);
        randr_publish();
        return result;
    }
    if (randr_transaction && request->operation != kTKPMonitorOperationValidate)
        return kTKPMonitorResultUnavailable;
    randr_begin();
    randr_state *state = randr_read();
    randr_plan *original = state ? randr_plan_current(state) : NULL;
    randr_plan *desired = state ? randr_plan_current(state) : NULL;
    TKPMonitorResult result = kTKPMonitorResultFailed;
    if (!state || !original || !desired)
        goto finish;
    if (!randr_can_configure(state)) {
        result = kTKPMonitorResultStale;
        goto finish;
    }
    if (randr_serial != state->resources->configTimestamp || randr_timestamp != state->resources->timestamp) {
        result = kTKPMonitorResultStale;
        goto finish;
    }
    bool primary_set = false;
    for (size_t i = 0; i < request->configurationCount; ++i) {
        const TKPMonitorConfiguration *change = &request->configurations[i];
        randr_monitor *monitor = randr_monitor_by_id(change->monitor);
        randr_output_config *item = monitor ? randr_plan_output(desired, monitor->output) : NULL;
        if (!item) {
            result = kTKPMonitorResultStale;
            goto finish;
        }
        if (change->changes & ~monitor->info.capabilities) {
            result = kTKPMonitorResultUnsupported;
            goto finish;
        }
        if (change->changes & kTKPMonitorCapabilityConfigureMode) {
            if (!randr_mode_id(change->monitor, change->mode, &item->mode)) {
                result = kTKPMonitorResultStale;
                goto finish;
            }
        }
        if (change->changes & kTKPMonitorCapabilityConfigurePosition) {
            if (change->position.x < 0 || change->position.y < 0 || change->position.x > INT_MAX ||
                change->position.y > INT_MAX || change->position.x != floor(change->position.x) ||
                change->position.y != floor(change->position.y)) {
                result = kTKPMonitorResultInvalid;
                goto finish;
            }
            item->x = (int)change->position.x;
            item->y = (int)change->position.y;
        }
        if (change->changes & kTKPMonitorCapabilityConfigureRotation)
            item->rotation = randr_rotation(change->rotation);
        if (change->changes & kTKPMonitorCapabilityConfigureEnabled)
            item->enabled = change->enabled;
        if (change->changes & kTKPMonitorCapabilityConfigureMirror) {
            randr_monitor *source = randr_monitor_by_id(change->mirrorSource);
            if (change->mirrorSource && !source) {
                result = kTKPMonitorResultStale;
                goto finish;
            }
            item->mirror = source ? source->output : 0;
        }
        if (change->changes & kTKPMonitorCapabilityConfigurePrimary) {
            if (change->primary) {
                if (primary_set) {
                    result = kTKPMonitorResultInvalid;
                    goto finish;
                }
                desired->primary = item->output;
                primary_set = true;
            } else if (desired->primary == item->output)
                desired->primary = 0;
        }
    }
    randr_output_config *primary = randr_plan_output(desired, desired->primary);
    if (primary && !primary->enabled && !primary_set)
        desired->primary = 0;
    result = randr_validate(state, desired);
    if (result != kTKPMonitorResultSuccess || request->operation == kTKPMonitorOperationValidate)
        goto finish;
    result = randr_apply(state, desired);
    if (result == kTKPMonitorResultSuccess) {
        randr_state *actual_state = randr_read();
        randr_plan *actual = actual_state ? randr_plan_current(actual_state) : NULL;
        if (!randr_plan_equal(actual, desired))
            result = kTKPMonitorResultFailed;
        randr_plan_destroy(actual);
        randr_state_destroy(actual_state);
    }
    if (result != kTKPMonitorResultSuccess) {
        (void)randr_restore_locked(original, NULL);
        goto finish;
    }
    randr_rollback_plan = original;
    original = NULL;
    randr_applied_plan = desired;
    desired = NULL;
    randr_transaction = ++next_identity;
    if (posix_timer_create(request->confirmationDuration > 0 ? request->confirmationDuration : 15, false, randr_timeout,
                           NULL, &randr_timer) != kTKPStatusSuccess) {
        result = randr_restore_locked(randr_rollback_plan, randr_applied_plan) == kTKPMonitorResultSuccess
                     ? kTKPMonitorResultUnavailable
                     : kTKPMonitorResultFailed;
        randr_clear_transaction(false);
    } else
        *transaction = randr_transaction;
finish:
    randr_end();
    randr_plan_destroy(original);
    randr_plan_destroy(desired);
    randr_state_destroy(state);
    randr_publish();
    return result;
}

static void randr_shutdown(void) {
    if (randr_display && randr_rollback_plan) {
        randr_begin();
        (void)randr_restore_locked(randr_rollback_plan, randr_applied_plan);
        randr_end();
    }
    randr_clear_transaction(true);
    randr_monitors_dispose(randr_monitors, randr_monitor_count);
    randr_monitors = NULL;
    randr_monitor_count = 0;
    randr_serial = randr_timestamp = 0;
    randr_authority = false;
    randr_close();
}
