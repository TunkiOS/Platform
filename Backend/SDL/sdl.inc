/* SDL 3.2+: video and events on the PAL thread. The POSIX loop retains
 * responsibility for timers, descriptor watches, posted calls and coalescing.
 * SDL must pump native events on this thread, so bound the poll wait while
 * the video subsystem is active (including externally driven event loops). */
#include <SDL3/SDL.h>
#include <limits.h>
#include <math.h>

#include "sdl_audio.inc"
#include "sdl_input.inc"

static bool audio_initialized;
static const double sdl_poll_interval = 0.008;
static SDL_Cursor *sdl_cursor;

static SDL_Window *native_window(TKPWindowRef window) {
    return window ? window->native : NULL;
}

/* Android's SDL window coordinates are physical pixels; the PAL uses points. */
static double sdl_coordinate_scale(SDL_Window *window) {
#ifdef __ANDROID__
    float scale = window ? SDL_GetWindowDisplayScale(window) : SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    return scale > 0 ? scale : 1;
#else
    (void)window;
    return 1;
#endif
}

#ifdef TKP_DESKTOP_SDL
static void desktop_topology_changed(SDL_DisplayID removed);
static void desktop_sync_window(TKPWindowRef window);
static void desktop_notify_window(TKPWindowRef window);
static void desktop_detach_window(TKPWindowRef window);
static void desktop_reconcile_scene(TKPSceneRef scene);
static bool desktop_presentation(TKPWindowRef window);
#endif

static TKPWindowRef tkp_window(SDL_WindowID id) {
    SDL_Window *native = SDL_GetWindowFromID(id);
    return native ? SDL_GetPointerProperty(SDL_GetWindowProperties(native), "tkp.window", NULL) : NULL;
}

static TKPModifierFlags sdl_modifiers(SDL_Keymod modifiers) {
    return (modifiers & SDL_KMOD_SHIFT ? kTKPModifierShift : 0) |
           (modifiers & SDL_KMOD_CTRL ? kTKPModifierControl : 0) |
           (modifiers & SDL_KMOD_ALT ? kTKPModifierAlt : 0) |
           (modifiers & SDL_KMOD_GUI ? kTKPModifierCommand : 0);
}

static TKPPointerButtons sdl_buttons(SDL_MouseButtonFlags buttons) {
    return (buttons & SDL_BUTTON_LMASK ? kTKPPointerButtonPrimary : 0) |
           (buttons & SDL_BUTTON_RMASK ? kTKPPointerButtonSecondary : 0) |
           (buttons & SDL_BUTTON_MMASK ? kTKPPointerButtonMiddle : 0);
}

