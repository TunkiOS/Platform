/*
 * The platform abstraction layer for systems with POSIX threads and clocks
 * (Linux, Android, ChromeOS), as one shared library. It is headless: windows
 * are records with a frame and a title, the clipboard is in the process, and
 * events come from the window calls and from timers. A backend that draws
 * (Wayland, an Android surface) replaces the window functions and feeds
 * `post` with input; the loop, timers and clipboard stay as they are.
 */
#include "TKP.h"
#include "TKPDisplay.h"
#include "TKPLog.h"
#include "TKPMIDI.h"
#include "TKPPermissions.h"
#include "TKPStorage.h"
#include "TKPWindowing.h"
#include "TKPMonitors.h"
#include "TKPScenes.h"

#include <dirent.h>
#include <poll.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(TKP_SDL) && !defined(__ANDROID__)
#define TKP_DESKTOP_SDL
#include <SDL3/SDL.h>
#include <limits.h>
#endif
#ifdef TKP_WAYLAND
#include <wayland-client.h>
#include <limits.h>
#endif
#if defined(TKP_DESKTOP_SDL) || defined(TKP_WAYLAND)
#define TKP_NATIVE_DESKTOP
#else
#undef TKP_WLR
#endif
#if !defined(TKP_SDL) || defined(TKP_NATIVE_DESKTOP)
#define TKP_SCENE_MODEL
#endif

#ifdef TKP_SCENE_MODEL
struct __TKPScene {
    TKPSceneID identifier;
    TKPSceneRole role;
    TKPSceneState state;
    TKPMonitorID preferred, actual;
#ifdef TKP_NATIVE_DESKTOP
    TKPMonitorID presentation_target;
#endif
    char *restoration;
    bool closing;
    bool retired;
    struct __TKPScene *next;
};
#endif

struct __TKPWindow {
#ifdef TKP_SDL
    void *native;
    uint32_t mouse_buttons;
    struct { uint64_t device, finger; bool active; } fingers[15];
#elif defined(TKP_WAYLAND)
    void *native;
#endif
#ifdef TKP_SCENE_MODEL
    TKPWindowID identifier;
    TKPSceneRef scene;
    TKPMonitorID preferred_monitor, actual_monitor;
    bool ready;
#endif
#ifdef TKP_NATIVE_DESKTOP
    bool resizable, borderless, placement_retry;
    TKPRect anchor;
    TKPSurfaceState surface_state;
    uint64_t surface_generation;
    uint32_t pixel_width, pixel_height;
    TKPSurfaceLeaseRef leases;
#endif
    char *title;
    TKPRect frame;
    bool visible;
    bool text_input;
    TKPRect caret;
    TKPTextInputPurpose purpose;
    TKPWindowState state;
    TKPSize minimum, maximum;
    bool active;
    bool locked;
    struct __TKPWindow *parent;
    TKPWindowRole role;
    TKPCursorShape cursor;
    char *drop_types;
    /** Pointers in contact, so focus loss can cancel them. */
    struct { uint32_t id; TKPPointerKind kind; TKPPoint location; } down[16];
    size_t down_count;
    char *surrounding;
    struct __TKPWindow *next;
};

struct __TKPWatch {
    int descriptor;
    TKPWatchEvents interests;
    void (*ready)(void *, int, TKPWatchEvents);
    void *context;
    struct __TKPWatch *next;
};

struct __TKPTimer {
    double due;
    double interval;
    bool repeats;
    void (*callback)(void *);
    void *context;
    struct __TKPTimer *next;
};

typedef struct queued_event {
    TKPEvent event;
    /** The copy of the event's text, if it has any; freed with the event. */
    char *text;
    struct queued_event *next;
} queued_event;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
/* A pipe whose read end is readable while the loop has been signalled; it is how another thread ends a wait, and what `pollDescriptor` returns. */
static int signal_pipe[2] = { -1, -1 };
static TKPHost host;
static bool started;
static uint64_t pump_generation;
static bool woken;
static bool stopping;

typedef struct posted_call {
    void (*function)(void *);
    void *context;
    void (*dispose)(void *);
    struct posted_call *next;
} posted_call;
static posted_call *calls_head, *calls_tail;
static queued_event *queue_head, *queue_tail;
static struct __TKPWindow *windows;
#ifdef TKP_SCENE_MODEL
static struct __TKPWindow *retired_windows;
static struct __TKPScene *scenes, *default_scene;
static uint64_t next_identity;
static uint64_t scene_session;
static TKPMonitorID posix_monitor;
#ifndef TKP_NATIVE_DESKTOP
static TKPMonitorModeID posix_mode;
#endif
static uint64_t posix_topology_revision;
static TKPStatus scene_system_initialize(void);
static void scene_system_shutdown(void);
static void scene_window_activated(TKPWindowRef window);
static bool monitor_known(TKPMonitorID monitor);
static bool monitor_available(TKPMonitorID monitor);
static bool window_known(TKPWindowRef window);
static bool window_retired(TKPWindowRef window);
#endif
static struct __TKPTimer *timers;
static struct __TKPWatch *watches;
static char *clipboard;

/* Typed clipboard entries for the windowing extension, one list for each kind. */
typedef struct clip_entry {
    char *type;
    void *data;
    size_t length;
    struct clip_entry *next;
} clip_entry;
static clip_entry *clips[2];

static double now_seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* Makes the loop's wait end; safe from any thread, with or without the lock. */
static void signal_loop(void) {
    if (signal_pipe[1] >= 0) {
        char byte = 1;
        ssize_t ignored = write(signal_pipe[1], &byte, 1);
        (void)ignored;
    }
}

static void drain_signal(void) {
    char buffer[64];
    while (signal_pipe[0] >= 0 && read(signal_pipe[0], buffer, sizeof buffer) > 0) {}
}

/* Adds an event for the next turn of the loop. */
static void post(TKPEventType type, TKPWindowRef window, void (*fill)(TKPEvent *, const void *), const void *argument) {
    queued_event *item = calloc(1, sizeof *item);
    if (!item) return;
    item->event.size = sizeof(TKPEvent);
    item->event.type = type;
    item->event.timestamp = now_seconds();
    item->event.window = window;
    if (fill) fill(&item->event, argument);
    pthread_mutex_lock(&lock);
    if (queue_tail) queue_tail->next = item; else queue_head = item;
    queue_tail = item;
    signal_loop();
    pthread_mutex_unlock(&lock);
}

static void queue_item(queued_event *item) {
    if (queue_tail) queue_tail->next = item; else queue_head = item;
    queue_tail = item;
}

