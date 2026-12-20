/* A dedicated RandR connection gives the PAL access to the native output,
 * mode and CRTC identities without relying on SDL's private structures. */
#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#include <limits.h>

typedef struct randr_state {
    XRRScreenResources *resources;
    XRROutputInfo **outputs;
    XRRCrtcInfo **crtcs;
    RROutput primary;
    int width, height, mm_width, mm_height;
    int min_width, min_height, max_width, max_height;
} randr_state;

typedef struct randr_output_config {
    RROutput output;
    RRMode mode;
    RRCrtc crtc;
    RROutput mirror;
    int x, y;
    Rotation rotation;
    bool enabled;
} randr_output_config;

typedef struct randr_plan {
    randr_output_config *outputs;
    size_t count;
    RROutput primary;
    int width, height, mm_width, mm_height;
} randr_plan;

static Display *randr_display;
static Window randr_root;
static int randr_event_base;
static int randr_error;
static XErrorHandler randr_previous_error;

static int randr_error_handler(Display *display, XErrorEvent *event) {
    if (display == randr_display) {
        randr_error = event->error_code;
        return 0;
    }
    return randr_previous_error ? randr_previous_error(display, event) : 0;
}

static bool randr_open(void) {
    if (randr_display)
        return true;
    const char *driver = SDL_GetCurrentVideoDriver();
    if (!driver || strcmp(driver, "x11"))
        return false;
    Display *connection = XOpenDisplay(NULL);
    if (!connection)
        return false;
    int major = 1, minor = 3, error_base;
    if (!XRRQueryExtension(connection, &randr_event_base, &error_base) ||
        !XRRQueryVersion(connection, &major, &minor) || major < 1 || (major == 1 && minor < 3) ||
        ScreenCount(connection) != 1) {
        XCloseDisplay(connection);
        return false;
    }
    randr_display = connection;
    randr_root = DefaultRootWindow(connection);
    XRRSelectInput(connection, randr_root,
                   RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask | RROutputChangeNotifyMask |
                       RROutputPropertyNotifyMask);
    return true;
}

static void randr_close(void) {
    if (randr_display)
        XCloseDisplay(randr_display);
    randr_display = NULL;
    randr_root = 0;
}

static void randr_state_destroy(randr_state *state) {
    if (!state)
        return;
    if (state->resources) {
        for (int i = 0; state->outputs && i < state->resources->noutput; ++i)
            if (state->outputs[i])
                XRRFreeOutputInfo(state->outputs[i]);
        for (int i = 0; state->crtcs && i < state->resources->ncrtc; ++i)
            if (state->crtcs[i])
                XRRFreeCrtcInfo(state->crtcs[i]);
        XRRFreeScreenResources(state->resources);
    }
    free(state->outputs);
    free(state->crtcs);
    free(state);
}

static randr_state *randr_read(void) {
    randr_state *state = calloc(1, sizeof *state);
    if (!state)
        return NULL;
    state->resources = XRRGetScreenResourcesCurrent(randr_display, randr_root);
    if (!state->resources)
        goto fail;
    XRRScreenResources *resources = state->resources;
    state->outputs = calloc((size_t)resources->noutput, sizeof *state->outputs);
    state->crtcs = calloc((size_t)resources->ncrtc, sizeof *state->crtcs);
    if ((resources->noutput && !state->outputs) || (resources->ncrtc && !state->crtcs))
        goto fail;
    for (int i = 0; i < resources->noutput; ++i) {
        state->outputs[i] = XRRGetOutputInfo(randr_display, resources, resources->outputs[i]);
        if (!state->outputs[i])
            goto fail;
    }
    for (int i = 0; i < resources->ncrtc; ++i) {
        state->crtcs[i] = XRRGetCrtcInfo(randr_display, resources, resources->crtcs[i]);
        if (!state->crtcs[i])
            goto fail;
    }
    state->primary = XRRGetOutputPrimary(randr_display, randr_root);
    Window root;
    int x, y;
    unsigned width, height, border, depth;
    if (!XGetGeometry(randr_display, randr_root, &root, &x, &y, &width, &height, &border, &depth) ||
        !XRRGetScreenSizeRange(randr_display, randr_root, &state->min_width, &state->min_height, &state->max_width,
                               &state->max_height))
        goto fail;
    state->width = (int)width;
    state->height = (int)height;
    state->mm_width = DisplayWidthMM(randr_display, DefaultScreen(randr_display));
    state->mm_height = DisplayHeightMM(randr_display, DefaultScreen(randr_display));
    return state;
fail:
    randr_state_destroy(state);
    return NULL;
}