static size_t sdl_events(void) {
    size_t delivered = input_enumerate();
    SDL_Event input;
    while (SDL_PollEvent(&input)) {
        TKPEvent event = { .size = sizeof event, .timestamp = now_seconds(), .modifiers = sdl_modifiers(SDL_GetModState()) };
        if (input.type >= SDL_EVENT_DISPLAY_FIRST && input.type <= SDL_EVENT_DISPLAY_LAST) {
#ifdef TKP_DESKTOP_SDL
            desktop_topology_changed(input.type == SDL_EVENT_DISPLAY_REMOVED ? input.display.displayID : 0);
#endif
            event.type = kTKPEventDisplaysChanged;
        } else if (input.type >= SDL_EVENT_WINDOW_FIRST && input.type <= SDL_EVENT_WINDOW_LAST) {
            event.window = tkp_window(input.window.windowID);
            if (!event.window) continue;
#ifdef TKP_DESKTOP_SDL
            desktop_sync_window(event.window);
            if (!native_window(event.window)) continue;
#endif
            switch (input.type) {
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED: event.type = kTKPEventWindowCloseRequested; break;
            case SDL_EVENT_WINDOW_EXPOSED: event.type = kTKPEventWindowRedraw; break;
            case SDL_EVENT_WINDOW_RESIZED:
                event.type = kTKPEventWindowResized;
                event.u.resized.size = (TKPSize){ input.window.data1, input.window.data2 };
                break;
            case SDL_EVENT_WINDOW_MOVED:
                event.type = kTKPEventWindowMoved;
                event.u.moved.origin = (TKPPoint){ input.window.data1, input.window.data2 };
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED: case SDL_EVENT_WINDOW_FOCUS_LOST:
                event.type = kTKPEventWindowFocus;
                event.u.focus.focused = input.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
                break;
            case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
                event.type = kTKPEventWindowScaleChanged;
                event.u.scale.scale = SDL_GetWindowDisplayScale(native_window(event.window));
                break;
            case SDL_EVENT_WINDOW_SHOWN: case SDL_EVENT_WINDOW_HIDDEN: case SDL_EVENT_WINDOW_OCCLUDED:
                event.type = kTKPEventWindowVisibility;
                event.u.visibility.visible = input.type == SDL_EVENT_WINDOW_SHOWN;
                break;
            default: continue;
            }
        } else {
            switch (input.type) {
            case SDL_EVENT_GAMEPAD_ADDED:
                if (gamepads_started) { gamepad_add(input.gdevice.which); delivered++; }
                continue;
            case SDL_EVENT_GAMEPAD_REMOVED:
                if (gamepads_started) { gamepad_remove(input.gdevice.which); delivered++; }
                continue;
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                if (gamepads_started) { gamepad_changed(input.gaxis.which); delivered++; }
                continue;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP:
                if (gamepads_started) { gamepad_changed(input.gbutton.which); delivered++; }
                continue;
            case SDL_EVENT_WILL_ENTER_BACKGROUND: case SDL_EVENT_DID_ENTER_FOREGROUND:
                event.type = kTKPEventApplicationActive;
                event.u.active.active = input.type == SDL_EVENT_DID_ENTER_FOREGROUND;
                break;
            case SDL_EVENT_DID_ENTER_BACKGROUND: case SDL_EVENT_WILL_ENTER_FOREGROUND:
                event.type = kTKPEventApplicationBackground;
                event.u.background.background = input.type == SDL_EVENT_DID_ENTER_BACKGROUND;
                break;
            case SDL_EVENT_LOW_MEMORY:
                event.type = kTKPEventMemoryWarning;
                break;
            case SDL_EVENT_TERMINATING: case SDL_EVENT_QUIT:
                event.type = kTKPEventApplicationWillTerminate;
                break;
            case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:
                event.window = tkp_window(input.key.windowID);
                if (!event.window || input.key.scancode > 255 || input.key.scancode == SDL_SCANCODE_UNKNOWN) continue;
                event.type = kTKPEventKey;
                event.modifiers = sdl_modifiers(input.key.mod);
                event.u.key.keyCode = input.key.scancode; /* SDL scancodes are USB HID usages. */
                event.u.key.down = input.key.down;
                event.u.key.repeat = input.key.repeat;
                break;
            case SDL_EVENT_TEXT_INPUT:
                event.window = tkp_window(input.text.windowID);
                if (!event.window) continue;
                event.type = kTKPEventText;
                event.u.text.text = input.text.text;
                break;
            case SDL_EVENT_TEXT_EDITING:
                event.window = tkp_window(input.edit.windowID);
                if (!event.window) continue;
                event.type = kTKPEventTextComposition;
                event.u.composition.text = input.edit.text;
                event.u.composition.selectionStart = input.edit.start;
                event.u.composition.selectionLength = input.edit.length;
                break;
            case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_MOTION: case SDL_EVENT_FINGER_CANCELED: {
                event.window = tkp_window(input.tfinger.windowID);
                if (!event.window || input.tfinger.touchID == SDL_MOUSE_TOUCHID) continue;
                size_t slot = 15, unused = 15;
                for (size_t i = 0; i < 15; i++) {
                    if (!event.window->fingers[i].active) { if (unused == 15) unused = i; continue; }
                    if (event.window->fingers[i].device == input.tfinger.touchID && event.window->fingers[i].finger == input.tfinger.fingerID) { slot = i; break; }
                }
                if (input.type == SDL_EVENT_FINGER_DOWN && slot == 15 && unused != 15) {
                    slot = unused;
                    event.window->fingers[slot].device = input.tfinger.touchID;
                    event.window->fingers[slot].finger = input.tfinger.fingerID;
                    event.window->fingers[slot].active = true;
                }
                if (slot == 15) continue;
                event.type = kTKPEventPointer;
                event.u.pointer.pointerId = (uint32_t)slot + 1;
                event.u.pointer.kind = kTKPPointerKindTouch;
                int width = 0, height = 0;
                SDL_GetWindowSize(native_window(event.window), &width, &height);
                event.u.pointer.location = (TKPPoint){ input.tfinger.x * width, input.tfinger.y * height };
                event.u.pointer.pressure = input.tfinger.pressure;
                if (input.type == SDL_EVENT_FINGER_UP || input.type == SDL_EVENT_FINGER_CANCELED) {
                    event.u.pointer.phase = input.type == SDL_EVENT_FINGER_UP ? kTKPPointerUp : kTKPPointerCancel;
                    event.window->fingers[slot].active = false;
                } else {
                    event.u.pointer.phase = input.type == SDL_EVENT_FINGER_DOWN ? kTKPPointerDown : kTKPPointerMove;
                    event.u.pointer.buttons = kTKPPointerButtonPrimary;
                }
                break;
            }
            case SDL_EVENT_MOUSE_MOTION:
                event.window = tkp_window(input.motion.windowID);
                if (!event.window || input.motion.which == SDL_TOUCH_MOUSEID) continue;
                if (SDL_GetWindowRelativeMouseMode(native_window(event.window))) {
                    event.type = kTKPEventPointerDelta;
                    event.u.pointerDelta.dx = input.motion.xrel;
                    event.u.pointerDelta.dy = input.motion.yrel;
                    break;
                }
                event.type = kTKPEventPointer;
                event.u.pointer.kind = kTKPPointerKindMouse;
                event.u.pointer.phase = kTKPPointerMove;
                event.u.pointer.location = (TKPPoint){ input.motion.x, input.motion.y };
                event.u.pointer.buttons = sdl_buttons(input.motion.state);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
                event.window = tkp_window(input.button.windowID);
                if (!event.window || input.button.which == SDL_TOUCH_MOUSEID) continue;
                SDL_MouseButtonFlags old = event.window->mouse_buttons;
                SDL_MouseButtonFlags button = SDL_BUTTON_MASK(input.button.button);
                SDL_MouseButtonFlags current = input.button.down ? old | button : old & ~button;
                event.window->mouse_buttons = current;
                event.type = kTKPEventPointer;
                event.u.pointer.kind = kTKPPointerKindMouse;
                event.u.pointer.phase = !old ? kTKPPointerDown : !current ? kTKPPointerUp : kTKPPointerMove;
                event.u.pointer.location = (TKPPoint){ input.button.x, input.button.y };
                event.u.pointer.buttons = sdl_buttons(current);
                break;
            }
            case SDL_EVENT_MOUSE_WHEEL: {
                event.window = tkp_window(input.wheel.windowID);
                if (!event.window || input.wheel.which == SDL_TOUCH_MOUSEID) continue;
                /* SDL already applies the system scroll direction to its deltas. */
                event.type = kTKPEventScroll;
                event.u.scroll.location = (TKPPoint){ input.wheel.mouse_x, input.wheel.mouse_y };
                event.u.scroll.dx = input.wheel.x * 40;
                event.u.scroll.dy = input.wheel.y * 40;
                event.u.scroll.precise = input.wheel.x != (int)input.wheel.x || input.wheel.y != (int)input.wheel.y;
                break;
            }
            default: continue;
            }
        }
#ifdef TKP_DESKTOP_SDL
        if (event.window && desktop_presentation(event.window) &&
            (event.type == kTKPEventKey || event.type == kTKPEventText || event.type == kTKPEventTextComposition ||
             event.type == kTKPEventPointer || event.type == kTKPEventPointerDelta || event.type == kTKPEventScroll)) continue;
#endif
        if (event.type == kTKPEventWindowFocus && !event.u.focus.focused) {
            event.window->mouse_buttons = 0;
            memset(event.window->fingers, 0, sizeof event.window->fingers);
        }
#ifdef __ANDROID__
        double scale = sdl_coordinate_scale(native_window(event.window));
        if (event.type == kTKPEventPointer) {
            event.u.pointer.location.x /= scale; event.u.pointer.location.y /= scale;
        } else if (event.type == kTKPEventScroll) {
            event.u.scroll.location.x /= scale; event.u.scroll.location.y /= scale;
        } else if (event.type == kTKPEventWindowResized) {
            event.u.resized.size.width /= scale; event.u.resized.size.height /= scale;
        } else if (event.type == kTKPEventWindowMoved) {
            event.u.moved.origin.x /= scale; event.u.moved.origin.y /= scale;
        }
#endif
        posix_post_event(&event);
    }
    return delivered;
}