static queued_event *make_item(const TKPEvent *event, TKPEventType type, TKPWindowRef window) {
    queued_event *item = calloc(1, sizeof *item);
    if (!item) return NULL;
    item->event = *event;
    item->event.size = sizeof(TKPEvent);
    item->event.type = type;
    item->event.window = window;
    if (item->event.timestamp == 0) item->event.timestamp = now_seconds();
    return item;
}

/* The pointers a window has in contact, for cancelling them. */
static void track_pointer(TKPWindowRef window, const TKPEvent *event) {
    if (!window) return;
    uint32_t id = event->u.pointer.pointerId;
    size_t index = 0;
    while (index < window->down_count && window->down[index].id != id) index++;
    bool known = index < window->down_count;
    if (event->u.pointer.phase == kTKPPointerDown) {
        if (!known && window->down_count < 16) {
            index = window->down_count++;
            window->down[index].id = id;
            window->down[index].kind = event->u.pointer.kind;
            known = true;
        }
    } else if ((event->u.pointer.phase == kTKPPointerUp || event->u.pointer.phase == kTKPPointerCancel) && known) {
        window->down[index] = window->down[--window->down_count];
        known = false;
    }
    if (known) window->down[index].location = event->u.pointer.location;
}

/* Whether `candidate` is the same stream of motion as `event`, so the later replaces the earlier. */
static bool same_stream(const TKPEvent *candidate, const TKPEvent *event) {
    if (candidate->type != event->type || candidate->window != event->window) return false;
    if (event->type == kTKPEventPointer)
        return candidate->u.pointer.pointerId == event->u.pointer.pointerId && candidate->u.pointer.phase == event->u.pointer.phase &&
               (event->u.pointer.phase == kTKPPointerMove || event->u.pointer.phase == kTKPPointerHover);
    return false;
}

static TKPStatus posix_post_event(const TKPEvent *given) {
    if (!given || given->size < offsetof(TKPEvent, u)) return kTKPStatusInvalid;
    queued_event *item = make_item(given, given->type, given->window);
    if (!item) return kTKPStatusNoMemory;
    const char **text = NULL;
    switch (given->type) {
    case kTKPEventText: text = &item->event.u.text.text; break;
    case kTKPEventOpenURL: text = &item->event.u.openURL.url; break;
    case kTKPEventKey: text = &item->event.u.key.characters; break;
    case kTKPEventTextComposition: text = &item->event.u.composition.text; break;
    default: break;
    }
    if (text && *text) {
        item->text = strdup(*text);
        if (!item->text) { free(item); return kTKPStatusNoMemory; }
        *text = item->text;
    }
    pthread_mutex_lock(&lock);
    TKPWindowRef window = given->window;
    bool known = false;
    for (struct __TKPWindow *w = windows; w; w = w->next) if (w == window) known = true;
    if (!known) window = NULL;

    /* A window losing the focus cancels its pointers first; no key-up follows. */
    if (given->type == kTKPEventWindowFocus && !given->u.focus.focused && window) {
        while (window->down_count) {
            TKPEvent cancel = { .size = sizeof cancel, .type = kTKPEventPointer, .timestamp = item->event.timestamp };
            cancel.u.pointer.phase = kTKPPointerCancel;
            cancel.u.pointer.pointerId = window->down[window->down_count - 1].id;
            cancel.u.pointer.kind = window->down[window->down_count - 1].kind;
            cancel.u.pointer.location = window->down[window->down_count - 1].location;
            queued_event *extra = make_item(&cancel, kTKPEventPointer, window);
            track_pointer(window, &cancel);
            if (extra) queue_item(extra);
        }
    }
    if (given->type == kTKPEventPointer) track_pointer(window, given);

    /* Moves, scrolls and locked-pointer motion join the latest queued one of the same stream. */
    queued_event *last_for_stream = NULL;
    for (queued_event *q = queue_head; q; q = q->next) {
        if (q->event.window != item->event.window) continue;
        if (item->event.type == kTKPEventPointer && q->event.type == kTKPEventPointer &&
            q->event.u.pointer.pointerId == item->event.u.pointer.pointerId) last_for_stream = q;
        else if (item->event.type != kTKPEventPointer && q->event.type == item->event.type) last_for_stream = q;
    }
    if (last_for_stream && queue_tail) {
        if (item->event.type == kTKPEventPointer && same_stream(&last_for_stream->event, &item->event)) {
            queued_event *next = last_for_stream->next;
            last_for_stream->event = item->event;
            last_for_stream->next = next;
            free(item);
            signal_loop();
            pthread_mutex_unlock(&lock);
            return kTKPStatusSuccess;
        }
        if (item->event.type == kTKPEventPointerDelta && last_for_stream == queue_tail) {
            last_for_stream->event.u.pointerDelta.dx += item->event.u.pointerDelta.dx;
            last_for_stream->event.u.pointerDelta.dy += item->event.u.pointerDelta.dy;
            free(item);
            signal_loop();
            pthread_mutex_unlock(&lock);
            return kTKPStatusSuccess;
        }
        if (item->event.type == kTKPEventScroll && last_for_stream == queue_tail &&
            last_for_stream->event.u.scroll.precise == item->event.u.scroll.precise) {
            last_for_stream->event.u.scroll.dx += item->event.u.scroll.dx;
            last_for_stream->event.u.scroll.dy += item->event.u.scroll.dy;
            last_for_stream->event.u.scroll.location = item->event.u.scroll.location;
            free(item);
            signal_loop();
            pthread_mutex_unlock(&lock);
            return kTKPStatusSuccess;
        }
    }
    queue_item(item);
    signal_loop();
    pthread_mutex_unlock(&lock);
    return kTKPStatusSuccess;
}

static void fill_size(TKPEvent *event, const void *argument) { event->u.resized.size = *(const TKPSize *)argument; }
static void fill_origin(TKPEvent *event, const void *argument) { event->u.moved.origin = *(const TKPPoint *)argument; }

static TKPStatus posix_initialize(const TKPHost *given) {
    if (!given || given->size < sizeof(uint32_t) * 2 + sizeof(void *) * 2 || !given->deliverEvent) return kTKPStatusInvalid;
    host = *given;
    if (signal_pipe[0] < 0 && pipe(signal_pipe) == 0) {
        for (int i = 0; i < 2; i++) {
            fcntl(signal_pipe[i], F_SETFL, fcntl(signal_pipe[i], F_GETFL) | O_NONBLOCK);
            fcntl(signal_pipe[i], F_SETFD, FD_CLOEXEC);
        }
    }
#ifdef TKP_SCENE_MODEL
    TKPStatus scene_status = scene_system_initialize();
    if (scene_status != kTKPStatusSuccess) return scene_status;
#endif
    pthread_mutex_lock(&lock);
    started = true;
    pthread_mutex_unlock(&lock);
    return kTKPStatusSuccess;
}