static XRROutputInfo *randr_output(const randr_state *state, RROutput id) {
    for (int i = 0; i < state->resources->noutput; ++i)
        if (state->resources->outputs[i] == id)
            return state->outputs[i];
    return NULL;
}

static XRRCrtcInfo *randr_crtc(const randr_state *state, RRCrtc id) {
    for (int i = 0; i < state->resources->ncrtc; ++i)
        if (state->resources->crtcs[i] == id)
            return state->crtcs[i];
    return NULL;
}

static const XRRModeInfo *randr_mode(const randr_state *state, RRMode id) {
    for (int i = 0; i < state->resources->nmode; ++i)
        if (state->resources->modes[i].id == id)
            return &state->resources->modes[i];
    return NULL;
}

static bool randr_contains(const XID *ids, int count, XID id) {
    for (int i = 0; i < count; ++i)
        if (ids[i] == id)
            return true;
    return false;
}

static double randr_refresh(const XRRModeInfo *mode) {
    if (!mode || !mode->hTotal || !mode->vTotal)
        return 0;
    double rate = (double)mode->dotClock / ((double)mode->hTotal * mode->vTotal);
    if (mode->modeFlags & RR_DoubleScan)
        rate /= 2;
    if (mode->modeFlags & RR_Interlace)
        rate *= 2;
    return rate;
}

static Rotation randr_rotation(TKPMonitorRotation value) {
    static const Rotation rotations[] = {RR_Rotate_0, RR_Rotate_90, RR_Rotate_180, RR_Rotate_270};
    return rotations[value % 4] | (value >= 4 ? RR_Reflect_X : 0);
}

static TKPMonitorRotation randr_rotation_value(Rotation rotation) {
    unsigned angle = rotation & RR_Rotate_90 ? 1 : rotation & RR_Rotate_180 ? 2 : rotation & RR_Rotate_270 ? 3 : 0;
    if (rotation & RR_Reflect_Y)
        angle = (angle + 2) % 4;
    return (TKPMonitorRotation)(angle + (!!(rotation & RR_Reflect_X) != !!(rotation & RR_Reflect_Y) ? 4 : 0));
}

static void randr_plan_destroy(randr_plan *plan) {
    if (!plan)
        return;
    free(plan->outputs);
    free(plan);
}

static randr_plan *randr_plan_current(const randr_state *state) {
    randr_plan *plan = calloc(1, sizeof *plan);
    if (!plan)
        return NULL;
    plan->outputs = calloc((size_t)state->resources->noutput, sizeof *plan->outputs);
    if (state->resources->noutput && !plan->outputs) {
        randr_plan_destroy(plan);
        return NULL;
    }
    for (int i = 0; i < state->resources->noutput; ++i) {
        XRROutputInfo *info = state->outputs[i];
        if (info->connection != RR_Connected && !info->crtc)
            continue;
        randr_output_config *output = &plan->outputs[plan->count++];
        output->output = state->resources->outputs[i];
        output->crtc = info->crtc;
        XRRCrtcInfo *crtc = randr_crtc(state, info->crtc);
        if (crtc && crtc->mode) {
            output->enabled = true;
            output->mode = crtc->mode;
            output->rotation = crtc->rotation;
            output->x = crtc->x;
            output->y = crtc->y;
            if (crtc->noutput > 1 && crtc->outputs[0] != output->output)
                output->mirror = crtc->outputs[0];
        } else {
            output->mode = info->nmode ? info->modes[0] : 0;
            output->rotation = RR_Rotate_0;
        }
    }
    for (size_t i = 0; i < plan->count; ++i) {
        randr_output_config *item = &plan->outputs[i];
        XRRCrtcInfo *crtc = randr_crtc(state, item->crtc);
        if (!item->enabled || !crtc)
            continue;
        RROutput source = item->output;
        for (size_t j = 0; j < plan->count; ++j) {
            randr_output_config *peer = &plan->outputs[j];
            XRRCrtcInfo *other = randr_crtc(state, peer->crtc);
            if (!peer->enabled || !other || crtc->x != other->x || crtc->y != other->y || crtc->width != other->width ||
                crtc->height != other->height)
                continue;
            if (peer->output < source)
                source = peer->output;
        }
        item->mirror = source == item->output ? 0 : source;
    }
    plan->primary = state->primary;
    plan->width = state->width;
    plan->height = state->height;
    plan->mm_width = state->mm_width;
    plan->mm_height = state->mm_height;
    return plan;
}