static TKPStatus sdl_initialize(const TKPHost *given) {
    if (started) return kTKPStatusInvalid;
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return kTKPStatusUnavailable;
    TKPStatus status = posix_initialize(given);
    if (status != kTKPStatusSuccess) {
#ifdef TKP_XRANDR
        randr_shutdown();
#endif
#ifdef TKP_WLR
        wlr_shutdown();
#endif
#ifdef TKP_SERVICE_MONITORS
        service_monitor_shutdown();
#endif
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
    else audio_initialized = SDL_InitSubSystem(SDL_INIT_AUDIO);
    return status;
}

static void sdl_shutdown(void) {
    if (!started) return;
    input_stop();
    while (audio_streams) audio_destroy(audio_streams);
    if (audio_initialized) { SDL_QuitSubSystem(SDL_INIT_AUDIO); audio_initialized = false; }
#ifdef TKP_DESKTOP_SDL
    for (TKPWindowRef window = windows; window; window = window->next) desktop_detach_window(window);
#else
    for (TKPWindowRef window = windows; window; window = window->next) SDL_DestroyWindow(native_window(window));
#endif
    if (sdl_cursor) { SDL_SetCursor(NULL); SDL_DestroyCursor(sdl_cursor); sdl_cursor = NULL; }
#ifdef TKP_XRANDR
    randr_shutdown();
#endif
#ifdef TKP_WLR
    wlr_shutdown();
#endif
#ifdef TKP_SERVICE_MONITORS
    service_monitor_shutdown();
#endif
    posix_shutdown();
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

static size_t sdl_pump(double timeout) {
    if (!started) return 0;
    double end = now_seconds() + timeout;
    do {
#ifdef TKP_XRANDR
        if (randr_display && XPending(randr_display)) {
            while (XPending(randr_display)) {
                XEvent event;
                XNextEvent(randr_display, &event);
                XRRUpdateConfiguration(&event);
                if (event.type == randr_event_base + RRNotify) {
                    XRRNotifyEvent *notice = (XRRNotifyEvent *)&event;
                    if (notice->subtype == RRNotify_OutputChange) {
                        XRROutputChangeNotifyEvent *output = (XRROutputChangeNotifyEvent *)&event;
                        if (output->connection == RR_Disconnected) {
                            randr_monitor *entry = randr_monitor_by_output(output->output);
                            if (entry) entry->info.identifier = 0;
                        }
                    }
                }
            }
            randr_publish();
        }
#endif
#ifdef TKP_WLR
        if (wlr_display && !wlr_dispatch(now_seconds())) wlr_disconnect();
        if (wlr_dirty) wlr_publish();
#endif
#ifdef TKP_SERVICE_MONITORS
        service_monitor_poll();
#endif
        size_t delivered = sdl_events();
        double remaining = timeout < 0 ? sdl_poll_interval : end - now_seconds();
        double slice = fmax(0, fmin(remaining, sdl_poll_interval));
        delivered += posix_pump_events(delivered ? 0 : slice);
        if (delivered) return delivered;
    } while (timeout < 0 || now_seconds() < end);
    return 0;
}

static double sdl_next_deadline(void) {
    double due = posix_next_deadline();
    return due < 0 ? sdl_poll_interval : fmin(due, sdl_poll_interval);
}

static void sdl_run(void) {
    if (!started) return;
    pthread_mutex_lock(&lock);
    stopping = false;
    pthread_mutex_unlock(&lock);
    for (;;) {
        sdl_pump(-1);
        pthread_mutex_lock(&lock);
        bool done = stopping;
        stopping = false;
        pthread_mutex_unlock(&lock);
        if (done || !started) return;
    }
}

static bool valid_origin(TKPPoint point) {
    return point.x >= INT_MIN && point.x <= INT_MAX && point.y >= INT_MIN && point.y <= INT_MAX;
}
static bool valid_size(TKPSize size) {
    return size.width >= 1 && size.width <= INT_MAX && size.height >= 1 && size.height <= INT_MAX;
}

#ifdef TKP_DESKTOP_SDL
#include "sdl_scenes.inc"
#endif

static TKPStatus sdl_window_create(const TKPWindowConfig *config, TKPWindowRef *out) {
    if (!config || config->size < sizeof *config || !out || !valid_size(config->frame.size) || !valid_origin(config->frame.origin)) return kTKPStatusInvalid;
#ifdef TKP_DESKTOP_SDL
    if (!started) return kTKPStatusUnavailable;
    TKPWindowRef window;
    TKPStatus status = posix_window_create(config, &window);
    if (status != kTKPStatusSuccess) return status;
    status = desktop_create_native(window, 0);
    if (status != kTKPStatusSuccess) { posix_window_destroy(window); return status; }
    *out = window;
    return kTKPStatusSuccess;
#else
    double scale = sdl_coordinate_scale(NULL);
    TKPSize nativeSize = {config->frame.size.width * scale, config->frame.size.height * scale};
    TKPPoint nativeOrigin = {config->frame.origin.x * scale, config->frame.origin.y * scale};
    if (!valid_size(nativeSize) || !valid_origin(nativeOrigin)) return kTKPStatusInvalid;
    SDL_WindowFlags flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (config->resizable) flags |= SDL_WINDOW_RESIZABLE;
    if (config->borderless) flags |= SDL_WINDOW_BORDERLESS;
    SDL_Window *native = SDL_CreateWindow(config->title ? config->title : "", (int)nativeSize.width, (int)nativeSize.height, flags);
    if (!native) return kTKPStatusUnavailable;
    TKPWindowRef window;
    TKPStatus status = posix_window_create(config, &window);
    if (status != kTKPStatusSuccess) { SDL_DestroyWindow(native); return status; }
    window->native = native;
    if (!SDL_SetPointerProperty(SDL_GetWindowProperties(native), "tkp.window", window)) {
        SDL_DestroyWindow(native); posix_window_destroy(window); return kTKPStatusUnavailable;
    }
    SDL_SetWindowPosition(native, (int)nativeOrigin.x, (int)nativeOrigin.y);
    *out = window;
    return kTKPStatusSuccess;
#endif
}

static void sdl_window_destroy(TKPWindowRef window) {
#ifdef TKP_DESKTOP_SDL
    desktop_window_destroy(window, false);
#else
    SDL_DestroyWindow(native_window(window));
    posix_window_destroy(window);
#endif
}
static void sdl_window_title(TKPWindowRef window, const char *title) {
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window)) return;
    posix_window_set_title(window, title);
#endif
    if (native_window(window)) SDL_SetWindowTitle(native_window(window), title ? title : "");
}
static TKPRect sdl_window_frame(TKPWindowRef window) {
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window)) return (TKPRect){0};
    if (!native_window(window)) return window->frame;