static void posix_shutdown(void) {
    pthread_mutex_lock(&lock);
    while (queue_head) { queued_event *next = queue_head->next; free(queue_head->text); free(queue_head); queue_head = next; }
    queue_tail = NULL;
    while (calls_head) { posted_call *next = calls_head->next; if (calls_head->dispose) calls_head->dispose(calls_head->context); free(calls_head); calls_head = next; }
    calls_tail = NULL;
    stopping = false;
    while (timers) { struct __TKPTimer *next = timers->next; free(timers); timers = next; }
    while (windows) { struct __TKPWindow *next = windows->next; free(windows->title); free(windows->surrounding); free(windows->drop_types); free(windows); windows = next; }
#ifdef TKP_SCENE_MODEL
    scene_system_shutdown();
#endif
    while (watches) { struct __TKPWatch *next = watches->next; free(watches); watches = next; }
    for (int kind = 0; kind < 2; kind++) {
        while (clips[kind]) { clip_entry *next = clips[kind]->next; free(clips[kind]->type); free(clips[kind]->data); free(clips[kind]); clips[kind] = next; }
    }
    free(clipboard);
    clipboard = NULL;
    started = false;
    ++pump_generation;
    woken = false;
    pthread_mutex_unlock(&lock);
}

static void posix_free(void *pointer) { free(pointer); }
static double posix_monotonic_time(void) { return now_seconds(); }

static void posix_wake(void) {
    pthread_mutex_lock(&lock);
    woken = true;
    signal_loop();
    pthread_mutex_unlock(&lock);
}

/* The soonest due time among the timers, or a negative number with none. */
static double next_due(void) {
    double soonest = -1;
    for (struct __TKPTimer *t = timers; t; t = t->next)
        if (soonest < 0 || t->due < soonest) soonest = t->due;
    return soonest;
}

static size_t posix_pump_events(double timeout) {
    if (!started) return 0;
    uint64_t generation = pump_generation;
    double deadline = timeout < 0 ? -1 : now_seconds() + timeout;
    TKPWatchEvents ready_events[64] = { 0 };
    struct __TKPWatch *ready_watches[64] = { 0 };
    size_t ready_count = 0;
    bool did_poll = false;
    pthread_mutex_lock(&lock);
    for (;;) {
        double due = next_due();
        double stop = deadline;
        if (due >= 0 && (stop < 0 || due < stop)) stop = due;
        if (queue_head || calls_head || woken || (did_poll && stop >= 0 && now_seconds() >= stop)) break;

        /* Wait outside the lock on the signal pipe and every watched descriptor. */
        struct pollfd fds[65];
        struct __TKPWatch *polled[65];
        nfds_t count = 0;
        fds[count] = (struct pollfd){ .fd = signal_pipe[0], .events = POLLIN };
        polled[count++] = NULL;
        for (struct __TKPWatch *w = watches; w && count < 65; w = w->next) {
            short events = 0;
            if (w->interests & kTKPWatchReadable) events |= POLLIN;
            if (w->interests & kTKPWatchWritable) events |= POLLOUT;
            fds[count] = (struct pollfd){ .fd = w->descriptor, .events = events };
            polled[count++] = w;
        }
        int wait_ms = -1;
        if (stop >= 0) {
            double remaining = stop - now_seconds();
            wait_ms = remaining <= 0 ? 0 : (int)(remaining * 1000.0) + 1;
        }
        pthread_mutex_unlock(&lock);
        int result = poll(fds, count, wait_ms);
        did_poll = true;
        pthread_mutex_lock(&lock);
        if (result > 0) {
            if (fds[0].revents & POLLIN) drain_signal();
            for (nfds_t i = 1; i < count && ready_count < 64; i++) {
                TKPWatchEvents events = 0;
                if (fds[i].revents & POLLIN) events |= kTKPWatchReadable;
                if (fds[i].revents & POLLOUT) events |= kTKPWatchWritable;
                if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) events |= kTKPWatchError;
                if (events) { ready_watches[ready_count] = polled[i]; ready_events[ready_count++] = events; }
            }
            if (ready_count) break;
        }
    }
    bool was_woken = woken;
    woken = false;
    queued_event *batch = queue_head;
    queue_head = queue_tail = NULL;
    posted_call *calls = calls_head;
    calls_head = calls_tail = NULL;
    pthread_mutex_unlock(&lock);

    size_t delivered = 0;
    if (was_woken) {
        TKPEvent event = { .size = sizeof event, .type = kTKPEventWake, .timestamp = now_seconds() };
        host.deliverEvent(host.context, &event);
        delivered++;
    }
    while (calls) {
        posted_call *next = calls->next;
        if (started && generation == pump_generation) {
            calls->function(calls->context);
            delivered++;
        }
        if (calls->dispose) calls->dispose(calls->context);
        free(calls);
        calls = next;
    }
    while (batch) {
        queued_event *next = batch->next;
#ifdef TKP_SCENE_MODEL
        if (window_retired(batch->event.window)) {
            free(batch->text);
            free(batch);
            batch = next;
            continue;
        }
#endif
        if (started && generation == pump_generation) {
            host.deliverEvent(host.context, &batch->event);
            delivered++;
        }
        free(batch->text);
        free(batch);
        batch = next;
    }

    /* Descriptors that were ready; a watch removed meanwhile is skipped. */
    for (size_t i = 0; i < ready_count && started && generation == pump_generation; i++) {
        void (*callback)(void *, int, TKPWatchEvents) = NULL;
        void *context = NULL;
        int descriptor = -1;
        pthread_mutex_lock(&lock);
        for (struct __TKPWatch *w = watches; w; w = w->next) {
            if (w == ready_watches[i]) { callback = w->ready; context = w->context; descriptor = w->descriptor; break; }
        }
        pthread_mutex_unlock(&lock);
        if (callback) { callback(context, descriptor, ready_events[i]); delivered++; }
    }

    /* Timers that came due run once each; a repeating one is set from now. */
    double current = now_seconds();
    while (started && generation == pump_generation) {
        struct __TKPTimer *fire = NULL;
        pthread_mutex_lock(&lock);
        for (struct __TKPTimer *t = timers; t; t = t->next)
            if (t->due <= current && (!fire || t->due < fire->due)) fire = t;
        void (*callback)(void *) = NULL;
        void *context = NULL;
        if (fire) {
            callback = fire->callback;
            context = fire->context;
            if (fire->repeats) {
                fire->due = current + fire->interval;
            } else {
                struct __TKPTimer **link = &timers;
                while (*link != fire) link = &(*link)->next;
                *link = fire->next;
                free(fire);
            }
        }
        pthread_mutex_unlock(&lock);
        if (!fire) break;
        callback(context);
        delivered++;
    }
    return delivered;
}


static int posix_poll_descriptor(void) { return signal_pipe[0]; }