static randr_output_config *randr_plan_output(randr_plan *plan, RROutput id) {
    if (!id)
        return NULL;
    for (size_t i = 0; i < plan->count; ++i)
        if (plan->outputs[i].output == id)
            return &plan->outputs[i];
    return NULL;
}

/* A mirrored X11 framebuffer region can be driven by one hardware-cloned
 * CRTC or separate CRTCs. Backtrack over possible native assignments and
 * retain existing CRTCs where practical. */
static bool randr_crtc_compatible(const randr_state *state, const randr_plan *plan, const randr_output_config *item,
                                  RRCrtc id) {
    XRRCrtcInfo *crtc = randr_crtc(state, id);
    XRROutputInfo *output = randr_output(state, item->output);
    if (!crtc || !output || (item->rotation & crtc->rotations) != item->rotation ||
        !randr_contains(output->crtcs, output->ncrtc, id) || !randr_contains(output->modes, output->nmode, item->mode))
        return false;
    RROutput source = item->mirror ? item->mirror : item->output;
    for (size_t i = 0; i < plan->count; ++i) {
        const randr_output_config *peer = &plan->outputs[i];
        if (peer == item || !peer->enabled || peer->crtc != id)
            continue;
        RROutput peer_source = peer->mirror ? peer->mirror : peer->output;
        XRROutputInfo *peer_output = randr_output(state, peer->output);
        if (source != peer_source || item->mode != peer->mode || item->rotation != peer->rotation ||
            item->x != peer->x || item->y != peer->y || !peer_output ||
            !randr_contains(output->clones, output->nclone, peer->output) ||
            !randr_contains(peer_output->clones, peer_output->nclone, item->output))
            return false;
    }
    return true;
}

static bool randr_assign_crtcs(const randr_state *state, randr_plan *plan, size_t index) {
    while (index < plan->count && !plan->outputs[index].enabled)
        ++index;
    if (index == plan->count)
        return true;
    randr_output_config *item = &plan->outputs[index];
    XRROutputInfo *output = randr_output(state, item->output);
    if (!output)
        return false;
    RRCrtc preferred = output->crtc;
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < output->ncrtc; ++i) {
            RRCrtc crtc = output->crtcs[i];
            if ((crtc == preferred) != (pass == 0) || !randr_crtc_compatible(state, plan, item, crtc))
                continue;
            item->crtc = crtc;
            if (randr_assign_crtcs(state, plan, index + 1))
                return true;
            item->crtc = 0;
        }
    }
    return false;
}

static RRMode randr_mirror_mode(const randr_state *state, const XRROutputInfo *output, RRMode source) {
    if (randr_contains(output->modes, output->nmode, source))
        return source;
    const XRRModeInfo *wanted = randr_mode(state, source);
    if (!wanted)
        return 0;
    RRMode selected = 0;
    double difference = HUGE_VAL;
    for (int i = 0; i < output->nmode; ++i) {
        const XRRModeInfo *mode = randr_mode(state, output->modes[i]);
        if (!mode || mode->width != wanted->width || mode->height != wanted->height)
            continue;
        double delta = fabs(randr_refresh(mode) - randr_refresh(wanted));
        if (delta < difference) {
            selected = mode->id;
            difference = delta;
        }
    }
    return selected;
}