#endif
    int x = 0, y = 0, w = 0, h = 0;
    SDL_GetWindowPosition(native_window(window), &x, &y);
    SDL_GetWindowSize(native_window(window), &w, &h);
    double scale = sdl_coordinate_scale(native_window(window));
    return (TKPRect){ { x / scale, y / scale }, { w / scale, h / scale } };
}
static void sdl_window_set_frame(TKPWindowRef window, TKPRect frame) {
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window) || !valid_origin(frame.origin) || !valid_size(frame.size)) return;
    window->frame = frame;
    if (!native_window(window)) return;
#endif
    double scale = sdl_coordinate_scale(native_window(window));
    frame.origin.x *= scale; frame.origin.y *= scale;
    frame.size.width *= scale; frame.size.height *= scale;
    if (valid_origin(frame.origin)) SDL_SetWindowPosition(native_window(window), (int)frame.origin.x, (int)frame.origin.y);
    if (valid_size(frame.size)) SDL_SetWindowSize(native_window(window), (int)frame.size.width, (int)frame.size.height);
}
static void sdl_window_visible(TKPWindowRef window, bool visible) {
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window)) return;
    window->visible = visible;
    if (!native_window(window)) return;
#endif
    if (visible) SDL_ShowWindow(native_window(window)); else SDL_HideWindow(native_window(window));
}
static void *sdl_window_surface(TKPWindowRef window, TKPSurfaceKind *kind) {
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window) || window->surface_state != kTKPSurfaceStateReady) {
        if (kind) *kind = kTKPSurfaceNone;
        return NULL;
    }