static double posix_next_deadline(void) {
    pthread_mutex_lock(&lock);
    double due = next_due();
    bool pending = queue_head || calls_head || woken;
    pthread_mutex_unlock(&lock);
    if (pending) return 0;
    if (due < 0) return -1;
    double remaining = due - now_seconds();
    return remaining < 0 ? 0 : remaining;
}

static TKPStatus posix_watch_descriptor(int descriptor, TKPWatchEvents interests, void (*ready)(void *, int, TKPWatchEvents), void *context, TKPWatchRef *out) {
    if (descriptor < 0 || !interests || !ready || !out) return kTKPStatusInvalid;
    struct __TKPWatch *watch = calloc(1, sizeof *watch);
    if (!watch) return kTKPStatusNoMemory;
    watch->descriptor = descriptor;
    watch->interests = interests;
    watch->ready = ready;
    watch->context = context;
    pthread_mutex_lock(&lock);
    watch->next = watches;
    watches = watch;
    pthread_mutex_unlock(&lock);
    signal_loop();
    *out = watch;
    return kTKPStatusSuccess;
}

static void posix_unwatch_descriptor(TKPWatchRef watch) {
    pthread_mutex_lock(&lock);
    for (struct __TKPWatch **link = &watches; *link; link = &(*link)->next) {
        if (*link == watch) { *link = watch->next; free(watch); break; }
    }
    pthread_mutex_unlock(&lock);
}

static void posix_run(void) {
    pthread_mutex_lock(&lock);
    stopping = false;
    pthread_mutex_unlock(&lock);
    for (;;) {
        posix_pump_events(-1);
        pthread_mutex_lock(&lock);
        bool done = stopping;
        stopping = false;
        pthread_mutex_unlock(&lock);
        if (done) return;
    }
}

static void posix_stop(void) {
    pthread_mutex_lock(&lock);
    stopping = true;
    woken = true;
    signal_loop();
    pthread_mutex_unlock(&lock);
}

static TKPStatus posix_queue_callback(void (*function)(void *), void *context, void (*dispose)(void *)) {
    if (!function) return kTKPStatusInvalid;
    posted_call *call = calloc(1, sizeof *call);
    if (!call) return kTKPStatusNoMemory;
    call->function = function;
    call->context = context;
    call->dispose = dispose;
    pthread_mutex_lock(&lock);
    if (calls_tail) calls_tail->next = call; else calls_head = call;
    calls_tail = call;
    signal_loop();
    pthread_mutex_unlock(&lock);
    return kTKPStatusSuccess;
}

static TKPStatus posix_post_callback(void (*function)(void *), void *context) {
    return posix_queue_callback(function, context, NULL);
}