static TKPMonitorResult randr_validate(const randr_state *state, randr_plan *plan) {
    int width = state->min_width, height = state->min_height;
    size_t enabled = 0;
    for (size_t i = 0; i < plan->count; ++i) {
        randr_output_config *item = &plan->outputs[i];
        item->crtc = 0;
        if (!item->enabled)
            continue;
        ++enabled;
        if (item->mirror) {
            randr_output_config *source = randr_plan_output(plan, item->mirror);
            if (!source || source == item || !source->enabled || source->mirror)
                return kTKPMonitorResultInvalid;
            XRROutputInfo *output = randr_output(state, item->output);
            if (!output)
                return kTKPMonitorResultStale;
            item->mode = randr_mirror_mode(state, output, source->mode);
            item->rotation = source->rotation;
            item->x = source->x;
            item->y = source->y;
        }
        XRROutputInfo *output = randr_output(state, item->output);
        const XRRModeInfo *mode = randr_mode(state, item->mode);
        if (!output || !mode || !randr_contains(output->modes, output->nmode, item->mode))
            return kTKPMonitorResultInvalid;
        bool swapped = item->rotation & (RR_Rotate_90 | RR_Rotate_270);
        unsigned w = swapped ? mode->height : mode->width;
        unsigned h = swapped ? mode->width : mode->height;
        if (item->x < 0 || item->y < 0 || (uint64_t)item->x + w > (uint64_t)state->max_width ||
            (uint64_t)item->y + h > (uint64_t)state->max_height)
            return kTKPMonitorResultInvalid;
        if (item->x + (int)w > width)
            width = item->x + (int)w;
        if (item->y + (int)h > height)
            height = item->y + (int)h;
    }
    if (!enabled || !randr_assign_crtcs(state, plan, 0))
        return kTKPMonitorResultInvalid;
    randr_output_config *primary = randr_plan_output(plan, plan->primary);
    if (plan->primary && (!primary || !primary->enabled))
        return kTKPMonitorResultInvalid;
    plan->width = width;
    plan->height = height;
    /* Preserve the screen's existing logical DPI through framebuffer changes. */
    plan->mm_width = state->width > 0 ? (int)fmax(1, round((double)state->mm_width * width / state->width)) : width;
    plan->mm_height =
        state->height > 0 ? (int)fmax(1, round((double)state->mm_height * height / state->height)) : height;
    return kTKPMonitorResultSuccess;
}

static bool randr_plan_equal(const randr_plan *a, const randr_plan *b) {
    if (!a || !b || a->count != b->count || a->primary != b->primary || a->width != b->width || a->height != b->height)
        return false;
    for (size_t i = 0; i < a->count; ++i) {
        const randr_output_config *left = &a->outputs[i];
        const randr_output_config *right = NULL;
        for (size_t j = 0; j < b->count; ++j)
            if (b->outputs[j].output == left->output) {
                right = &b->outputs[j];
                break;
            }
        if (!right || left->enabled != right->enabled)
            return false;
        if (left->enabled && (left->mode != right->mode || left->crtc != right->crtc || left->x != right->x ||
                              left->y != right->y || left->rotation != right->rotation))
            return false;
    }
    return true;
}

static TKPMonitorResult randr_set_crtc(RRCrtc crtc, int x, int y, RRMode mode, Rotation rotation, RROutput *outputs,
                                       int count) {
    XRRScreenResources *resources = XRRGetScreenResourcesCurrent(randr_display, randr_root);
    if (!resources)
        return kTKPMonitorResultUnavailable;
    Status result = XRRSetCrtcConfig(randr_display, resources, crtc, CurrentTime, x, y, mode, rotation, outputs, count);
    XRRFreeScreenResources(resources);
    XSync(randr_display, False);
    if (randr_error == BadAccess)
        return kTKPMonitorResultDenied;
    if (randr_error)
        return kTKPMonitorResultFailed;
    if (result == RRSetConfigInvalidConfigTime || result == RRSetConfigInvalidTime)
        return kTKPMonitorResultStale;
    return result == RRSetConfigSuccess ? kTKPMonitorResultSuccess : kTKPMonitorResultFailed;
}