#endif
    if (kind) *kind = window ? kTKPSurfaceSDL : kTKPSurfaceNone;
    return native_window(window);
}
static size_t sdl_display_count(void) {
#ifdef TKP_DESKTOP_SDL
    return sdl_monitor_count;
#else
    int count = 0;
    SDL_DisplayID *displays = SDL_GetDisplays(&count);
    SDL_free(displays);
    return count > 0 ? (size_t)count : 0;
#endif
}
static SDL_DisplayID sdl_display_id(size_t index) {
#ifdef TKP_DESKTOP_SDL
    return index < sdl_monitor_count ? sdl_monitors[index].native : 0;
#else
    int count = 0;
    SDL_DisplayID *displays = SDL_GetDisplays(&count);
    SDL_DisplayID id = displays && index < (size_t)count ? displays[index] : 0;
    SDL_free(displays);
    return id;
#endif
}
static TKPStatus sdl_display_info(size_t index, TKPDisplayInfo *info) {
    if (!info || info->size < sizeof *info) return kTKPStatusInvalid;
#ifdef TKP_DESKTOP_SDL
    if (index >= sdl_monitor_count) return kTKPStatusUnavailable;
    TKPMonitorInfo *monitor = &sdl_monitors[index].info;
    if (!(monitor->fields & kTKPMonitorFieldBounds)) return kTKPStatusUnavailable;
    info->frame = monitor->bounds;
    info->scale = monitor->scale > 0 ? monitor->scale : 1;
    info->refreshRate = monitor->refreshRate > 0 ? monitor->refreshRate : 60;
    return kTKPStatusSuccess;
#else
    SDL_DisplayID id = sdl_display_id(index);
    SDL_Rect bounds;
    if (!id || !SDL_GetDisplayBounds(id, &bounds)) return kTKPStatusUnavailable;
    const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(id);
    info->frame = (TKPRect){ { bounds.x, bounds.y }, { bounds.w, bounds.h } };
    info->scale = SDL_GetDisplayContentScale(id);
#ifdef __ANDROID__
    if (info->scale <= 0) info->scale = 1;
    info->frame.origin.x /= info->scale; info->frame.origin.y /= info->scale;
    info->frame.size.width /= info->scale; info->frame.size.height /= info->scale;
#endif
    info->refreshRate = mode && mode->refresh_rate > 0 ? mode->refresh_rate : 60;
    return kTKPStatusSuccess;
#endif
}
static char *sdl_clipboard_copy(void) {
    char *text = SDL_GetClipboardText();
    char *copy = text ? strdup(text) : NULL;
    SDL_free(text);
    return copy;
}
static TKPStatus sdl_clipboard_set(const char *text) {
    if (!text) return kTKPStatusInvalid;
    return SDL_SetClipboardText(text) ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static void sdl_text_purpose(TKPWindowRef window, TKPTextInputPurpose purpose);
static void sdl_text_begin(TKPWindowRef window) {
    if (!native_window(window)) return;
    SDL_StartTextInput(native_window(window));
    sdl_text_purpose(window, window->purpose);
}
static void sdl_text_end(TKPWindowRef window) { if (native_window(window)) SDL_StopTextInput(native_window(window)); }
static void sdl_text_caret(TKPWindowRef window, TKPRect caret) {
    double scale = sdl_coordinate_scale(native_window(window));
    caret.origin.x *= scale; caret.origin.y *= scale;
    caret.size.width *= scale; caret.size.height *= scale;
    SDL_Rect rect = { (int)caret.origin.x, (int)caret.origin.y, (int)caret.size.width, (int)caret.size.height };
    SDL_SetTextInputArea(native_window(window), &rect, 0);
}
static void sdl_text_purpose(TKPWindowRef window, TKPTextInputPurpose purpose) {
    window->purpose = purpose;
    if (!native_window(window) || !SDL_TextInputActive(native_window(window))) return;
    SDL_TextInputType type = SDL_TEXTINPUT_TYPE_TEXT;
    if (purpose == kTKPTextInputNumber || purpose == kTKPTextInputPhone) type = SDL_TEXTINPUT_TYPE_NUMBER;
    if (purpose == kTKPTextInputEmail) type = SDL_TEXTINPUT_TYPE_TEXT_EMAIL;
    if (purpose == kTKPTextInputPassword) type = SDL_TEXTINPUT_TYPE_TEXT_PASSWORD_HIDDEN;
    SDL_PropertiesID props = SDL_CreateProperties();
    if (props) {
        SDL_SetNumberProperty(props, SDL_PROP_TEXTINPUT_TYPE_NUMBER, type);
        SDL_StopTextInput(native_window(window));
        SDL_StartTextInputWithProperties(native_window(window), props);
        SDL_DestroyProperties(props);
    }
}

static TKPStatus sdl_link_create(size_t display, void (*callback)(void *, double, double), void *context, TKPDisplayLinkRef *out) {
#ifdef TKP_DESKTOP_SDL
    if (display >= sdl_monitor_count) return kTKPStatusInvalid;
    return display_link_create_for_monitor(sdl_monitors[display].info.identifier, callback, context, out);
#else
    TKPDisplayInfo info = { .size = sizeof info };
    TKPStatus status = sdl_display_info(display, &info);
    if (status != kTKPStatusSuccess) return status;
    status = display_link_create(0, callback, context, out);
    if (status == kTKPStatusSuccess) (*out)->duration = 1.0 / info.refreshRate;
    return status;
#endif
}
static TKPStatus sdl_present(TKPWindowRef window, const TKPPixelBuffer *buffer) {
    if (!window || !buffer || buffer->size < sizeof *buffer || !buffer->pixels || !buffer->width || !buffer->height ||
        buffer->width > INT_MAX / 4 || buffer->height > INT_MAX || buffer->stride > INT_MAX || buffer->stride < buffer->width * 4 ||
        (buffer->format != kTKPPixelBgra8 && buffer->format != kTKPPixelRgba8)) return kTKPStatusInvalid;
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window) || !window->ready) return kTKPStatusUnavailable;
#endif
    SDL_Surface *source = SDL_CreateSurfaceFrom((int)buffer->width, (int)buffer->height,
        buffer->format == kTKPPixelBgra8 ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32, (void *)buffer->pixels, (int)buffer->stride);
    if (!source) return kTKPStatusUnavailable;
    SDL_SetSurfaceBlendMode(source, SDL_BLENDMODE_NONE);