static TKPStatus posix_random_bytes(void *bytes, size_t length) {
    if (!bytes && length) return kTKPStatusInvalid;
    int descriptor = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (descriptor < 0) return kTKPStatusUnavailable;
    size_t done = 0;
    while (done < length) {
        ssize_t count = read(descriptor, (char *)bytes + done, length - done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { close(descriptor); return kTKPStatusUnavailable; }
        done += (size_t)count;
    }
    close(descriptor);
    return kTKPStatusSuccess;
}

static void posix_log(TKPLogLevel level, const char *subsystem, const char *message) {
    static const char *const names[] = { "debug", "info", "error" };
    fprintf(stderr, "[%s] %s: %s\n", (unsigned)level < 3 ? names[level] : "?", subsystem ? subsystem : "", message ? message : "");
}

static TKPStatus posix_timer_create(double interval, bool repeats, void (*callback)(void *), void *context, TKPTimerRef *out) {
    if (!callback || !out || interval < 0) return kTKPStatusInvalid;
    struct __TKPTimer *timer = calloc(1, sizeof *timer);
    if (!timer) return kTKPStatusNoMemory;
    timer->interval = interval;
    timer->repeats = repeats;
    timer->callback = callback;
    timer->context = context;
    timer->due = now_seconds() + interval;
    pthread_mutex_lock(&lock);
    timer->next = timers;
    timers = timer;
    signal_loop();
    pthread_mutex_unlock(&lock);
    *out = timer;
    return kTKPStatusSuccess;
}

static void posix_timer_cancel(TKPTimerRef timer) {
    pthread_mutex_lock(&lock);
    for (struct __TKPTimer **link = &timers; *link; link = &(*link)->next) {
        if (*link == timer) { *link = timer->next; free(timer); break; }
    }
    pthread_mutex_unlock(&lock);
}

static char *copy_string(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = malloc(length);
    if (copy) memcpy(copy, text, length);
    return copy;
}

static TKPStatus posix_window_create(const TKPWindowConfig *config, TKPWindowRef *out) {
    if (!config || config->size < sizeof *config || !out) return kTKPStatusInvalid;
    struct __TKPWindow *window = calloc(1, sizeof *window);
    if (!window) return kTKPStatusNoMemory;
    window->title = copy_string(config->title ? config->title : "");
    if (!window->title) { free(window); return kTKPStatusNoMemory; }
#ifdef TKP_SCENE_MODEL
    /* Legacy headless window creation has always been possible before an
     * event-loop host is initialized, including after another host shuts
     * down. Keep that behavior while the new scene API requires a session. */
    TKPStatus scene_status = scene_system_initialize();
    if (scene_status != kTKPStatusSuccess) { free(window->title); free(window); return scene_status; }
    window->identifier = ++next_identity;
    window->scene = default_scene;
    window->actual_monitor = posix_monitor;
#ifndef TKP_NATIVE_DESKTOP
    window->ready = true;
#else
    window->actual_monitor = 0;
    window->resizable = config->resizable;
    window->borderless = config->borderless;
#endif
#endif
    window->frame = config->frame;
    pthread_mutex_lock(&lock);
    window->next = windows;
    windows = window;
    pthread_mutex_unlock(&lock);
    *out = window;
    return kTKPStatusSuccess;
}

static void posix_window_destroy(TKPWindowRef window) {
    pthread_mutex_lock(&lock);
    for (struct __TKPWindow **link = &windows; *link; link = &(*link)->next) {
        if (*link == window) {
            *link = window->next;
            for (struct __TKPWindow *child = windows; child; child = child->next)
                if (child->parent == window) child->parent = NULL;
            free(window->title); free(window->surrounding); free(window->drop_types);
#ifdef TKP_SCENE_MODEL
            /* Keep the address reserved until shutdown so queued callbacks and
             * stale references cannot accidentally identify a newly allocated window. */
            window->title = window->surrounding = window->drop_types = NULL;
            window->ready = false;
            window->next = retired_windows;
            retired_windows = window;
#else
            free(window);
#endif
            break;
        }
    }
    pthread_mutex_unlock(&lock);
}

static void posix_window_set_title(TKPWindowRef window, const char *title) {
    char *copy = copy_string(title ? title : "");
    if (!copy) return;
    free(window->title);
    window->title = copy;
}

static TKPRect posix_window_get_frame(TKPWindowRef window) { return window->frame; }

static void posix_window_set_frame(TKPWindowRef window, TKPRect frame) {
    TKPRect old = window->frame;
    window->frame = frame;
    if (old.size.width != frame.size.width || old.size.height != frame.size.height)
        post(kTKPEventWindowResized, window, fill_size, &frame.size);
    if (old.origin.x != frame.origin.x || old.origin.y != frame.origin.y)
        post(kTKPEventWindowMoved, window, fill_origin, &frame.origin);
}

static void posix_window_set_visible(TKPWindowRef window, bool visible) { window->visible = visible; }
static void posix_window_request_redraw(TKPWindowRef window) { post(kTKPEventWindowRedraw, window, NULL, NULL); }

static void *posix_window_native_surface(TKPWindowRef window, TKPSurfaceKind *kind) {
    (void)window;
    if (kind) *kind = kTKPSurfaceNone;
    return NULL;
}

static size_t posix_display_count(void) { return 1; }

static TKPStatus posix_display_info(size_t index, TKPDisplayInfo *info) {
    if (index != 0 || !info || info->size < sizeof *info) return kTKPStatusInvalid;
    info->frame = (TKPRect){ { 0, 0 }, { 1024, 768 } };
    info->scale = 1;
    info->refreshRate = 60;
    return kTKPStatusSuccess;
}

static char *posix_clipboard_copy_text(void) {
    pthread_mutex_lock(&lock);
    char *copy = clipboard ? copy_string(clipboard) : NULL;
    pthread_mutex_unlock(&lock);
    return copy;
}

static TKPStatus posix_clipboard_set_text(const char *text) {
    if (!text) return kTKPStatusInvalid;
    char *copy = copy_string(text);
    if (!copy) return kTKPStatusNoMemory;
    pthread_mutex_lock(&lock);
    free(clipboard);
    clipboard = copy;
    pthread_mutex_unlock(&lock);
    return kTKPStatusSuccess;
}

static void posix_text_input_begin(TKPWindowRef window) { window->text_input = true; }
static void posix_text_input_set_caret(TKPWindowRef window, TKPRect caret) { window->caret = caret; }
static void posix_text_input_end(TKPWindowRef window) { window->text_input = false; }
static void posix_text_input_set_purpose(TKPWindowRef window, TKPTextInputPurpose purpose) { window->purpose = purpose; }
static void posix_text_input_set_surrounding_text(TKPWindowRef window, const char *text, int32_t cursor, int32_t anchor) {
    (void)cursor; (void)anchor;
    free(window->surrounding);
    window->surrounding = text ? strdup(text) : NULL;
}

static void *posix_native_display(TKPSurfaceKind *kind) {
    if (kind) *kind = kTKPSurfaceNone;
    return NULL;
}


/* The display extension: a link is a repeating timer at the display's rate,
 * and a headless window takes frames and discards them. */
struct __TKPDisplayLink {
    void (*callback)(void *, double, double);
    void *context;
    double duration;
    TKPTimerRef timer;
#ifdef TKP_SCENE_MODEL
    TKPMonitorID monitor;
    uint64_t session;
#endif
};

#ifdef TKP_NATIVE_DESKTOP
static double monitor_frame_duration(TKPMonitorID monitor);
#endif
static void link_fire(void *context) {
    struct __TKPDisplayLink *link = context;
#ifdef TKP_NATIVE_DESKTOP
    if (!started || !monitor_available(link->monitor)) {
        posix_timer_cancel(link->timer);
        link->timer = NULL;
        return;
    }
    double duration = monitor_frame_duration(link->monitor);
    if (duration != link->duration) {
        link->duration = duration;
        link->timer->interval = duration;
        link->timer->due = now_seconds() + duration;
    }
#endif
    double now = now_seconds();
    link->callback(link->context, now, now + link->duration);
}

static TKPStatus display_link_create(size_t display, void (*callback)(void *, double, double), void *context, TKPDisplayLinkRef *out) {
    if (display != 0 || !callback || !out) return kTKPStatusInvalid;
    struct __TKPDisplayLink *link = calloc(1, sizeof *link);
    if (!link) return kTKPStatusNoMemory;
    link->callback = callback;
    link->context = context;
    link->duration = 1.0 / 60.0;
#ifdef TKP_SCENE_MODEL
    link->monitor = posix_monitor;
    link->session = scene_session;
#endif
    *out = link;
    return kTKPStatusSuccess;
}

static void display_link_start(TKPDisplayLinkRef link) {
    if (!link) return;
#ifdef TKP_SCENE_MODEL
    if (!started || link->session != scene_session || !monitor_available(link->monitor)) return;
#endif
    if (!link->timer) posix_timer_create(link->duration, true, link_fire, link, &link->timer);
}

static void display_link_stop(TKPDisplayLinkRef link) {
    if (!link) return;
#ifdef TKP_SCENE_MODEL
    if (!started || link->session != scene_session) { link->timer = NULL; return; }
#endif
    if (link->timer) { posix_timer_cancel(link->timer); link->timer = NULL; }
}

static void display_link_destroy(TKPDisplayLinkRef link) {
    display_link_stop(link);
    free(link);
}

static double display_link_frame_duration(TKPDisplayLinkRef link) {
#ifdef TKP_NATIVE_DESKTOP
    if (started && link->session == scene_session && monitor_available(link->monitor))
        return monitor_frame_duration(link->monitor);
#endif
    return link->duration;
}

static TKPStatus display_present(TKPWindowRef window, const TKPPixelBuffer *buffer) {
    if (!window || !buffer || !buffer->pixels || buffer->width == 0 || buffer->height == 0) return kTKPStatusInvalid;
#ifdef TKP_SCENE_MODEL
    if (!window_known(window) || !window->ready) return kTKPStatusUnavailable;
#endif
    if (buffer->stride < (size_t)buffer->width * 4) return kTKPStatusInvalid;
    return kTKPStatusSuccess;
}

static TKPStatus display_present_surface(TKPWindowRef window) {
    if (!window) return kTKPStatusInvalid;
#ifdef TKP_SCENE_MODEL
    if (!window_known(window) || !window->ready) return kTKPStatusUnavailable;
#endif
    return kTKPStatusSuccess;
}

#ifdef TKP_SCENE_MODEL
static bool display_link_is_valid(TKPDisplayLinkRef link) { return link && started && link->session == scene_session && monitor_available(link->monitor); }
static TKPDisplayTimingQuality display_link_timing_quality(TKPDisplayLinkRef link) { (void)link; return kTKPDisplayTimingEstimated; }
static TKPStatus display_link_create_for_monitor(TKPMonitorID monitor, void (*callback)(void *, double, double), void *context, TKPDisplayLinkRef *out) {
    if (!monitor || !started || !monitor_available(monitor)) return kTKPStatusStale;
    TKPStatus status = display_link_create(0, callback, context, out);
#ifdef TKP_NATIVE_DESKTOP
    if (status == kTKPStatusSuccess) {
        (*out)->monitor = monitor;
        (*out)->duration = monitor_frame_duration(monitor);
    }
#endif
    return status;
}
#endif

static const TKPDisplayInterface display_interface = {
    .size = sizeof(TKPDisplayInterface),
    .version = kTKPDisplayVersion,
    .linkCreate = display_link_create,
    .linkStart = display_link_start,
    .linkStop = display_link_stop,
    .linkDestroy = display_link_destroy,
    .linkFrameDuration = display_link_frame_duration,
    .present = display_present,
    .presentSurface = display_present_surface,
#ifdef TKP_SCENE_MODEL
    .linkCreateForMonitor = display_link_create_for_monitor,
    .linkTimingQuality = display_link_timing_quality,
    .linkIsValid = display_link_is_valid,
#endif
};


/* The storage extension: a value is the file <directory>/<domain>/<key>. The
 * directory is TKP_STORAGE_DIRECTORY, or $HOME/.local/share/tunki-platform. */
static bool valid_name(const char *name) {
    if (!name || !*name || name[0] == '.') return false;
    for (const char *c = name; *c; c++) if (*c == '/') return false;
    return true;
}

static bool storage_path(char *buffer, size_t capacity, const char *domain, const char *key) {
    const char *base = getenv("TKP_STORAGE_DIRECTORY");
    char fallback[1024];
    if (!base || !*base) {
        const char *home = getenv("HOME");
        if (!home) return false;
        snprintf(fallback, sizeof fallback, "%s/.local/share/tunki-platform", home);
        base = fallback;
    }
    int written = key ? snprintf(buffer, capacity, "%s/%s/%s", base, domain, key) : snprintf(buffer, capacity, "%s/%s", base, domain);
    return written > 0 && (size_t)written < capacity;
}

static void make_directories(char *path) {
    for (char *c = path + 1; *c; c++) {
        if (*c == '/') { *c = 0; mkdir(path, 0700); *c = '/'; }
    }
    mkdir(path, 0700);
}

static TKPStatus storage_get(const char *domain, const char *key, void *buffer, size_t capacity, size_t *length, bool *found) {
    if (!valid_name(domain) || !valid_name(key) || !found) return kTKPStatusInvalid;
    char path[2048];
    if (!storage_path(path, sizeof path, domain, key)) return kTKPStatusUnavailable;
    FILE *file = fopen(path, "rb");
    if (!file) { *found = false; if (length) *length = 0; return errno == ENOENT || errno == ENOTDIR ? kTKPStatusSuccess : kTKPStatusUnavailable; }
    *found = true;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if (length) *length = size < 0 ? 0 : (size_t)size;
    if (buffer && capacity) {
        size_t want = (size_t)(size < 0 ? 0 : size);
        fread(buffer, 1, want < capacity ? want : capacity, file);
    }
    fclose(file);
    return kTKPStatusSuccess;
}

static TKPStatus storage_set(const char *domain, const char *key, const void *bytes, size_t length) {
    if (!valid_name(domain) || !valid_name(key) || (!bytes && length)) return kTKPStatusInvalid;
    char directory[2048], path[2048], temporary[2100];
    if (!storage_path(directory, sizeof directory, domain, NULL) || !storage_path(path, sizeof path, domain, key)) return kTKPStatusUnavailable;
    make_directories(directory);
    snprintf(temporary, sizeof temporary, "%s.tmp%d", path, (int)getpid());
    int descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (descriptor < 0) return kTKPStatusUnavailable;
    size_t done = 0;
    while (done < length) {
        ssize_t count = write(descriptor, (const char *)bytes + done, length - done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { close(descriptor); unlink(temporary); return kTKPStatusUnavailable; }
        done += (size_t)count;
    }
    fsync(descriptor);
    close(descriptor);
    if (rename(temporary, path) != 0) { unlink(temporary); return kTKPStatusUnavailable; }
    return kTKPStatusSuccess;
}

static TKPStatus storage_remove(const char *domain, const char *key) {
    if (!valid_name(domain) || !valid_name(key)) return kTKPStatusInvalid;
    char path[2048];
    if (!storage_path(path, sizeof path, domain, key)) return kTKPStatusUnavailable;
    if (unlink(path) != 0 && errno != ENOENT && errno != ENOTDIR) return kTKPStatusUnavailable;
    return kTKPStatusSuccess;
}

static TKPStatus storage_enumerate(const char *domain, bool (*callback)(void *, const char *), void *context) {
    if (!valid_name(domain) || !callback) return kTKPStatusInvalid;
    char path[2048];
    if (!storage_path(path, sizeof path, domain, NULL)) return kTKPStatusUnavailable;
    DIR *directory = opendir(path);
    if (!directory) return errno == ENOENT ? kTKPStatusSuccess : kTKPStatusUnavailable;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (entry->d_name[0] == '.' || strstr(entry->d_name, ".tmp")) continue;
        if (!callback(context, entry->d_name)) break;
    }
    closedir(directory);
    return kTKPStatusSuccess;
}

static TKPStatus storage_purge_domain(const char *domain) {
    if (!valid_name(domain)) return kTKPStatusInvalid;
    char path[2048];
    if (!storage_path(path, sizeof path, domain, NULL)) return kTKPStatusUnavailable;
    DIR *directory = opendir(path);
    if (!directory) return errno == ENOENT ? kTKPStatusSuccess : kTKPStatusUnavailable;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char file[2200];
        snprintf(file, sizeof file, "%s/%s", path, entry->d_name);
        unlink(file);
    }
    closedir(directory);
    rmdir(path);
    return kTKPStatusSuccess;
}