static TKPMonitorResult randr_set_size(int width, int height, int mm_width, int mm_height) {
    XRRSetScreenSize(randr_display, randr_root, width, height, mm_width > 0 ? mm_width : 1,
                     mm_height > 0 ? mm_height : 1);
    XSync(randr_display, False);
    return randr_error == BadAccess ? kTKPMonitorResultDenied
           : randr_error            ? kTKPMonitorResultFailed
                                    : kTKPMonitorResultSuccess;
}

static bool randr_crtc_matches(const randr_plan *plan, RRCrtc id, const XRRCrtcInfo *current) {
    if (!current)
        return false;
    int count = 0;
    for (size_t j = 0; j < plan->count; ++j) {
        const randr_output_config *item = &plan->outputs[j];
        if (!item->enabled || item->crtc != id)
            continue;
        ++count;
        if (item->mode != current->mode || item->rotation != current->rotation || item->x != current->x ||
            item->y != current->y || !randr_contains(current->outputs, current->noutput, item->output))
            return false;
    }
    return count == current->noutput && (!count || current->mode);
}

/* Caller holds the server grab and owns recovery on any non-success result. */
static TKPMonitorResult randr_apply(const randr_state *state, const randr_plan *plan) {
    TKPMonitorResult result = kTKPMonitorResultSuccess;
    RROutput *outputs = calloc(plan->count, sizeof *outputs);
    if (plan->count && !outputs)
        return kTKPMonitorResultFailed;
    randr_error = 0;
    /* Release only CRTCs that change. This avoids blanking unaffected outputs. */
    for (int i = 0; i < state->resources->ncrtc; ++i) {
        XRRCrtcInfo *current = state->crtcs[i];
        RRCrtc id = state->resources->crtcs[i];
        if (current->mode && !randr_crtc_matches(plan, id, current)) {
            result = randr_set_crtc(id, 0, 0, None, RR_Rotate_0, NULL, 0);
            if (result != kTKPMonitorResultSuccess)
                goto finish;
        }
    }
    int intermediate_width = plan->width > state->width ? plan->width : state->width;
    int intermediate_height = plan->height > state->height ? plan->height : state->height;
    if (intermediate_width != state->width || intermediate_height != state->height) {
        result = randr_set_size(intermediate_width, intermediate_height, plan->mm_width, plan->mm_height);
        if (result != kTKPMonitorResultSuccess)
            goto finish;
    }
    for (size_t i = 0; i < plan->count; ++i) {
        const randr_output_config *root = &plan->outputs[i];
        if (!root->enabled)
            continue;
        bool already_applied = false;
        for (size_t j = 0; j < i; ++j)
            if (plan->outputs[j].enabled && plan->outputs[j].crtc == root->crtc)
                already_applied = true;
        if (already_applied)
            continue;
        if (randr_crtc_matches(plan, root->crtc, randr_crtc(state, root->crtc)))
            continue;
        int count = 0;
        for (size_t j = 0; j < plan->count; ++j)
            if (plan->outputs[j].enabled && plan->outputs[j].crtc == root->crtc)
                outputs[count++] = plan->outputs[j].output;
        result = randr_set_crtc(root->crtc, root->x, root->y, root->mode, root->rotation, outputs, count);
        if (result != kTKPMonitorResultSuccess)
            goto finish;
    }
    if (plan->width != intermediate_width || plan->height != intermediate_height) {
        result = randr_set_size(plan->width, plan->height, plan->mm_width, plan->mm_height);
        if (result != kTKPMonitorResultSuccess)
            goto finish;
    }
    if (plan->primary != state->primary) {
        XRRSetOutputPrimary(randr_display, randr_root, plan->primary);
        XSync(randr_display, False);
        if (randr_error)
            result = randr_error == BadAccess ? kTKPMonitorResultDenied : kTKPMonitorResultFailed;
    }
finish:
    free(outputs);
    return result;
}