#ifdef TKP_DESKTOP_SDL
    bool first_surface = !SDL_WindowHasSurface(native_window(window));
    if (first_surface) desktop_invalidate_surface(window);
#endif
    SDL_Surface *destination = SDL_GetWindowSurface(native_window(window));
    bool shown = destination && SDL_BlitSurfaceScaled(source, NULL, destination, NULL, SDL_SCALEMODE_LINEAR) && SDL_UpdateWindowSurface(native_window(window));
    SDL_DestroySurface(source);
#ifdef TKP_DESKTOP_SDL
    if (first_surface) {
        window->placement_retry = false;
        desktop_sync_window(window);
    }
#endif
    return shown ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static const TKPDisplayInterface sdl_display = {
    .size = sizeof(TKPDisplayInterface), .version = kTKPDisplayVersion,
    .linkCreate = sdl_link_create, .linkStart = display_link_start, .linkStop = display_link_stop,
    .linkDestroy = display_link_destroy, .linkFrameDuration = display_link_frame_duration,
    .present = sdl_present, .presentSurface = display_present_surface,
#ifdef TKP_DESKTOP_SDL
    .linkCreateForMonitor = display_link_create_for_monitor,
    .linkTimingQuality = display_link_timing_quality, .linkIsValid = display_link_is_valid,
#endif
};