static const TKPStorageInterface storage_interface = {
    .size = sizeof(TKPStorageInterface),
    .version = kTKPStorageVersion,
    .get = storage_get,
    .set = storage_set,
    .remove = storage_remove,
    .enumerate = storage_enumerate,
    .purgeDomain = storage_purge_domain,
};

/* Windowing: the state a window system would keep, held in the window records. */
static TKPStatus windowing_set_state(TKPWindowRef window, TKPWindowState state, int32_t display) {
    if (!window || (unsigned)state > kTKPWindowStateFullscreen || display >= (int32_t)posix_display_count()) return kTKPStatusInvalid;
    window->state = state;
    return kTKPStatusSuccess;
}
static TKPWindowState windowing_get_state(TKPWindowRef window) { return window->state; }
static void windowing_set_size_limits(TKPWindowRef window, TKPSize minimum, TKPSize maximum) { window->minimum = minimum; window->maximum = maximum; }
static void windowing_activate(TKPWindowRef window) {
#ifdef TKP_SCENE_MODEL
    if (!window_known(window) || !window->ready || window->scene->role == kTKPSceneRolePresentation) return;
#endif
    TKPWindowRef previous = NULL;
    for (struct __TKPWindow *w = windows; w; w = w->next) {
        if (w->active && w != window) previous = w;
        w->active = (w == window);
    }
    if (previous) {
        TKPEvent lost = { .size = sizeof lost, .type = kTKPEventWindowFocus, .window = previous };
        lost.u.focus.focused = false;
        posix_post_event(&lost);
    }
    TKPEvent gained = { .size = sizeof gained, .type = kTKPEventWindowFocus, .window = window };
    gained.u.focus.focused = true;
    posix_post_event(&gained);
#ifdef TKP_SCENE_MODEL
    scene_window_activated(window);
#endif
}
static bool windowing_is_active(TKPWindowRef window) { return window->active; }
static void windowing_set_application_id(const char *identifier) { (void)identifier; }
static TKPStatus windowing_set_icon(TKPWindowRef window, const void *bgra, uint32_t width, uint32_t height) {
    return window && bgra && width && height ? kTKPStatusSuccess : kTKPStatusInvalid;
}
static TKPStatus windowing_set_parent(TKPWindowRef window, TKPWindowRef parent, TKPWindowRole role, TKPRect anchor) {
    (void)anchor;
    if (!window || window == parent || (role != kTKPWindowRoleNormal && !parent)) return kTKPStatusInvalid;
#ifdef TKP_SCENE_MODEL
    if (!window_known(window) || (parent && (!window_known(parent) || parent->scene != window->scene))) return kTKPStatusInvalid;
    for (TKPWindowRef ancestor = parent; ancestor; ancestor = ancestor->parent)
        if (ancestor == window) return kTKPStatusInvalid;
#endif
    window->parent = parent;
    window->role = role;
    return kTKPStatusSuccess;
}
static double windowing_scale(TKPWindowRef window) { (void)window; return 1.0; }
static void windowing_set_cursor(TKPWindowRef window, TKPCursorShape shape) { window->cursor = shape; }
static TKPStatus windowing_set_cursor_image(TKPWindowRef window, const void *bgra, uint32_t width, uint32_t height, TKPPoint hot) {
    if (!window || !bgra || !width || !height || hot.x < 0 || hot.y < 0 || hot.x >= width || hot.y >= height) return kTKPStatusInvalid;
    return kTKPStatusSuccess;
}
static TKPStatus windowing_set_pointer_locked(TKPWindowRef window, bool locked) { window->locked = locked; return kTKPStatusSuccess; }