static TKPStatus sdl_state(TKPWindowRef window, TKPWindowState state, int32_t display) {
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window)) return kTKPStatusInvalid;
    if (!window->ready) return kTKPStatusUnavailable;
    if (desktop_presentation(window) && display >= 0 &&
        ((size_t)display >= sdl_monitor_count || sdl_monitors[display].info.identifier != window->scene->presentation_target))
        return kTKPStatusUnsupported;
#endif
    SDL_Window *native = native_window(window);
    if (!native || display < -1) return kTKPStatusInvalid;
#ifdef TKP_DESKTOP_SDL
    if ((unsigned)state > kTKPWindowStateFullscreen) return kTKPStatusInvalid;
    if (state == kTKPWindowStateFullscreen && display >= 0 && (size_t)display >= sdl_monitor_count) return kTKPStatusInvalid;
    bool fullscreen = (SDL_GetWindowFlags(native) & SDL_WINDOW_FULLSCREEN) != 0;
    if (fullscreen || state == kTKPWindowStateFullscreen) desktop_invalidate_surface(window);
#endif
    if (state == kTKPWindowStateFullscreen && display >= 0) {
        SDL_DisplayID id = sdl_display_id((size_t)display);
        if (!id) return kTKPStatusInvalid;
        SDL_SetWindowPosition(native, SDL_WINDOWPOS_CENTERED_DISPLAY(id), SDL_WINDOWPOS_CENTERED_DISPLAY(id));
    }
    if (state != kTKPWindowStateFullscreen && !SDL_SetWindowFullscreen(native, false)) {
#ifdef TKP_DESKTOP_SDL
        desktop_sync_window(window);
#endif
        return kTKPStatusUnavailable;
    }
    bool ok;
    switch (state) {
    case kTKPWindowStateNormal: ok = SDL_RestoreWindow(native); break;
    case kTKPWindowStateMinimized: ok = SDL_MinimizeWindow(native); break;
    case kTKPWindowStateMaximized: ok = SDL_MaximizeWindow(native); break;
    case kTKPWindowStateFullscreen: ok = SDL_SetWindowFullscreen(native, true); break;
    default: return kTKPStatusInvalid;
    }
#ifdef TKP_DESKTOP_SDL
    desktop_sync_window(window);
#endif
    return ok ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static TKPWindowState sdl_get_state(TKPWindowRef window) {
    SDL_WindowFlags flags = SDL_GetWindowFlags(native_window(window));
    if (flags & SDL_WINDOW_MINIMIZED) return kTKPWindowStateMinimized;
    if (flags & SDL_WINDOW_FULLSCREEN) return kTKPWindowStateFullscreen;
    if (flags & SDL_WINDOW_MAXIMIZED) return kTKPWindowStateMaximized;
    return kTKPWindowStateNormal;
}
static void sdl_limits(TKPWindowRef window, TKPSize minimum, TKPSize maximum) {
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window)) return;
    if (!(minimum.width >= 0 && minimum.width <= INT_MAX && minimum.height >= 0 && minimum.height <= INT_MAX &&
        maximum.width >= 0 && maximum.width <= INT_MAX && maximum.height >= 0 && maximum.height <= INT_MAX)) return;
    window->minimum = minimum;
    window->maximum = maximum;
    if (!native_window(window)) return;