static clip_entry **clip_find(TKPClipboardKind kind, const char *type) {
    clip_entry **link = &clips[kind];
    while (*link && strcmp((*link)->type, type) != 0) link = &(*link)->next;
    return link;
}
static TKPStatus windowing_clipboard_copy_data(TKPClipboardKind kind, const char *type, void **data, size_t *length) {
    if ((unsigned)kind > 1 || !type || !data || !length) return kTKPStatusInvalid;
    pthread_mutex_lock(&lock);
    clip_entry *entry = *clip_find(kind, type);
    TKPStatus status = kTKPStatusUnavailable;
    if (entry) {
        void *copy = malloc(entry->length ? entry->length : 1);
        if (!copy) status = kTKPStatusNoMemory;
        else { memcpy(copy, entry->data, entry->length); *data = copy; *length = entry->length; status = kTKPStatusSuccess; }
    }
    pthread_mutex_unlock(&lock);
    return status;
}
static TKPStatus windowing_clipboard_set_data(TKPClipboardKind kind, const char *type, const void *data, size_t length) {
    if ((unsigned)kind > 1 || !type || (!data && length)) return kTKPStatusInvalid;
    clip_entry *entry = calloc(1, sizeof *entry);
    char *name = strdup(type);
    void *copy = malloc(length ? length : 1);
    if (!entry || !name || !copy) { free(entry); free(name); free(copy); return kTKPStatusNoMemory; }
    if (length) memcpy(copy, data, length);
    entry->type = name; entry->data = copy; entry->length = length;
    pthread_mutex_lock(&lock);
    clip_entry **old = clip_find(kind, type);
    if (*old) { clip_entry *gone = *old; *old = gone->next; free(gone->type); free(gone->data); free(gone); }
    entry->next = clips[kind];
    clips[kind] = entry;
    pthread_mutex_unlock(&lock);
    return kTKPStatusSuccess;
}
static TKPStatus windowing_clipboard_enumerate_types(TKPClipboardKind kind, bool (*callback)(void *, const char *), void *context) {
    if ((unsigned)kind > 1 || !callback) return kTKPStatusInvalid;
    for (clip_entry *e = clips[kind]; e; e = e->next) if (!callback(context, e->type)) break;
    return kTKPStatusSuccess;
}
static void windowing_set_drop_types(TKPWindowRef window, const char *const *types, size_t count) {
    free(window->drop_types);
    window->drop_types = NULL;
    size_t total = 1;
    for (size_t i = 0; i < count; i++) total += strlen(types[i]) + 1;
    char *joined = calloc(1, total);
    if (!joined) return;
    for (size_t i = 0; i < count; i++) { strcat(joined, types[i]); strcat(joined, "\n"); }
    window->drop_types = joined;
}
static TKPStatus windowing_drag_copy_data(const char *type, void **data, size_t *length) { (void)type; (void)data; (void)length; return kTKPStatusUnavailable; }
static void windowing_accept_drag(TKPWindowRef window, TKPDragOperations operation) { (void)window; (void)operation; }

#ifdef TKP_DESKTOP_SDL
#include "../Backend/SDL/sdl_monitors.inc"
#elif defined(TKP_WAYLAND)
#include "../Backend/Wayland/wayland_monitors.inc"
#endif
#if defined(TKP_SCENE_MODEL) && !defined(TKP_XRANDR) && !defined(TKP_WLR) && !defined(TKP_SERVICE_MONITORS)
static bool monitor_available(TKPMonitorID monitor) { return monitor_known(monitor); }
#endif
#ifdef TKP_SCENE_MODEL
#include "tkp_scenes.inc"
#endif