#endif
    SDL_SetWindowMinimumSize(native_window(window), (int)minimum.width, (int)minimum.height);
    SDL_SetWindowMaximumSize(native_window(window), (int)maximum.width, (int)maximum.height);
}
static void sdl_activate(TKPWindowRef window) {
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window) || desktop_presentation(window)) return;
#endif
    if (native_window(window)) SDL_RaiseWindow(native_window(window));
}
static bool sdl_is_active(TKPWindowRef window) { return native_window(window) && (SDL_GetWindowFlags(native_window(window)) & SDL_WINDOW_INPUT_FOCUS) != 0; }
static double sdl_scale(TKPWindowRef window) { return native_window(window) ? SDL_GetWindowDisplayScale(native_window(window)) : 1; }
static void sdl_app_id(const char *identifier) { SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING, identifier); }
static TKPStatus sdl_pointer_lock(TKPWindowRef window, bool enabled) {
#ifdef TKP_DESKTOP_SDL
    if (!window_known(window) || desktop_presentation(window)) return kTKPStatusUnsupported;
#endif
    return SDL_SetWindowRelativeMouseMode(native_window(window), enabled) ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static void sdl_set_cursor(TKPWindowRef window, TKPCursorShape shape) {
    (void)window;
    const SDL_SystemCursor shapes[] = { SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_TEXT, SDL_SYSTEM_CURSOR_POINTER,
        SDL_SYSTEM_CURSOR_CROSSHAIR, SDL_SYSTEM_CURSOR_EW_RESIZE, SDL_SYSTEM_CURSOR_NS_RESIZE,
        SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE, SDL_SYSTEM_CURSOR_MOVE,
        SDL_SYSTEM_CURSOR_MOVE, SDL_SYSTEM_CURSOR_NOT_ALLOWED, SDL_SYSTEM_CURSOR_WAIT };
    if (shape == kTKPCursorHidden) { SDL_HideCursor(); return; }
    if ((unsigned)shape >= sizeof shapes / sizeof shapes[0]) return;
    SDL_Cursor *cursor = SDL_CreateSystemCursor(shapes[shape]);
    if (!cursor) return;
    SDL_SetCursor(cursor);
    if (sdl_cursor) SDL_DestroyCursor(sdl_cursor);
    sdl_cursor = cursor;
    SDL_ShowCursor();
}
static TKPStatus sdl_set_icon(TKPWindowRef window, const void *bgra, uint32_t width, uint32_t height) {
    if (!window || !bgra || !width || !height || width > INT_MAX / 4 || height > INT_MAX) return kTKPStatusInvalid;
    SDL_Surface *icon = SDL_CreateSurfaceFrom((int)width, (int)height, SDL_PIXELFORMAT_BGRA32, (void *)bgra, (int)(width * 4));
    if (!icon) return kTKPStatusUnavailable;
    bool ok = SDL_SetWindowIcon(native_window(window), icon);
    SDL_DestroySurface(icon);
    return ok ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
#ifdef TKP_DESKTOP_SDL
static TKPStatus sdl_parent(TKPWindowRef window, TKPWindowRef parent, TKPWindowRole role, TKPRect anchor) {
    (void)anchor;
    if (!window_known(window) || window == parent || (parent && (!window_known(parent) || window->scene != parent->scene)) ||
        (role == kTKPWindowRoleDialog && !parent)) return kTKPStatusInvalid;
    if (role != kTKPWindowRoleNormal && role != kTKPWindowRoleDialog) return kTKPStatusUnsupported;
    if (window->role == kTKPWindowRolePopup || window->role == kTKPWindowRoleUtility) return kTKPStatusUnsupported;
    for (TKPWindowRef ancestor = parent; ancestor; ancestor = ancestor->parent)
        if (ancestor == window) return kTKPStatusInvalid;
    if (native_window(window) && parent && !native_window(parent)) return kTKPStatusUnavailable;
    if (native_window(window) && !SDL_SetWindowParent(native_window(window), native_window(parent)))
        return kTKPStatusUnavailable;
    window->parent = parent;
    window->role = role;
    desktop_notify_window(window);
    return kTKPStatusSuccess;
}
#endif
static const TKPWindowingInterface sdl_windowing = {
    .size = sizeof(TKPWindowingInterface), .version = kTKPWindowingVersion,
    .setState = sdl_state, .getState = sdl_get_state, .setSizeLimits = sdl_limits,
    .activate = sdl_activate, .isActive = sdl_is_active, .setApplicationId = sdl_app_id,
    .setIcon = sdl_set_icon, .scale = sdl_scale, .setCursor = sdl_set_cursor, .setPointerLocked = sdl_pointer_lock,
#ifdef TKP_DESKTOP_SDL
    .setParent = sdl_parent,
    .startSceneWindows = scene_windows_start, .stopSceneWindows = scene_windows_stop,
    .createInScene = scene_window_create, .info = scene_window_info,
    .assignMonitor = scene_window_assign_monitor, .preferMode = scene_window_prefer_mode,
    .acquireSurface = scene_window_acquire_surface, .releaseSurface = scene_window_release_surface,
#endif
};

static void configure_sdl(TKPInterface *table) {
    table->initialize = sdl_initialize; table->shutdown = sdl_shutdown;
    table->pumpEvents = sdl_pump; table->run = sdl_run; table->nextDeadline = sdl_next_deadline;
    table->windowCreate = sdl_window_create; table->windowDestroy = sdl_window_destroy;
    table->windowSetTitle = sdl_window_title; table->windowGetFrame = sdl_window_frame;
    table->windowSetFrame = sdl_window_set_frame; table->windowSetVisible = sdl_window_visible;
    table->windowNativeSurface = sdl_window_surface; table->displayCount = sdl_display_count; table->displayInfo = sdl_display_info;
    table->clipboardCopyText = sdl_clipboard_copy; table->clipboardSetText = sdl_clipboard_set;
    table->textInputBegin = sdl_text_begin; table->textInputEnd = sdl_text_end;
    table->textInputSetCaret = sdl_text_caret; table->textInputSetPurpose = sdl_text_purpose;
}