static const TKPWindowingInterface windowing_interface = {
    .size = sizeof(TKPWindowingInterface),
    .version = kTKPWindowingVersion,
    .setState = windowing_set_state,
    .getState = windowing_get_state,
    .setSizeLimits = windowing_set_size_limits,
    .activate = windowing_activate,
    .isActive = windowing_is_active,
    .setApplicationId = windowing_set_application_id,
    .setIcon = windowing_set_icon,
    .setParent = windowing_set_parent,
    .scale = windowing_scale,
    .setCursor = windowing_set_cursor,
    .setCursorImage = windowing_set_cursor_image,
    .setPointerLocked = windowing_set_pointer_locked,
    .clipboardCopyData = windowing_clipboard_copy_data,
    .clipboardSetData = windowing_clipboard_set_data,
    .clipboardEnumerateTypes = windowing_clipboard_enumerate_types,
    .setDropTypes = windowing_set_drop_types,
    .dragCopyData = windowing_drag_copy_data,
    .acceptDrag = windowing_accept_drag,
#ifdef TKP_SCENE_MODEL
    .startSceneWindows = scene_windows_start,
    .stopSceneWindows = scene_windows_stop,
    .createInScene = scene_window_create,
    .info = scene_window_info,
    .assignMonitor = scene_window_assign_monitor,
    .preferMode = scene_window_prefer_mode,
    .acquireSurface = scene_window_acquire_surface,
    .releaseSurface = scene_window_release_surface,
#endif
};

/* Permissions: nothing here asks anyone, so every capability the platform has is allowed. */
static TKPPermissionsHandler permissions_handler;
static TKPStatus permissions_start(const TKPPermissionsHandler *handler) {
    if (!handler || !handler->statusChanged) return kTKPStatusInvalid;
    permissions_handler = *handler;
    return kTKPStatusSuccess;
}
static void permissions_stop(void) { memset(&permissions_handler, 0, sizeof permissions_handler); }
static TKPPermissionStatus permissions_status(TKPPermission permission) {
    switch (permission) {
#ifdef TKP_SDL
    case kTKPPermissionMicrophone:
#endif
    case kTKPPermissionNotifications: case kTKPPermissionLocalNetwork: return kTKPPermissionStatusAllowed;
    default: return kTKPPermissionStatusUnsupported;
    }
}
static void permissions_report(void *context) {
    TKPPermission permission = (TKPPermission)(intptr_t)context;
    if (permissions_handler.statusChanged) permissions_handler.statusChanged(permissions_handler.context, permission, permissions_status(permission));
}
static TKPStatus permissions_request(TKPPermission permission) {
    if ((unsigned)permission > kTKPPermissionLocalNetwork) return kTKPStatusInvalid;
    return posix_post_callback(permissions_report, (void *)(intptr_t)permission);
}
static const TKPPermissionsInterface permissions_interface = {
    .size = sizeof(TKPPermissionsInterface),
    .version = kTKPPermissionsVersion,
    .start = permissions_start,
    .stop = permissions_stop,
    .status = permissions_status,
    .request = permissions_request,
};

/* In tkp_log.c: the log table, on the system's own log. */
const TKPLogInterface *tkp_posix_log(void);

/* In tkp_midi_alsa.c: the MIDI table on the ALSA sequencer, or null without it. */
const TKPMIDIInterface *tkp_posix_midi(const TKPInterface *platform);
static const TKPInterface posix_interface;

/* Display, storage, permissions, windowing and logging are built in; MIDI is present when ALSA is. There is no radio or Wi-Fi backend, so those extensions are absent. */
#include "metal.inc"

static const void *posix_extension(const char *name, uint32_t version) {
    if (name && strcmp(name, kTKPMetalExtension) == 0 && version >= kTKPMetalVersion) return &metal_interface;
#ifdef TKP_SCENE_MODEL
    if (name && version && strcmp(name, kTKPMonitorsExtension) == 0) return &monitors_interface;
    if (name && version && strcmp(name, kTKPScenesExtension) == 0) return &scenes_interface;
#endif
    if (name && strcmp(name, kTKPDisplayExtension) == 0 && version <= kTKPDisplayVersion && version > 0) return &display_interface;
    if (name && strcmp(name, kTKPStorageExtension) == 0 && version <= kTKPStorageVersion && version > 0) return &storage_interface;
    if (name && strcmp(name, kTKPPermissionsExtension) == 0 && version <= kTKPPermissionsVersion && version > 0) return &permissions_interface;
    if (name && strcmp(name, kTKPWindowingExtension) == 0 && version <= kTKPWindowingVersion && version > 0) return &windowing_interface;
    if (name && strcmp(name, kTKPLogExtension) == 0 && version <= kTKPLogVersion && version > 0) return tkp_posix_log();
    if (name && strcmp(name, kTKPMIDIExtension) == 0 && version <= kTKPMIDIVersion && version > 0) return tkp_posix_midi(&posix_interface);
    return NULL;
}

static const TKPInterface posix_interface = {
    .size = sizeof(TKPInterface),
    .version = kTKPVersion,
    .name = "posix",
    .implementationVersion = "1",
    .initialize = posix_initialize,
    .shutdown = posix_shutdown,
    .free = posix_free,
    .monotonicTime = posix_monotonic_time,
    .pumpEvents = posix_pump_events,
    .pollDescriptor = posix_poll_descriptor,
    .nextDeadline = posix_next_deadline,
    .watchDescriptor = posix_watch_descriptor,
    .unwatchDescriptor = posix_unwatch_descriptor,
    .nativeDisplay = posix_native_display,
    .postEvent = posix_post_event,
    .wake = posix_wake,
    .run = posix_run,
    .stop = posix_stop,
    .postCallback = posix_post_callback,
    .randomBytes = posix_random_bytes,
    .log = posix_log,
    .timerCreate = posix_timer_create,
    .timerCancel = posix_timer_cancel,
    .windowCreate = posix_window_create,
    .windowDestroy = posix_window_destroy,
    .windowSetTitle = posix_window_set_title,
    .windowGetFrame = posix_window_get_frame,
    .windowSetFrame = posix_window_set_frame,
    .windowSetVisible = posix_window_set_visible,
    .windowRequestRedraw = posix_window_request_redraw,
    .windowNativeSurface = posix_window_native_surface,
    .displayCount = posix_display_count,
    .displayInfo = posix_display_info,
    .clipboardCopyText = posix_clipboard_copy_text,
    .clipboardSetText = posix_clipboard_set_text,
    .textInputBegin = posix_text_input_begin,
    .textInputSetCaret = posix_text_input_set_caret,
    .textInputEnd = posix_text_input_end,
    .textInputSetPurpose = posix_text_input_set_purpose,
    .textInputSetSurroundingText = posix_text_input_set_surrounding_text,
    .extension = posix_extension,
};

#ifndef TKP_POSIX_INTERNAL
__attribute__((visibility("default")))
const TKPInterface *TKPGetInterface(uint32_t version) {
    return version >= kTKPVersion ? &posix_interface : NULL;
}
#endif
