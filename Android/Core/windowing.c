#define _GNU_SOURCE
#include "windowing.h"
#if defined(__ANDROID__) && defined(TKP_ANDROID_CORE)

#include "TKPDisplay.h"
#include "TKPInput.h"
#include "TKPScenes.h"
#include "TKPWindowing.h"
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <android/log.h>
#include <jni.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum native_operation {
    native_create = 1,
    native_destroy,
    native_assign,
    native_frame,
    native_visible,
    native_title,
    native_state,
    native_activate,
    native_mode,
    native_ime_begin,
    native_ime_end,
    native_ime_caret,
    native_ime_purpose,
    native_ime_surrounding,
    native_pointer_lock,
    native_scene_destroy,
    native_input_start,
    native_input_stop,
    native_sensor_start,
    native_sensor_stop,
    native_rumble,
    native_limits,
    native_cursor,
    native_drop_types
};
enum native_message_kind {
    message_state,
    message_completion,
    message_surface,
    message_event,
    message_gamepad,
    message_gamepad_state,
    message_sensor
};

typedef struct android_monitor {
    TKPMonitorInfo value;
    int32_t native_id;
    uint64_t connection;
    int32_t *native_modes;
} android_monitor;

struct __TKPScene {
    TKPSceneID id;
    TKPSceneRole role;
    TKPSceneState state;
    TKPMonitorID preferred, actual, target;
    char *restoration;
    bool closing;
    uint64_t request, subscription;
    size_t pending;
    TKPStatus result;
    struct __TKPScene *next;
};

typedef struct android_window android_window;
struct __TKPSurfaceLease {
    android_window *window;
    TKPSurfaceInvalidation invalidate;
    void *context;
    bool notifying, released;
    struct __TKPSurfaceLease *next;
};
struct android_window {
    TKPWindowRef ref;
    TKPWindowID id;
    TKPSceneRef scene;
    TKPWindowRole role;
    TKPWindowID parent;
    TKPMonitorID preferred, actual;
    TKPRect frame;
    double scale;
    char *title;
    bool resizable, borderless, requested_visible, visible, focused, ready, retired, invalidating;
    unsigned software_presentations;
    TKPWindowState state;
    uint64_t host_token, surface_generation;
    ANativeWindow *surface;
    uint32_t pixel_width, pixel_height;
    TKPSurfaceLeaseRef leases;
    uint64_t serial, request, subscription;
    bool pending, scene_pending, notify_completion;
    TKPTextInputPurpose purpose;
    android_window *next;
};

typedef struct android_message {
    enum native_message_kind kind;
    uint64_t window, host, serial, input_generation;
    TKPStatus status;
    int32_t display;
    TKPRect frame;
    double scale;
    bool ready, visible, focused, connected;
    TKPWindowState state;
    TKPEvent event;
    TKPGamepadState gamepad;
    TKPSensorReading sensor;
    char *text;
    struct android_message *next;
} android_message;

static pthread_mutex_t native_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t native_released = PTHREAD_COND_INITIALIZER;
static JavaVM *java_vm;
static jclass java_windows;
static jmethodID java_request, java_displays, java_clipboard_copy, java_clipboard_set, java_sensor;
static const TKPInterface *core;
static android_window *windows;
static TKPSceneRef scenes, default_scene;
static android_monitor *monitors;
static size_t monitor_count;
static uint64_t identity, revision, session, scene_subscription, window_subscription, input_generation;
static bool running, displays_dirty;
static unsigned surface_callbacks;
static android_message *head, *tail;
static TKPSceneHandler scene_handler;
static TKPWindowingHandler window_handler;
static TKPInputHandler input_handler;

static JNIEnv *environment(void) {
    JNIEnv *env = NULL;
    if (java_vm && (*java_vm)->GetEnv(java_vm, (void **)&env, JNI_VERSION_1_6) == JNI_OK)
        return env;
    return NULL; /* All ordinary PAL operations run on the Java-owned PAL thread. */
}

static char *copy_bytes(JNIEnv *env, jbyteArray bytes) {
    if (!bytes)
        return NULL;
    jsize count = (*env)->GetArrayLength(env, bytes);
    char *copy = malloc((size_t)count + 1);
    if (!copy)
        return NULL;
    (*env)->GetByteArrayRegion(env, bytes, 0, count, (jbyte *)copy);
    copy[count] = 0;
    return copy;
}
static jbyteArray java_bytes(JNIEnv *env, const char *text) {
    if (!text)
        return NULL;
    size_t length = strlen(text);
    if (length > INT32_MAX)
        return NULL;
    jbyteArray bytes = (*env)->NewByteArray(env, (jsize)length);
    if (bytes)
        (*env)->SetByteArrayRegion(env, bytes, 0, (jsize)length, (const jbyte *)text);
    return bytes;
}
static bool exception(JNIEnv *env) {
    if (!(*env)->ExceptionCheck(env))
        return false;
    (*env)->ExceptionDescribe(env);
    (*env)->ExceptionClear(env);
    return true;
}
static android_window *find_id_locked(uint64_t id) {
    for (android_window *w = windows; w; w = w->next)
        if (w->id == id && !w->retired)
            return w;
    return NULL;
}
static android_window *find_window_locked(TKPWindowRef ref) {
    for (android_window *w = windows; w; w = w->next)
        if (w->ref == ref && !w->retired)
            return w;
    return NULL;
}
static android_window *find_window(TKPWindowRef ref) {
    pthread_mutex_lock(&native_lock);
    android_window *w = find_window_locked(ref);
    pthread_mutex_unlock(&native_lock);
    return w;
}
static bool known_scene(TKPSceneRef scene) {
    for (TKPSceneRef s = scenes; s; s = s->next)
        if (s == scene && s->state != kTKPSceneStateDisconnected)
            return true;
    return false;
}
static android_monitor *find_monitor(TKPMonitorID id) {
    for (size_t i = 0; i < monitor_count; ++i)
        if (monitors[i].value.identifier == id)
            return &monitors[i];
    return NULL;
}
static TKPMonitorID native_monitor(int id) {
    for (size_t i = 0; i < monitor_count; ++i)
        if (monitors[i].native_id == id)
            return monitors[i].value.identifier;
    return 0;
}
static TKPMonitorID presentation_monitor(void) {
    for (size_t i = 0; i < monitor_count; i++)
        if (monitors[i].value.capabilities & kTKPMonitorCapabilityPresentation)
            return monitors[i].value.identifier;
    return 0;
}
static TKPMonitorID primary_monitor(void) {
    TKPMonitorID id = native_monitor(0);
    return id ? id : monitor_count ? monitors[0].value.identifier : 0;
}
static void enqueue_locked(android_message *message) {
    if (!message)
        return;
    if (!running) {
        free(message->text);
        free(message);
        return;
    }
    if (tail && message->kind == message_event && tail->kind == message_event && message->window == tail->window &&
        message->host == tail->host && message->event.type == kTKPEventPointer &&
        tail->event.type == kTKPEventPointer && message->event.u.pointer.pointerId == tail->event.u.pointer.pointerId &&
        message->event.u.pointer.phase == tail->event.u.pointer.phase &&
        (message->event.u.pointer.phase == kTKPPointerMove || message->event.u.pointer.phase == kTKPPointerHover)) {
        tail->event = message->event;
        free(message);
        return;
    }
    if (tail)
        tail->next = message;
    else
        head = message;
    tail = message;
}
static void enqueue(android_message *message) {
    pthread_mutex_lock(&native_lock);
    enqueue_locked(message);
    pthread_mutex_unlock(&native_lock);
    TKPAndroidWake();
}
static android_message *new_message(enum native_message_kind kind, uint64_t window, uint64_t host) {
    android_message *m = calloc(1, sizeof *m);
    if (m) {
        m->kind = kind;
        m->window = window;
        m->host = host;
    }
    return m;
}

/* UI destruction must wait for renderer quiescence, but the PAL thread is
 * never used as the acknowledgement path. No new lease can be acquired once
 * invalidation starts. ANativeWindow's reference belongs to this generation. */
static void invalidate_locked(android_window *w) {
    while (w->invalidating)
        pthread_cond_wait(&native_released, &native_lock);
    w->invalidating = true;
    while (w->software_presentations)
        pthread_cond_wait(&native_released, &native_lock);
    while (w->leases) {
        TKPSurfaceLeaseRef lease = w->leases;
        lease->notifying = true;
        pthread_mutex_unlock(&native_lock);
        lease->invalidate(lease->context, lease);
        pthread_mutex_lock(&native_lock);
        while (!lease->released)
            pthread_cond_wait(&native_released, &native_lock);
        w->leases = lease->next;
        free(lease);
    }
    if (w->surface)
        ANativeWindow_release(w->surface);
    w->surface = NULL;
    w->pixel_width = w->pixel_height = 0;
    w->invalidating = false;
    pthread_cond_broadcast(&native_released);
}
static TKPStatus acquire_surface(TKPWindowRef ref, TKPSurfaceInvalidation callback, void *context,
                                 TKPNativeSurface *surface, TKPSurfaceLeaseRef *out) {
    if (!callback || !surface || surface->size < sizeof *surface || !out)
        return kTKPStatusInvalid;
    TKPSurfaceLeaseRef lease = calloc(1, sizeof *lease);
    if (!lease)
        return kTKPStatusNoMemory;
    pthread_mutex_lock(&native_lock);
    android_window *w = find_window_locked(ref);
    if (!running || !w || !w->surface || w->invalidating || w->software_presentations) {
        pthread_mutex_unlock(&native_lock);
        free(lease);
        return kTKPStatusUnavailable;
    }
    *lease = (struct __TKPSurfaceLease){.window = w, .invalidate = callback, .context = context, .next = w->leases};
    w->leases = lease;
    *surface = (TKPNativeSurface){.size = sizeof *surface,
                                  .kind = kTKPSurfaceAndroid,
                                  .handle = w->surface,
                                  .generation = w->surface_generation,
                                  .pixelWidth = w->pixel_width,
                                  .pixelHeight = w->pixel_height};
    *out = lease;
    pthread_mutex_unlock(&native_lock);
    return kTKPStatusSuccess;
}
static void release_surface(TKPSurfaceLeaseRef lease) {
    if (!lease)
        return;
    pthread_mutex_lock(&native_lock);
    if (lease->notifying) {
        lease->released = true;
        pthread_cond_broadcast(&native_released);
    } else {
        TKPSurfaceLeaseRef *link = &lease->window->leases;
        while (*link && *link != lease)
            link = &(*link)->next;
        if (*link)
            *link = lease->next;
        free(lease);
    }
    pthread_mutex_unlock(&native_lock);
}

JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeBind(JNIEnv *env, jclass type) {
    (*env)->GetJavaVM(env, &java_vm);
    if (java_windows)
        return;
    java_windows = (*env)->NewGlobalRef(env, type);
    java_request = (*env)->GetStaticMethodID(env, type, "request", "(IJJJIIJDDDDI[B)V");
    java_displays =
        (*env)->GetStaticMethodID(env, type, "displayRecords", "()[Lorg/tunki/platform/NativeWindows$DisplayRecord;");
    java_clipboard_copy = (*env)->GetStaticMethodID(env, type, "copyClipboard", "()[B");
    java_clipboard_set = (*env)->GetStaticMethodID(env, type, "setClipboard", "([B)Z");
    java_sensor = (*env)->GetStaticMethodID(env, type, "hasSensor", "(I)Z");
    exception(env);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeDisplaysChanged(JNIEnv *env, jclass type) {
    (void)env;
    (void)type;
    pthread_mutex_lock(&native_lock);
    displays_dirty = true;
    pthread_mutex_unlock(&native_lock);
    TKPAndroidWake();
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeHost(JNIEnv *env, jclass type, jlong id,
                                                                        jlong host) {
    (void)env;
    (void)type;
    pthread_mutex_lock(&native_lock);
    android_window *w = find_id_locked(id);
    if (running && w && (uint64_t)host > w->host_token) {
        ++surface_callbacks;
        invalidate_locked(w);
        w->host_token = host;
        enqueue_locked(new_message(message_surface, id, host));
        --surface_callbacks;
        pthread_cond_broadcast(&native_released);
    }
    pthread_mutex_unlock(&native_lock);
    TKPAndroidWake();
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeSurface(JNIEnv *env, jclass type, jlong id,
                                                                           jlong host, jobject surface, jint width,
                                                                           jint height) {
    (void)type;
    ANativeWindow *native = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    pthread_mutex_lock(&native_lock);
    android_window *w = find_id_locked(id);
    if (running && w && w->host_token == (uint64_t)host) {
        ++surface_callbacks;
        if (w->surface != native || w->pixel_width != (uint32_t)width || w->pixel_height != (uint32_t)height) {
            invalidate_locked(w);
            if (native && width > 0 && height > 0 && !w->retired && running && w->host_token == (uint64_t)host) {
                w->surface = native;
                native = NULL;
                w->surface_generation = ++identity;
                w->pixel_width = width;
                w->pixel_height = height;
            }
            enqueue_locked(new_message(message_surface, id, host));
        }
        --surface_callbacks;
        pthread_cond_broadcast(&native_released);
    }
    pthread_mutex_unlock(&native_lock);
    if (native)
        ANativeWindow_release(native);
    TKPAndroidWake();
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeState(JNIEnv *env, jclass type, jlong id, jlong host,
                                                                         jint display, jdouble x, jdouble y,
                                                                         jdouble width, jdouble height, jdouble scale,
                                                                         jboolean ready, jboolean visible,
                                                                         jboolean focused, jint state) {
    (void)env;
    (void)type;
    android_message *m = new_message(message_state, id, host);
    if (!m)
        return;
    m->display = display;
    m->frame = (TKPRect){{x, y}, {width, height}};
    m->scale = scale;
    m->ready = ready;
    m->visible = visible;
    m->focused = focused;
    m->state = state;
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeComplete(JNIEnv *env, jclass type, jlong id,
                                                                            jlong serial, jint status) {
    (void)env;
    (void)type;
    android_message *m = new_message(message_completion, id, 0);
    if (!m)
        return;
    m->serial = serial;
    m->status = status;
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeEvent(JNIEnv *env, jclass type, jlong id, jlong host,
                                                                         jint event) {
    (void)env;
    (void)type;
    android_message *m = new_message(message_event, id, host);
    if (!m)
        return;
    m->event.type = event;
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativePointer(JNIEnv *env, jclass type, jlong id,
                                                                           jlong host, jint kind, jint phase,
                                                                           jint pointer, jint buttons, jdouble x,
                                                                           jdouble y, jdouble pressure,
                                                                           jint modifiers) {
    (void)env;
    (void)type;
    android_message *m = new_message(message_event, id, host);
    if (!m)
        return;
    m->event.type = kTKPEventPointer;
    m->event.modifiers = modifiers;
    m->event.u.pointer = (typeof(m->event.u.pointer)){.phase = phase,
                                                      .location = {x, y},
                                                      .pointerId = pointer,
                                                      .kind = kind,
                                                      .buttons = buttons,
                                                      .pressure = pressure};
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeScroll(JNIEnv *env, jclass type, jlong id,
                                                                          jlong host, jdouble x, jdouble y, jdouble dx,
                                                                          jdouble dy, jboolean precise, jint modifiers,
                                                                          jboolean relative) {
    (void)env;
    (void)type;
    android_message *m = new_message(message_event, id, host);
    if (!m)
        return;
    m->event.modifiers = modifiers;
    if (relative) {
        m->event.type = kTKPEventPointerDelta;
        m->event.u.pointerDelta.dx = dx;
        m->event.u.pointerDelta.dy = dy;
    } else {
        m->event.type = kTKPEventScroll;
        m->event.u.scroll = (typeof(m->event.u.scroll)){{x, y}, dx, dy, precise};
    }
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeKey(JNIEnv *env, jclass type, jlong id, jlong host,
                                                                       jint usage, jboolean down, jboolean repeat,
                                                                       jint modifiers, jbyteArray bytes) {
    (void)type;
    android_message *m = new_message(message_event, id, host);
    if (!m)
        return;
    m->text = copy_bytes(env, bytes);
    m->event.type = kTKPEventKey;
    m->event.modifiers = modifiers;
    m->event.u.key = (typeof(m->event.u.key)){.keyCode = usage, .down = down, .repeat = repeat, .characters = m->text};
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeText(JNIEnv *env, jclass type, jlong id, jlong host,
                                                                        jbyteArray bytes, jint start, jint length,
                                                                        jboolean composing) {
    (void)type;
    android_message *m = new_message(message_event, id, host);
    if (!m)
        return;
    m->text = copy_bytes(env, bytes);
    if (!m->text) {
        free(m);
        return;
    }
    if (composing) {
        m->event.type = kTKPEventTextComposition;
        m->event.u.composition = (typeof(m->event.u.composition)){m->text, start, length};
    } else {
        m->event.type = kTKPEventText;
        m->event.u.text.text = m->text;
    }
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeDrag(JNIEnv *env, jclass type, jlong id, jlong host,
                                                                        jint phase, jdouble x, jdouble y,
                                                                        jbyteArray text) {
    (void)type;
    android_message *m = new_message(message_event, id, host);
    if (!m)
        return;
    m->text = copy_bytes(env, text);
    m->event.type = kTKPEventDrag;
    m->event.u.drag =
        (typeof(m->event.u.drag)){.phase = phase, .location = {x, y}, .operations = kTKPDragOperationCopy};
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeApplication(JNIEnv *env, jclass type, jint event,
                                                                               jboolean value) {
    (void)env;
    (void)type;
    android_message *m = new_message(message_event, 0, 0);
    if (!m)
        return;
    m->event.type = event;
    if (event == kTKPEventApplicationActive)
        m->event.u.active.active = value;
    else if (event == kTKPEventApplicationBackground)
        m->event.u.background.background = value;
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeGamepad(JNIEnv *env, jclass type, jlong generation,
                                                                           jlong id, jbyteArray name,
                                                                           jboolean connected) {
    (void)type;
    android_message *m = new_message(message_gamepad, id, 0);
    if (!m)
        return;
    m->input_generation = generation;
    m->connected = connected;
    m->text = copy_bytes(env, name);
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeGamepadState(JNIEnv *env, jclass type,
                                                                                jlong generation, jlong id,
                                                                                jint buttons, jdouble lx, jdouble ly,
                                                                                jdouble rx, jdouble ry, jdouble lt,
                                                                                jdouble rt) {
    (void)env;
    (void)type;
    android_message *m = new_message(message_gamepad_state, id, 0);
    if (!m)
        return;
    m->input_generation = generation;
    m->gamepad = (TKPGamepadState){sizeof(TKPGamepadState), buttons, lx, ly, rx, ry, lt, rt};
    enqueue(m);
}
JNIEXPORT void JNICALL Java_org_tunki_platform_NativeWindows_nativeSensor(JNIEnv *env, jclass type, jlong generation,
                                                                          jint kind, jdouble timestamp, jdouble x,
                                                                          jdouble y, jdouble z) {
    (void)env;
    (void)type;
    android_message *m = new_message(message_sensor, 0, 0);
    if (!m)
        return;
    m->input_generation = generation;
    m->sensor = (TKPSensorReading){sizeof(TKPSensorReading), kind, timestamp, x, y, z};
    enqueue(m);
}

/* Java owns the native Activity/View/Presentation operations and posts them
 * to the main Looper. This call only enqueues an operation, never waits for UI. */
static TKPStatus request(int operation, uint64_t window, uint64_t scene, uint64_t serial, int display, int role,
                         uint64_t parent, TKPRect frame, int flags, const char *title) {
    JNIEnv *env = environment();
    if (!env || !java_windows || !java_request)
        return kTKPStatusUnavailable;
    jbyteArray bytes = java_bytes(env, title);
    if (title && !bytes) {
        exception(env);
        return kTKPStatusNoMemory;
    }
    (*env)->CallStaticVoidMethod(env, java_windows, java_request, (jint)operation, (jlong)window, (jlong)scene,
                                 (jlong)serial, (jint)display, (jint)role, (jlong)parent, (jdouble)frame.origin.x,
                                 (jdouble)frame.origin.y, (jdouble)frame.size.width, (jdouble)frame.size.height,
                                 (jint)flags, bytes);
    if (bytes)
        (*env)->DeleteLocalRef(env, bytes);
    return exception(env) ? kTKPStatusUnavailable : kTKPStatusSuccess;
}
static TKPStatus simple_request(android_window *w, int op, TKPRect frame, int flags, const char *title) {
    return request(op, w->id, w->scene->id, 0, -1, w->role, w->parent, frame, flags, title);
}

static void dispose_monitors(android_monitor *records, size_t count) {
    for (size_t i = 0; i < count; i++) {
        free((void *)records[i].value.name);
        free((void *)records[i].value.modes);
        free(records[i].native_modes);
    }
    free(records);
}
static void destroy_snapshot(const TKPMonitorSnapshot *snapshot) {
    if (!snapshot)
        return;
    for (size_t i = 0; i < snapshot->count; i++) {
        free((void *)snapshot->monitors[i].name);
        free((void *)snapshot->monitors[i].modes);
    }
    free((void *)snapshot->monitors);
    free((void *)snapshot);
}
static TKPStatus copy_snapshot(const TKPMonitorSnapshot **out) {
    if (!out)
        return kTKPStatusInvalid;
    if (!running)
        return kTKPStatusUnavailable;
    TKPMonitorSnapshot *s = calloc(1, sizeof *s);
    if (!s)
        return kTKPStatusNoMemory;
    TKPMonitorInfo *entries = calloc(monitor_count, sizeof *entries);
    if (monitor_count && !entries) {
        free(s);
        return kTKPStatusNoMemory;
    }
    *s = (TKPMonitorSnapshot){.size = sizeof *s, .revision = revision, .monitors = entries, .count = monitor_count};
    for (size_t i = 0; i < monitor_count; i++) {
        TKPMonitorInfo *src = &monitors[i].value;
        entries[i] = *src;
        entries[i].name = src->name ? strdup(src->name) : NULL;
        TKPMonitorMode *m = src->modeCount ? malloc(src->modeCount * sizeof *m) : NULL;
        entries[i].modes = m;
        if ((src->name && !entries[i].name) || (src->modeCount && !m)) {
            destroy_snapshot(s);
            return kTKPStatusNoMemory;
        }
        if (m)
            memcpy(m, src->modes, src->modeCount * sizeof *m);
        s->capabilities |= src->capabilities;
    }
    *out = s;
    return kTKPStatusSuccess;
}
static TKPStatus read_displays(android_monitor **out, size_t *count) {
    JNIEnv *env = environment();
    if (!env || !java_displays)
        return kTKPStatusUnavailable;
    jobjectArray records = (*env)->CallStaticObjectMethod(env, java_windows, java_displays);
    if (exception(env) || !records)
        return kTKPStatusUnavailable;
    jsize n = (*env)->GetArrayLength(env, records);
    android_monitor *result = calloc((size_t)n, sizeof *result);
    if (n && !result) {
        (*env)->DeleteLocalRef(env, records);
        return kTKPStatusNoMemory;
    }
    bool ok = true;
    for (jsize i = 0; i < n && ok; i++) {
        jobject row = (*env)->GetObjectArrayElement(env, records, i);
        jclass cls = (*env)->GetObjectClass(env, row);
#define FIELD(name, sig) (*env)->GetFieldID(env, cls, name, sig)
#define INT(name) (*env)->GetIntField(env, row, FIELD(name, "I"))
#define BOOL(name) (*env)->GetBooleanField(env, row, FIELD(name, "Z"))
        android_monitor *m = &result[i];
        TKPMonitorInfo *v = &m->value;
        m->native_id = INT("id");
        m->connection = (*env)->GetLongField(env, row, FIELD("connection", "J"));
        jbyteArray name = (*env)->GetObjectField(env, row, FIELD("name", "[B"));
        v->name = copy_bytes(env, name);
        if (name)
            (*env)->DeleteLocalRef(env, name);
        int width = INT("width"), height = INT("height");
        v->size = sizeof *v;
        v->scale = (*env)->GetFloatField(env, row, FIELD("density", "F"));
        v->rotation = INT("rotation");
        v->primary = m->native_id == 0;
        v->enabled = true;
        v->kind = v->primary ? kTKPMonitorKindBuiltIn : kTKPMonitorKindUnknown;
        v->fields = kTKPMonitorFieldPrimary | kTKPMonitorFieldEnabled | kTKPMonitorFieldRotation;
        if (width > 0 && height > 0) {
            v->pixelWidth = width;
            v->pixelHeight = height;
            v->fields |= kTKPMonitorFieldPixels;
        }
        if (v->scale > 0) {
            v->fields |= kTKPMonitorFieldScale;
            if (width > 0 && height > 0) {
                v->fields |= kTKPMonitorFieldBounds;
                v->bounds.size = (TKPSize){width / v->scale, height / v->scale};
            }
        }
        if (BOOL("interactive"))
            v->capabilities |= kTKPMonitorCapabilityInteractive;
        if (BOOL("presentation"))
            v->capabilities |= kTKPMonitorCapabilityPresentation;
        jintArray modes = (*env)->GetObjectField(env, row, FIELD("modes", "[I"));
        jfloatArray rates = (*env)->GetObjectField(env, row, FIELD("rates", "[F"));
        int current = INT("currentMode");
        jsize modes_count = rates ? (*env)->GetArrayLength(env, rates) : 0;
        if (modes_count > 0 && modes && (*env)->GetArrayLength(env, modes) == 3 * modes_count) {
            v->modeCount = modes_count;
            TKPMonitorMode *entries = calloc((size_t)modes_count, sizeof *entries);
            m->native_modes = calloc((size_t)modes_count, sizeof *m->native_modes);
            v->modes = entries;
            if (!entries || !m->native_modes)
                ok = false;
            else
                for (jsize j = 0; j < modes_count; ++j) {
                    jint raw[3];
                    jfloat rate;
                    (*env)->GetIntArrayRegion(env, modes, j * 3, 3, raw);
                    (*env)->GetFloatArrayRegion(env, rates, j, 1, &rate);
                    entries[j] = (TKPMonitorMode){
                        .size = sizeof *entries, .width = raw[1], .height = raw[2], .refreshRate = rate};
                    m->native_modes[j] = raw[0];
                    if (raw[0] == current) {
                        v->currentMode = j + 1;
                        v->refreshRate = rate;
                        if (rate > 0)
                            v->fields |= kTKPMonitorFieldRefresh;
                    }
                }
            v->capabilities |= kTKPMonitorCapabilityModes | kTKPMonitorCapabilityWindowPreference;
        }
        if (modes)
            (*env)->DeleteLocalRef(env, modes);
        if (rates)
            (*env)->DeleteLocalRef(env, rates);
        (*env)->DeleteLocalRef(env, cls);
        (*env)->DeleteLocalRef(env, row);
#undef FIELD
#undef INT
#undef BOOL
        if (exception(env))
            ok = false;
    }
    (*env)->DeleteLocalRef(env, records);
    if (!ok) {
        dispose_monitors(result, n);
        return kTKPStatusNoMemory;
    }
    *out = result;
    *count = n;
    return kTKPStatusSuccess;
}
static bool monitor_same(android_monitor *a, android_monitor *b) {
    TKPMonitorInfo *x = &a->value, *y = &b->value;
    if (a->connection != b->connection || a->native_id != b->native_id || x->fields != y->fields ||
        x->capabilities != y->capabilities || x->pixelWidth != y->pixelWidth || x->pixelHeight != y->pixelHeight ||
        x->scale != y->scale || x->rotation != y->rotation || x->refreshRate != y->refreshRate ||
        x->modeCount != y->modeCount || strcmp(x->name ? x->name : "", y->name ? y->name : ""))
        return false;
    for (size_t i = 0; i < x->modeCount; i++)
        if (a->native_modes[i] != b->native_modes[i] || x->modes[i].width != y->modes[i].width ||
            x->modes[i].height != y->modes[i].height || x->modes[i].refreshRate != y->modes[i].refreshRate ||
            (x->currentMode == x->modes[i].identifier) != (y->currentMode == i + 1))
            return false;
    return true;
}
static bool refresh_monitors(void) {
    android_monitor *updated = NULL;
    size_t count = 0;
    if (read_displays(&updated, &count) != kTKPStatusSuccess)
        return false;
    bool changed = count != monitor_count || !revision;
    for (size_t i = 0; i < count; i++) {
        for (size_t j = 0; j < monitor_count; j++)
            if (monitors[j].connection == updated[i].connection && monitors[j].native_id == updated[i].native_id) {
                updated[i].value.identifier = monitors[j].value.identifier;
                break;
            }
        if (i >= monitor_count || !monitor_same(&monitors[i], &updated[i]))
            changed = true;
    }
    if (!changed) {
        dispose_monitors(updated, count);
        return false;
    }
    pthread_mutex_lock(&native_lock);
    for (size_t i = 0; i < count; i++) {
        TKPMonitorInfo *v = &updated[i].value;
        if (!v->identifier)
            v->identifier = ++identity;
        size_t current = v->currentMode;
        v->currentMode = 0;
        for (size_t j = 0; j < v->modeCount; j++) {
            TKPMonitorMode *mode = (TKPMonitorMode *)&v->modes[j];
            mode->identifier = ++identity;
            if (j + 1 == current)
                v->currentMode = mode->identifier;
        }
    }
    revision = ++identity;
    pthread_mutex_unlock(&native_lock);
    dispose_monitors(monitors, monitor_count);
    monitors = updated;
    monitor_count = count;
    return true;
}

typedef struct monitor_task {
    uint64_t id, revision;
    TKPMonitorResult result;
    TKPMonitorCompletion complete;
    void *context;
    struct monitor_task *next;
} monitor_task;
static monitor_task *monitor_tasks;
static TKPStatus configure_monitor(uint64_t id, const TKPMonitorRequest *r, TKPMonitorCompletion complete,
                                   void *context) {
    if (!running || !r || r->size < sizeof *r || !complete || (unsigned)r->operation > kTKPMonitorOperationRollback ||
        (r->configurationCount && !r->configurations) || !isfinite(r->confirmationDuration) ||
        r->confirmationDuration < 0)
        return kTKPStatusInvalid;
    bool terminal = r->operation == kTKPMonitorOperationConfirm || r->operation == kTKPMonitorOperationRollback;
    if (terminal ? (!r->transaction || r->configurationCount) : r->transaction != 0)
        return kTKPStatusInvalid;
    for (monitor_task *t = monitor_tasks; t; t = t->next)
        if (t->id == id)
            return kTKPStatusInvalid;
    bool stale = r->revision != revision;
    const uint32_t changes = kTKPMonitorCapabilityConfigureMode | kTKPMonitorCapabilityConfigurePosition |
                             kTKPMonitorCapabilityConfigureScale | kTKPMonitorCapabilityConfigureRotation |
                             kTKPMonitorCapabilityConfigurePrimary | kTKPMonitorCapabilityConfigureEnabled |
                             kTKPMonitorCapabilityConfigureMirror;
    for (size_t i = 0; i < r->configurationCount; i++) {
        const TKPMonitorConfiguration *c = &r->configurations[i];
        if (c->size < sizeof *c || !c->monitor || !c->changes || (c->changes & ~changes) ||
            ((c->changes & kTKPMonitorCapabilityConfigurePosition) &&
             (!isfinite(c->position.x) || !isfinite(c->position.y))) ||
            ((c->changes & kTKPMonitorCapabilityConfigureScale) && (!isfinite(c->scale) || c->scale <= 0)) ||
            ((c->changes & kTKPMonitorCapabilityConfigureRotation) && (unsigned)c->rotation > kTKPMonitorRotationFlipped270) ||
            ((c->changes & kTKPMonitorCapabilityConfigureMirror) && c->monitor == c->mirrorSource))
            return kTKPStatusInvalid;
        for (size_t j = 0; j < i; ++j)
            if (r->configurations[j].monitor == c->monitor) return kTKPStatusInvalid;
        if ((c->changes & kTKPMonitorCapabilityConfigureMirror) && c->mirrorSource && !find_monitor(c->mirrorSource))
            stale = true;
        android_monitor *m = find_monitor(c->monitor);
        if (!m)
            stale = true;
        if (m && (c->changes & kTKPMonitorCapabilityConfigureMode)) {
            bool found = false;
            for (size_t j = 0; j < m->value.modeCount; j++)
                if (m->value.modes[j].identifier == c->mode)
                    found = true;
            if (!found)
                stale = true;
        }
    }
    monitor_task *t = calloc(1, sizeof *t);
    if (!t)
        return kTKPStatusNoMemory;
    *t = (monitor_task){.id = id,
                        .revision = r->revision,
                        .result = stale ? kTKPMonitorResultStale
                                  : r->operation == kTKPMonitorOperationValidate && !r->configurationCount
                                      ? kTKPMonitorResultSuccess
                                      : kTKPMonitorResultUnsupported,
                        .complete = complete,
                        .context = context};
    monitor_task **link = &monitor_tasks;
    while (*link)
        link = &(*link)->next;
    *link = t;
    TKPAndroidWake();
    return kTKPStatusSuccess;
}
static void cancel_monitor(uint64_t id) {
    for (monitor_task *t = monitor_tasks; t; t = t->next)
        if (t->id == id)
            t->result = kTKPMonitorResultCanceled;
}
static const TKPMonitorsInterface monitor_table = {sizeof(TKPMonitorsInterface),
                                                   kTKPMonitorsVersion,
                                                   copy_snapshot,
                                                   destroy_snapshot,
                                                   configure_monitor,
                                                   cancel_monitor};

static TKPSceneCapabilities scene_capabilities(void) {
    return kTKPSceneCapabilityInteractive | kTKPSceneCapabilityPresentation | kTKPSceneCapabilityMultipleWindows |
           kTKPSceneCapabilityReassign | kTKPSceneCapabilityActivate;
}
static TKPSceneCapabilities role_capabilities(TKPSceneRole role) {
    return scene_capabilities() &
           ~(role == kTKPSceneRolePresentation ? (kTKPSceneCapabilityInteractive | kTKPSceneCapabilityActivate)
                                               : kTKPSceneCapabilityPresentation);
}
static TKPSceneRef allocate_scene(TKPSceneRole role, TKPMonitorID preferred, const char *restoration) {
    TKPSceneRef s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    if (restoration && !(s->restoration = strdup(restoration))) {
        free(s);
        return NULL;
    }
    pthread_mutex_lock(&native_lock);
    s->id = ++identity;
    pthread_mutex_unlock(&native_lock);
    s->role = role;
    s->preferred = preferred;
    s->state = kTKPSceneStateConnecting;
    s->next = scenes;
    scenes = s;
    return s;
}
static TKPStatus info_scene(TKPSceneRef s, TKPSceneInfo *out) {
    if (!known_scene(s) || !out || out->size < sizeof *out)
        return kTKPStatusInvalid;
    size_t count = 0;
    for (android_window *w = windows; w; w = w->next)
        if (!w->retired && w->scene == s)
            ++count;
    *out = (TKPSceneInfo){.size = sizeof *out,
                          .identifier = s->id,
                          .role = s->role,
                          .state = s->state,
                          .capabilities = role_capabilities(s->role),
                          .preferredMonitor = s->preferred,
                          .actualMonitor = s->actual,
                          .windowCount = count,
                          .restorationIdentifier = s->restoration};
    return kTKPStatusSuccess;
}
static TKPStatus info_window(TKPWindowRef ref, TKPWindowInfo *out) {
    if (!out || out->size < sizeof *out)
        return kTKPStatusInvalid;
    pthread_mutex_lock(&native_lock);
    android_window *w = find_window_locked(ref);
    if (!w) {
        pthread_mutex_unlock(&native_lock);
        return kTKPStatusInvalid;
    }
    TKPWindowCapabilities caps =
        kTKPWindowCapabilityNativeSurface | kTKPWindowCapabilitySoftwarePresentation | kTKPWindowCapabilityResize;
    if (!w->parent)
        caps |= kTKPWindowCapabilityIndependent;
    if (w->scene->role == kTKPSceneRoleInteractive)
        caps |= kTKPWindowCapabilityInput;
    if (w->scene->role == kTKPSceneRolePresentation || !w->parent)
        caps |= kTKPWindowCapabilityMoveMonitor;
    if (w->parent || w->scene->role == kTKPSceneRolePresentation)
        caps |= kTKPWindowCapabilityPosition;
    if (w->actual)
        caps |= kTKPWindowCapabilityModePreference;
    *out = (TKPWindowInfo){.size = sizeof *out,
                           .identifier = w->id,
                           .scene = w->scene,
                           .preferredMonitor = w->preferred,
                           .actualMonitor = w->actual,
                           .capabilities = caps,
                           .surfaceGeneration = w->surface_generation,
                           .surfaceState = w->invalidating ? kTKPSurfaceStateInvalidating
                                           : w->surface    ? kTKPSurfaceStateReady
                                                           : kTKPSurfaceStateUnavailable,
                           .ready = w->ready};
    pthread_mutex_unlock(&native_lock);
    return kTKPStatusSuccess;
}
static void report_scene(TKPSceneRef scene) {
    TKPSceneInfo info = {.size = sizeof info};
    if (scene_handler.changed && info_scene(scene, &info) == kTKPStatusSuccess)
        scene_handler.changed(scene_handler.context, scene, &info);
}
static void report_window(android_window *w) {
    TKPWindowInfo info = {.size = sizeof info};
    if (window_handler.changed && info_window(w->ref, &info) == kTKPStatusSuccess)
        window_handler.changed(window_handler.context, w->ref, &info);
}
static void reconcile_scene(TKPSceneRef s) {
    if (!known_scene(s) || s->closing || s->state == kTKPSceneStateConnecting || s->state == kTKPSceneStateDetached)
        return;
    TKPMonitorID actual = 0, focus = 0;
    bool any = false, mixed = false, visible = false, active = false;
    for (android_window *w = windows; w; w = w->next)
        if (!w->retired && w->scene == s && w->ready) {
            if (!any)
                actual = w->actual;
            else if (actual != w->actual)
                mixed = true;
            any = true;
            visible |= w->visible;
            if (s->role == kTKPSceneRoleInteractive && w->focused) {
                active = true;
                focus = w->actual;
            }
        }
    if (active)
        actual = focus;
    else if (mixed)
        actual = 0;
    else if (!any)
        actual = find_monitor(s->preferred)            ? s->preferred
                 : s->role == kTKPSceneRoleInteractive ? primary_monitor()
                                                       : s->actual;
    TKPSceneState state = active            ? kTKPSceneStateActive
                          : any && !visible ? kTKPSceneStateBackground
                                            : kTKPSceneStateInactive;
    if (s->state != state || s->actual != actual) {
        s->state = state;
        s->actual = actual;
        report_scene(s);
    }
}
static TKPStatus start_scenes(const TKPSceneHandler *handler) {
    if (!running || !handler || handler->size < sizeof *handler || !handler->finished || scene_handler.finished)
        return kTKPStatusInvalid;
    scene_handler = *handler;
    ++scene_subscription;
    return kTKPStatusSuccess;
}
static void stop_scenes(void) {
    scene_handler = (TKPSceneHandler){0};
    ++scene_subscription;
}
static TKPSceneRef get_default_scene(void) {
    return running ? default_scene : NULL;
}
static TKPStatus enumerate_scenes(bool (*visit)(void *, TKPSceneRef, const TKPSceneInfo *), void *context) {
    if (!running || !visit)
        return kTKPStatusInvalid;
    for (TKPSceneRef s = scenes; s; s = s->next) {
        TKPSceneInfo info = {.size = sizeof info};
        if (info_scene(s, &info) == kTKPStatusSuccess && !visit(context, s, &info))
            break;
    }
    return kTKPStatusSuccess;
}
static TKPStatus enumerate_windows(TKPSceneRef s, bool (*visit)(void *, TKPWindowRef), void *context) {
    if (!known_scene(s) || !visit)
        return kTKPStatusInvalid;
    for (android_window *w = windows; w; w = w->next)
        if (!w->retired && w->scene == s && !visit(context, w->ref))
            break;
    return kTKPStatusSuccess;
}
static bool scene_request_pending(uint64_t id) {
    for (TKPSceneRef s = scenes; s; s = s->next)
        if (s->pending && s->subscription == scene_subscription && s->request == id)
            return true;
    return false;
}
static bool window_request_pending(uint64_t id) {
    for (android_window *w = windows; w; w = w->next)
        if (!w->retired && w->pending && w->notify_completion && w->subscription == window_subscription &&
            w->request == id)
            return true;
    return false;
}

typedef enum scene_action { create_scene, destroy_scene, assign_scene, activate_scene } scene_action;
typedef struct scene_task {
    scene_action action;
    TKPSceneRef scene;
    TKPMonitorID target;
    uint64_t request, subscription;
    struct scene_task *next;
} scene_task;
static scene_task *scene_tasks;
static TKPStatus enqueue_scene(scene_action action, TKPSceneRef s, TKPMonitorID target, uint64_t id) {
    if (!scene_handler.finished || scene_request_pending(id) || s->pending)
        return kTKPStatusInvalid;
    scene_task *t = calloc(1, sizeof *t);
    if (!t)
        return kTKPStatusNoMemory;
    *t =
        (scene_task){.action = action, .scene = s, .target = target, .request = id, .subscription = scene_subscription};
    s->pending = 1;
    s->request = id;
    s->subscription = scene_subscription;
    scene_task **link = &scene_tasks;
    while (*link)
        link = &(*link)->next;
    *link = t;
    TKPAndroidWake();
    return kTKPStatusSuccess;
}
static TKPStatus create_scene_request(uint64_t id, const TKPSceneConfiguration *c, TKPSceneRef *out) {
    if (!running || !c || c->size < sizeof *c || !out || (unsigned)c->role > kTKPSceneRolePresentation ||
        !scene_handler.finished)
        return kTKPStatusInvalid;
    if (c->monitor && !find_monitor(c->monitor))
        return kTKPStatusStale;
    TKPSceneRef s = allocate_scene(c->role, c->monitor, c->restorationIdentifier);
    if (!s)
        return kTKPStatusNoMemory;
    TKPStatus status = enqueue_scene(create_scene, s, c->monitor, id);
    if (status != kTKPStatusSuccess) {
        scenes = s->next;
        free(s->restoration);
        free(s);
        return status;
    }
    *out = s;
    return kTKPStatusSuccess;
}
static TKPStatus destroy_scene_request(uint64_t id, TKPSceneRef s) {
    if (!known_scene(s) || s == default_scene || s->closing)
        return kTKPStatusInvalid;
    TKPStatus status = enqueue_scene(destroy_scene, s, 0, id);
    if (status == kTKPStatusSuccess)
        s->closing = true;
    return status;
}
static TKPStatus assign_scene_request(uint64_t id, TKPSceneRef s, TKPMonitorID target) {
    if (!known_scene(s) || s->closing)
        return kTKPStatusInvalid;
    if (target && !find_monitor(target))
        return kTKPStatusStale;
    return enqueue_scene(assign_scene, s, target, id);
}
static TKPStatus activate_scene_request(uint64_t id, TKPSceneRef s) {
    if (!known_scene(s) || s->closing)
        return kTKPStatusInvalid;
    if (s->role == kTKPSceneRolePresentation)
        return kTKPStatusUnsupported;
    return enqueue_scene(activate_scene, s, 0, id);
}
static const TKPScenesInterface scene_table = {.size = sizeof(TKPScenesInterface),
                                               .version = kTKPScenesVersion,
                                               .start = start_scenes,
                                               .stop = stop_scenes,
                                               .capabilities = scene_capabilities,
                                               .defaultScene = get_default_scene,
                                               .create = create_scene_request,
                                               .destroy = destroy_scene_request,
                                               .assignMonitor = assign_scene_request,
                                               .activate = activate_scene_request,
                                               .info = info_scene,
                                               .enumerate = enumerate_scenes,
                                               .enumerateWindows = enumerate_windows};

static void finish_scene(TKPSceneRef s, TKPStatus result) {
    uint64_t generation = session;
    uint64_t id = s->request, subscription = s->subscription;
    s->pending = 0;
    report_scene(s);
    if (running && session == generation && scene_handler.finished && subscription == scene_subscription)
        scene_handler.finished(scene_handler.context, id, s, result);
}
static void finish_window(android_window *w, TKPStatus result) {
    uint64_t generation = session;
    uint64_t id = w->request, subscription = w->subscription;
    bool notify = w->notify_completion, scene_pending = w->scene_pending;
    TKPSceneRef s = w->scene;
    w->pending = w->scene_pending = w->notify_completion = false;
    report_window(w);
    if (!running || session != generation)
        return;
    reconcile_scene(s);
    if (!running || session != generation)
        return;
    if (notify && window_handler.finished && subscription == window_subscription)
        window_handler.finished(window_handler.context, id, w->ref, result);
    if (running && session == generation && scene_pending && s->pending) {
        if (result != kTKPStatusSuccess)
            s->result = result;
        if (!--s->pending)
            finish_scene(s, s->result);
    }
}
static TKPStatus launch_window(android_window *w, int operation, TKPMonitorID target, bool notify, uint64_t id,
                               bool scene_pending) {
    if (w->pending)
        return kTKPStatusInvalid;
    if (w->scene->role == kTKPSceneRolePresentation && w->scene->target && target != w->scene->target)
        return kTKPStatusUnsupported;
    android_monitor *m = find_monitor(target);
    if (target && !m)
        return kTKPStatusStale;
    if (m && w->scene->role == kTKPSceneRoleInteractive && !(m->value.capabilities & kTKPMonitorCapabilityInteractive))
        return kTKPStatusPermissionDenied;
    if (m && w->scene->role == kTKPSceneRolePresentation &&
        !(m->value.capabilities & kTKPMonitorCapabilityPresentation))
        return kTKPStatusUnsupported;
    pthread_mutex_lock(&native_lock);
    w->serial = ++identity;
    pthread_mutex_unlock(&native_lock);
    w->request = id;
    w->subscription = window_subscription;
    w->pending = true;
    w->notify_completion = notify;
    w->scene_pending = scene_pending;
    int flags = (w->resizable ? 1 : 0) | (w->borderless ? 2 : 0) | (w->requested_visible ? 4 : 0) |
                (w->scene->role == kTKPSceneRolePresentation ? 8 : 0);
    TKPStatus status = request(operation, w->id, w->scene->id, w->serial, m ? m->native_id : -1, w->role, w->parent,
                               w->frame, flags, w->title);
    if (status != kTKPStatusSuccess) {
        w->pending = w->scene_pending = w->notify_completion = false;
    }
    return status;
}
static TKPStatus allocate_window(const TKPSceneWindowConfiguration *c, TKPWindowRef *out, android_window **record) {
    if (!running || !c || c->size < sizeof *c || c->window.size < sizeof c->window || !out ||
        (unsigned)c->role > kTKPWindowRoleUtility || !(c->window.frame.size.width > 0) ||
        !(c->window.frame.size.height > 0) || !isfinite(c->window.frame.size.width) ||
        !isfinite(c->window.frame.size.height) || !isfinite(c->window.frame.origin.x) ||
        !isfinite(c->window.frame.origin.y))
        return kTKPStatusInvalid;
    TKPSceneRef s = c->scene ? c->scene : default_scene;
    if (!known_scene(s) || s->closing)
        return kTKPStatusInvalid;
    if (c->monitor && !find_monitor(c->monitor))
        return kTKPStatusStale;
    android_window *parent = c->parent ? find_window(c->parent) : NULL;
    if (c->parent && (!parent || parent->scene != s))
        return kTKPStatusInvalid;
    if ((c->role == kTKPWindowRoleDialog || c->role == kTKPWindowRolePopup) && !parent)
        return kTKPStatusInvalid;
    android_window *w = calloc(1, sizeof *w);
    if (!w)
        return kTKPStatusNoMemory;
    w->title = strdup(c->window.title ? c->window.title : "");
    if (!w->title) {
        free(w);
        return kTKPStatusNoMemory;
    }
    TKPStatus status = core->windowCreate(&c->window, &w->ref);
    if (status != kTKPStatusSuccess) {
        free(w->title);
        free(w);
        return status;
    }
    w->scene = s;
    w->role = c->role;
    w->parent = parent ? parent->id : 0;
    w->preferred = c->monitor;
    w->frame = c->window.frame;
    if (c->role == kTKPWindowRolePopup)
        w->frame.origin = (TKPPoint){c->anchor.origin.x, c->anchor.origin.y + c->anchor.size.height};
    w->resizable = c->window.resizable;
    w->borderless = c->window.borderless;
    w->requested_visible = true;
    w->scale = 1;
    pthread_mutex_lock(&native_lock);
    w->id = ++identity;
    w->next = windows;
    windows = w;
    pthread_mutex_unlock(&native_lock);
    *out = w->ref;
    *record = w;
    return kTKPStatusSuccess;
}
static void destroy_window(TKPWindowRef ref) {
    android_window *w = find_window(ref);
    if (!w)
        return;
    for (android_window *child = windows; child; child = child->next)
        if (!child->retired && child->parent == w->id)
            destroy_window(child->ref);
    if (w->pending) {
        android_message *m = new_message(message_completion, w->id, 0);
        if (m) {
            m->serial = w->serial;
            m->status = kTKPStatusCanceled;
            enqueue(m);
        }
    }
    pthread_mutex_lock(&native_lock);
    w->retired = true;
    invalidate_locked(w);
    pthread_mutex_unlock(&native_lock);
    (void)simple_request(w, native_destroy, (TKPRect){0}, 0, NULL);
    core->windowDestroy(ref);
    reconcile_scene(w->scene);
}
static TKPStatus create_scene_window(uint64_t id, const TKPSceneWindowConfiguration *c, TKPWindowRef *out) {
    if (!window_handler.finished || window_request_pending(id))
        return kTKPStatusInvalid;
    android_window *w;
    TKPWindowRef ref;
    TKPStatus status = allocate_window(c, &ref, &w);
    if (status != kTKPStatusSuccess)
        return status;
    if (w->scene->role == kTKPSceneRolePresentation &&
        (w->scene->state == kTKPSceneStateDetached || (!w->scene->preferred && !presentation_monitor()))) {
        android_message *m = new_message(message_completion, w->id, 0);
        if (!m) {
            destroy_window(ref);
            return kTKPStatusNoMemory;
        }
        pthread_mutex_lock(&native_lock);
        w->serial = ++identity;
        pthread_mutex_unlock(&native_lock);
        w->pending = true;
        w->notify_completion = true;
        w->subscription = window_subscription;
        w->request = id;
        m->serial = w->serial;
        m->status = kTKPStatusSuccess;
        enqueue(m);
    } else {
        TKPMonitorID target = w->preferred                                  ? w->preferred
                              : w->scene->preferred                         ? w->scene->preferred
                              : w->scene->role == kTKPSceneRolePresentation ? presentation_monitor()
                                                                            : primary_monitor();
        status = launch_window(w, native_create, target, true, id, false);
        if (status != kTKPStatusSuccess) {
            destroy_window(ref);
            return status;
        }
    }
    *out = ref;
    return kTKPStatusSuccess;
}
static TKPStatus legacy_create(const TKPWindowConfig *c, TKPWindowRef *out) {
    if (!c || c->size < sizeof *c || !out)
        return kTKPStatusInvalid;
    TKPSceneWindowConfiguration config = {
        .size = sizeof config, .window = *c, .scene = default_scene, .role = kTKPWindowRoleNormal};
    android_window *w;
    TKPWindowRef ref;
    TKPStatus status = allocate_window(&config, &ref, &w);
    if (status != kTKPStatusSuccess)
        return status;
    status = launch_window(w, native_create, primary_monitor(), false, 0, false);
    if (status != kTKPStatusSuccess) {
        destroy_window(ref);
        return status;
    }
    *out = ref;
    return kTKPStatusSuccess;
}
static TKPStatus assign_window(uint64_t id, TKPWindowRef ref, TKPMonitorID target) {
    android_window *w = find_window(ref);
    if (!w || !window_handler.finished || window_request_pending(id) || w->scene->closing)
        return kTKPStatusInvalid;
    if (target && !find_monitor(target))
        return kTKPStatusStale;
    if (w->scene->role == kTKPSceneRolePresentation && target && target != w->scene->target)
        return kTKPStatusUnsupported;
    w->preferred = target;
    return launch_window(w, native_assign,
                         target                ? target
                         : w->scene->preferred ? w->scene->preferred
                                               : primary_monitor(),
                         true, id, false);
}
static TKPStatus prefer_mode(uint64_t id, TKPWindowRef ref, TKPMonitorModeID mode, double refresh) {
    android_window *w = find_window(ref);
    if (!w || !window_handler.finished || w->pending || window_request_pending(id) || !isfinite(refresh) || refresh < 0)
        return kTKPStatusInvalid;
    android_monitor *m = find_monitor(w->actual);
    if (!m)
        return kTKPStatusStale;
    int native = 0;
    if (mode) {
        for (size_t i = 0; i < m->value.modeCount; i++)
            if (m->value.modes[i].identifier == mode)
                native = m->native_modes[i];
        if (!native)
            return kTKPStatusStale;
    }
    pthread_mutex_lock(&native_lock);
    w->serial = ++identity;
    pthread_mutex_unlock(&native_lock);
    w->request = id;
    w->subscription = window_subscription;
    w->pending = w->notify_completion = true;
    TKPStatus status = request(native_mode, w->id, w->scene->id, w->serial, m->native_id, w->role, w->parent,
                               (TKPRect){{refresh, 0}, {0, 0}}, native, NULL);
    if (status != kTKPStatusSuccess)
        w->pending = w->notify_completion = false;
    return status;
}
static TKPStatus start_windows(const TKPWindowingHandler *h) {
    if (!running || !h || h->size < sizeof *h || !h->finished || window_handler.finished)
        return kTKPStatusInvalid;
    window_handler = *h;
    ++window_subscription;
    return kTKPStatusSuccess;
}
static void stop_windows(void) {
    window_handler = (TKPWindowingHandler){0};
    ++window_subscription;
}

static void *native_surface(TKPWindowRef ref, TKPSurfaceKind *kind) {
    pthread_mutex_lock(&native_lock);
    android_window *w = find_window_locked(ref);
    void *surface = w && !w->invalidating ? w->surface : NULL;
    if (kind)
        *kind = surface ? kTKPSurfaceAndroid : kTKPSurfaceNone;
    pthread_mutex_unlock(&native_lock);
    return surface;
}
static void set_title(TKPWindowRef ref, const char *title) {
    android_window *w = find_window(ref);
    if (!w)
        return;
    char *copy = strdup(title ? title : "");
    if (!copy)
        return;
    free(w->title);
    w->title = copy;
    (void)simple_request(w, native_title, (TKPRect){0}, 0, copy);
}
static TKPRect get_frame(TKPWindowRef ref) {
    android_window *w = find_window(ref);
    return w ? w->frame : (TKPRect){0};
}
static void set_frame(TKPWindowRef ref, TKPRect frame) {
    android_window *w = find_window(ref);
    if (!w || !isfinite(frame.origin.x) || !isfinite(frame.origin.y) || !(frame.size.width > 0) ||
        !(frame.size.height > 0) || !isfinite(frame.size.width) || !isfinite(frame.size.height))
        return;
    (void)simple_request(w, native_frame, frame, 0, NULL);
}
static void set_visible(TKPWindowRef ref, bool visible) {
    android_window *w = find_window(ref);
    if (!w)
        return;
    w->requested_visible = visible;
    (void)simple_request(w, native_visible, (TKPRect){0}, visible, NULL);
}
static void redraw(TKPWindowRef ref) {
    if (find_window(ref)) {
        TKPEvent e = {.size = sizeof e, .type = kTKPEventWindowRedraw, .window = ref};
        core->postEvent(&e);
    }
}
static size_t display_count(void) {
    return monitor_count;
}
static TKPStatus display_info(size_t index, TKPDisplayInfo *out) {
    if (index >= monitor_count || !out || out->size < sizeof *out)
        return kTKPStatusInvalid;
    TKPMonitorInfo *v = &monitors[index].value;
    out->frame = v->bounds;
    out->scale = v->scale > 0 ? v->scale : 1;
    out->refreshRate = v->refreshRate > 0 ? v->refreshRate : 60;
    return kTKPStatusSuccess;
}
static char *clipboard_copy(void) {
    JNIEnv *env = environment();
    if (!env || !java_clipboard_copy)
        return NULL;
    jbyteArray value = (*env)->CallStaticObjectMethod(env, java_windows, java_clipboard_copy);
    if (exception(env))
        return NULL;
    char *result = copy_bytes(env, value);
    if (value)
        (*env)->DeleteLocalRef(env, value);
    return result;
}
static TKPStatus clipboard_set(const char *text) {
    if (!text)
        return kTKPStatusInvalid;
    JNIEnv *env = environment();
    if (!env || !java_clipboard_set)
        return kTKPStatusUnavailable;
    jbyteArray bytes = java_bytes(env, text);
    if (!bytes)
        return kTKPStatusNoMemory;
    jboolean ok = (*env)->CallStaticBooleanMethod(env, java_windows, java_clipboard_set, bytes);
    (*env)->DeleteLocalRef(env, bytes);
    return !exception(env) && ok ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static void ime_begin(TKPWindowRef ref) {
    android_window *w = find_window(ref);
    if (w)
        (void)simple_request(w, native_ime_begin, (TKPRect){0}, w->purpose, NULL);
}
static void ime_end(TKPWindowRef ref) {
    android_window *w = find_window(ref);
    if (w)
        (void)simple_request(w, native_ime_end, (TKPRect){0}, 0, NULL);
}
static void ime_caret(TKPWindowRef ref, TKPRect caret) {
    android_window *w = find_window(ref);
    if (w)
        (void)simple_request(w, native_ime_caret, caret, 0, NULL);
}
static void ime_purpose(TKPWindowRef ref, TKPTextInputPurpose purpose) {
    android_window *w = find_window(ref);
    if (w) {
        w->purpose = purpose;
        (void)simple_request(w, native_ime_purpose, (TKPRect){0}, purpose, NULL);
    }
}
static void ime_surrounding(TKPWindowRef ref, const char *text, int32_t cursor, int32_t anchor) {
    android_window *w = find_window(ref);
    if (w)
        (void)simple_request(w, native_ime_surrounding, (TKPRect){{cursor, anchor}, {0, 0}}, 0, text);
}
static TKPStatus set_state(TKPWindowRef ref, TKPWindowState state, int32_t display) {
    android_window *w = find_window(ref);
    if (!w || (unsigned)state > kTKPWindowStateFullscreen || display < -1)
        return kTKPStatusInvalid;
    if (display >= 0 && ((size_t)display >= monitor_count || monitors[display].value.identifier != w->actual))
        return kTKPStatusUnsupported;
    if (state == kTKPWindowStateMaximized)
        return kTKPStatusUnsupported;
    return simple_request(w, native_state, (TKPRect){0}, state, NULL);
}
static TKPWindowState get_state(TKPWindowRef ref) {
    android_window *w = find_window(ref);
    return w ? w->state : kTKPWindowStateNormal;
}
static void activate(TKPWindowRef ref) {
    android_window *w = find_window(ref);
    if (w && w->scene->role == kTKPSceneRoleInteractive)
        (void)simple_request(w, native_activate, (TKPRect){0}, 0, NULL);
}
static bool is_active(TKPWindowRef ref) {
    android_window *w = find_window(ref);
    return w && w->focused;
}
static double scale(TKPWindowRef ref) {
    android_window *w = find_window(ref);
    return w ? w->scale : 1;
}
static TKPStatus pointer_lock(TKPWindowRef ref, bool enabled) {
    android_window *w = find_window(ref);
    if (!w || w->scene->role != kTKPSceneRoleInteractive)
        return kTKPStatusUnsupported;
    return simple_request(w, native_pointer_lock, (TKPRect){0}, enabled, NULL);
}
static void set_cursor(TKPWindowRef ref, TKPCursorShape shape) {
    android_window *w = find_window(ref);
    if (w)
        (void)simple_request(w, native_cursor, (TKPRect){0}, shape, NULL);
}
static void set_drop_types(TKPWindowRef ref, const char *const *types, size_t count) {
    android_window *w = find_window(ref);
    if (!w)
        return;
    bool text = false;
    for (size_t i = 0; i < count; i++)
        if (types[i] && !strcmp(types[i], "text/plain"))
            text = true;
    (void)simple_request(w, native_drop_types, (TKPRect){0}, text, NULL);
}
static void set_limits(TKPWindowRef ref, TKPSize min, TKPSize max) {
    android_window *w = find_window(ref);
    if (w)
        (void)simple_request(w, native_limits, (TKPRect){{min.width, min.height}, max}, 0, NULL);
}
static TKPStatus clipboard_copy_data(TKPClipboardKind kind, const char *mime, void **data, size_t *length) {
    if (kind != kTKPClipboardGeneral || !mime || strcmp(mime, "text/plain"))
        return kTKPStatusUnsupported;
    if (!data || !length)
        return kTKPStatusInvalid;
    char *value = clipboard_copy();
    if (!value)
        return kTKPStatusUnavailable;
    *length = strlen(value);
    *data = value;
    return kTKPStatusSuccess;
}
static TKPStatus clipboard_set_data(TKPClipboardKind kind, const char *mime, const void *data, size_t length) {
    if (kind != kTKPClipboardGeneral || !mime || strcmp(mime, "text/plain"))
        return kTKPStatusUnsupported;
    if (length && !data)
        return kTKPStatusInvalid;
    char *text = malloc(length + 1);
    if (!text)
        return kTKPStatusNoMemory;
    if (length)
        memcpy(text, data, length);
    text[length] = 0;
    TKPStatus status = clipboard_set(text);
    free(text);
    return status;
}
static TKPStatus clipboard_types(TKPClipboardKind kind, bool (*visit)(void *, const char *), void *context) {
    if (kind != kTKPClipboardGeneral)
        return kTKPStatusUnsupported;
    if (!visit)
        return kTKPStatusInvalid;
    char *text = clipboard_copy();
    if (text) {
        visit(context, "text/plain");
        free(text);
    }
    return kTKPStatusSuccess;
}
static const char *drag_text;
static TKPStatus drag_copy(const char *mime, void **data, size_t *length) {
    if (!mime || strcmp(mime, "text/plain") || !drag_text)
        return kTKPStatusUnavailable;
    if (!data || !length)
        return kTKPStatusInvalid;
    char *copy = strdup(drag_text);
    if (!copy)
        return kTKPStatusNoMemory;
    *data = copy;
    *length = strlen(copy);
    return kTKPStatusSuccess;
}
static const TKPWindowingInterface window_table = {.size = sizeof(TKPWindowingInterface),
                                                   .version = kTKPWindowingVersion,
                                                   .setState = set_state,
                                                   .getState = get_state,
                                                   .setSizeLimits = set_limits,
                                                   .activate = activate,
                                                   .isActive = is_active,
                                                   .scale = scale,
                                                   .setCursor = set_cursor,
                                                   .setPointerLocked = pointer_lock,
                                                   .clipboardCopyData = clipboard_copy_data,
                                                   .clipboardSetData = clipboard_set_data,
                                                   .clipboardEnumerateTypes = clipboard_types,
                                                   .setDropTypes = set_drop_types,
                                                   .dragCopyData = drag_copy,
                                                   .startSceneWindows = start_windows,
                                                   .stopSceneWindows = stop_windows,
                                                   .createInScene = create_scene_window,
                                                   .info = info_window,
                                                   .assignMonitor = assign_window,
                                                   .preferMode = prefer_mode,
                                                   .acquireSurface = acquire_surface,
                                                   .releaseSurface = release_surface};

/* Display links are independent and estimated. Android's public Choreographer
 * does not provide an independent hardware-vsync callback for each output. */
struct __TKPDisplayLink {
    TKPMonitorID monitor;
    uint64_t session;
    double duration;
    TKPTimerRef timer;
    void (*callback)(void *, double, double);
    void *context;
};
static double duration(TKPMonitorID id) {
    android_monitor *m = find_monitor(id);
    return m && m->value.refreshRate > 0 ? 1 / m->value.refreshRate : 1.0 / 60;
}
static bool link_valid(TKPDisplayLinkRef link) {
    return link && running && link->session == session && find_monitor(link->monitor);
}
static void link_stop(TKPDisplayLinkRef link) {
    if (link && link->timer) {
        if (running && link->session == session)
            core->timerCancel(link->timer);
        link->timer = NULL;
    }
}
static void link_fire(void *context) {
    TKPDisplayLinkRef link = context;
    if (!link_valid(link)) {
        link_stop(link);
        return;
    }
    double d = duration(link->monitor);
    if (d != link->duration) {
        link_stop(link);
        link->duration = d;
        core->timerCreate(d, true, link_fire, link, &link->timer);
    }
    double now = core->monotonicTime();
    link->callback(link->context, now, now + d);
}
static void link_start(TKPDisplayLinkRef link) {
    if (link_valid(link) && !link->timer) {
        link->duration = duration(link->monitor);
        core->timerCreate(link->duration, true, link_fire, link, &link->timer);
    }
}
static void link_destroy(TKPDisplayLinkRef link) {
    if (link) {
        link_stop(link);
        free(link);
    }
}
static TKPStatus link_create(TKPMonitorID monitor, void (*callback)(void *, double, double), void *context,
                             TKPDisplayLinkRef *out) {
    if (!callback || !out)
        return kTKPStatusInvalid;
    if (!find_monitor(monitor))
        return kTKPStatusStale;
    TKPDisplayLinkRef l = calloc(1, sizeof *l);
    if (!l)
        return kTKPStatusNoMemory;
    *l = (struct __TKPDisplayLink){.monitor = monitor,
                                   .session = session,
                                   .duration = duration(monitor),
                                   .callback = callback,
                                   .context = context};
    *out = l;
    return kTKPStatusSuccess;
}
static TKPStatus legacy_link_create(size_t index, void (*callback)(void *, double, double), void *context,
                                    TKPDisplayLinkRef *out) {
    if (index >= monitor_count)
        return kTKPStatusInvalid;
    return link_create(monitors[index].value.identifier, callback, context, out);
}
static double link_duration(TKPDisplayLinkRef link) {
    return link_valid(link) ? duration(link->monitor) : link->duration;
}
static TKPDisplayTimingQuality timing_quality(TKPDisplayLinkRef link) {
    (void)link;
    return kTKPDisplayTimingEstimated;
}
static TKPStatus present(TKPWindowRef ref, const TKPPixelBuffer *b) {
    if (!b || b->size < sizeof *b || !b->pixels || !b->width || !b->height || b->stride < (size_t)b->width * 4 ||
        (b->format != kTKPPixelBgra8 && b->format != kTKPPixelRgba8))
        return kTKPStatusInvalid;
    pthread_mutex_lock(&native_lock);
    android_window *w = find_window_locked(ref);
    if (!w || !w->surface || w->invalidating || w->leases) {
        pthread_mutex_unlock(&native_lock);
        return kTKPStatusUnavailable;
    }
    ANativeWindow *surface = w->surface;
    ++w->software_presentations;
    pthread_mutex_unlock(&native_lock);
    ANativeWindow_Buffer dest;
    int status = ANativeWindow_lock(surface, &dest, NULL);
    if (status != 0) {
        pthread_mutex_lock(&native_lock);
        --w->software_presentations;
        pthread_cond_broadcast(&native_released);
        pthread_mutex_unlock(&native_lock);
        return kTKPStatusUnavailable;
    }
    bool rgba = dest.format == WINDOW_FORMAT_RGBA_8888 || dest.format == WINDOW_FORMAT_RGBX_8888;
    if (rgba && dest.width > 0 && dest.height > 0) {
        for (int y = 0; y < dest.height; y++) {
            uint8_t *d = (uint8_t *)dest.bits + (size_t)y * dest.stride * 4;
            const uint8_t *src =
                (const uint8_t *)b->pixels + (size_t)((uint64_t)y * b->height / dest.height) * b->stride;
            for (int x = 0; x < dest.width; x++) {
                const uint8_t *p = src + (size_t)((uint64_t)x * b->width / dest.width) * 4;
                d[x * 4] = p[b->format == kTKPPixelBgra8 ? 2 : 0];
                d[x * 4 + 1] = p[1];
                d[x * 4 + 2] = p[b->format == kTKPPixelBgra8 ? 0 : 2];
                d[x * 4 + 3] = p[3];
            }
        }
    }
    status = ANativeWindow_unlockAndPost(surface);
    pthread_mutex_lock(&native_lock);
    --w->software_presentations;
    pthread_cond_broadcast(&native_released);
    pthread_mutex_unlock(&native_lock);
    return rgba && status == 0 ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static TKPStatus present_surface(TKPWindowRef ref) {
    return native_surface(ref, NULL) ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static const TKPDisplayInterface display_table = {.size = sizeof(TKPDisplayInterface),
                                                  .version = kTKPDisplayVersion,
                                                  .linkCreate = legacy_link_create,
                                                  .linkStart = link_start,
                                                  .linkStop = link_stop,
                                                  .linkDestroy = link_destroy,
                                                  .linkFrameDuration = link_duration,
                                                  .present = present,
                                                  .presentSurface = present_surface,
                                                  .linkCreateForMonitor = link_create,
                                                  .linkTimingQuality = timing_quality,
                                                  .linkIsValid = link_valid};

static TKPStatus input_start(const TKPInputHandler *h) {
    if (!h || h->size < sizeof *h)
        return kTKPStatusInvalid;
    input_handler = *h;
    ++input_generation;
    return request(native_input_start, input_generation, 0, 0, -1, 0, 0, (TKPRect){0}, 0, NULL);
}
static void input_stop(void) {
    input_handler = (TKPInputHandler){0};
    ++input_generation;
    (void)request(native_input_stop, input_generation, 0, 0, -1, 0, 0, (TKPRect){0}, 0, NULL);
}
static bool has_sensor(TKPSensorKind kind) {
    JNIEnv *env = environment();
    if (!env || !java_sensor)
        return false;
    jboolean value = (*env)->CallStaticBooleanMethod(env, java_windows, java_sensor, (jint)kind);
    return !exception(env) && value;
}
static TKPStatus start_sensor(TKPSensorKind kind, double interval) {
    if (!isfinite(interval) || interval < 0)
        return kTKPStatusInvalid;
    if (!has_sensor(kind))
        return kTKPStatusUnsupported;
    return request(native_sensor_start, input_generation, 0, 0, -1, kind, 0, (TKPRect){{interval, 0}, {0, 0}}, 0, NULL);
}
static void stop_sensor(TKPSensorKind kind) {
    (void)request(native_sensor_stop, input_generation, 0, 0, -1, kind, 0, (TKPRect){0}, 0, NULL);
}
static TKPStatus rumble(uint64_t id, double low, double high, double seconds) {
    if (!(low >= 0 && low <= 1 && high >= 0 && high <= 1 && seconds >= 0 && seconds <= 60))
        return kTKPStatusInvalid;
    return request(native_rumble, id, 0, 0, -1, 0, 0, (TKPRect){{low, high}, {seconds, 0}}, 0, NULL);
}
static const TKPInputInterface input_table = {sizeof(TKPInputInterface),
                                              kTKPInputVersion,
                                              input_start,
                                              input_stop,
                                              rumble,
                                              has_sensor,
                                              start_sensor,
                                              stop_sensor};

static void process_scene(scene_task *t) {
    uint64_t generation = session;
    TKPSceneRef s = t->scene;
    if (!known_scene(s))
        return;
    TKPMonitorID target = t->target                              ? t->target
                          : s->role == kTKPSceneRolePresentation ? presentation_monitor()
                                                                 : primary_monitor();
    if (t->action == create_scene) {
        if (!target && s->role == kTKPSceneRolePresentation) {
            s->state = kTKPSceneStateDetached;
            finish_scene(s, kTKPStatusSuccess);
            return;
        }
        android_monitor *m = find_monitor(target);
        if (!m ||
            (s->role == kTKPSceneRolePresentation && !(m->value.capabilities & kTKPMonitorCapabilityPresentation)) ||
            (s->role == kTKPSceneRoleInteractive && !(m->value.capabilities & kTKPMonitorCapabilityInteractive))) {
            s->state = kTKPSceneStateDetached;
            s->actual = 0;
            finish_scene(s, m ? kTKPStatusUnsupported : kTKPStatusStale);
            return;
        }
        s->target = target;
        s->actual = target;
        s->state = kTKPSceneStateInactive;
        finish_scene(s, kTKPStatusSuccess);
        return;
    }
    if (t->action == destroy_scene) {
        for (android_window *w = windows; w; w = w->next)
            if (!w->retired && w->scene == s) {
                destroy_window(w->ref);
                if (!running || session != generation)
                    return;
            }
        (void)request(native_scene_destroy, 0, s->id, 0, -1, 0, 0, (TKPRect){0}, 0, NULL);
        /* Report the disconnected scene during its terminal callback. */
        s->state = kTKPSceneStateDisconnected;
        s->actual = 0;
        if (scene_handler.changed) {
            TKPSceneInfo info = {.size = sizeof info,
                                 .identifier = s->id,
                                 .role = s->role,
                                 .state = s->state,
                                 .capabilities = role_capabilities(s->role),
                                 .restorationIdentifier = s->restoration};
            scene_handler.changed(scene_handler.context, s, &info);
        }
        if (running && session == generation)
            finish_scene(s, kTKPStatusSuccess);
        return;
    }
    if (t->action == activate_scene) {
        for (android_window *w = windows; w; w = w->next)
            if (!w->retired && w->scene == s && w->ready) {
                activate(w->ref);
                finish_scene(s, kTKPStatusSuccess);
                return;
            }
        finish_scene(s, kTKPStatusUnavailable);
        return;
    }
    if (s->role == kTKPSceneRolePresentation && !t->target)
        target = 0;
    if (target && !find_monitor(target)) {
        finish_scene(s, kTKPStatusStale);
        return;
    }
    s->preferred = t->target;
    s->target = target;
    s->actual = target;
    s->state = target ? kTKPSceneStateInactive : kTKPSceneStateDetached;
    s->result = kTKPStatusSuccess;
    s->pending = 1;
    for (android_window *w = windows; w; w = w->next)
        if (!w->retired && w->scene == s) {
            if (w->pending) {
                s->result = kTKPStatusUnavailable;
                continue;
            }
            if (!target) {
                pthread_mutex_lock(&native_lock);
                invalidate_locked(w);
                pthread_mutex_unlock(&native_lock);
                w->ready = false;
                w->actual = 0;
                (void)simple_request(w, native_destroy, (TKPRect){0}, 0, NULL);
                report_window(w);
                if (!running || session != generation)
                    return;
            } else {
                TKPStatus status = launch_window(w, native_assign, target, false, 0, true);
                if (status == kTKPStatusSuccess)
                    ++s->pending;
                else
                    s->result = status;
            }
        }
    if (!--s->pending)
        finish_scene(s, s->result);
}

static void apply_topology(void) {
    uint64_t generation = session;
    if (!refresh_monitors())
        return;
    TKPEvent changed = {.size = sizeof changed, .type = kTKPEventDisplaysChanged};
    core->postEvent(&changed);
    for (TKPSceneRef s = scenes; s; s = s->next)
        if (known_scene(s) && s->role == kTKPSceneRolePresentation && s->target && !find_monitor(s->target) &&
            s->state != kTKPSceneStateDetached) {
            s->actual = 0;
            s->state = kTKPSceneStateDetached;
            for (android_window *w = windows; w; w = w->next)
                if (!w->retired && w->scene == s) {
                    if (w->pending) {
                        finish_window(w, kTKPStatusStale);
                        if (!running || session != generation)
                            return;
                    }
                    pthread_mutex_lock(&native_lock);
                    invalidate_locked(w);
                    pthread_mutex_unlock(&native_lock);
                    w->ready = false;
                    w->actual = 0;
                    (void)simple_request(w, native_destroy, (TKPRect){0}, 0, NULL);
                    report_window(w);
                    if (!running || session != generation)
                        return;
                }
            report_scene(s);
            if (!running || session != generation)
                return;
        }
    for (android_window *w = windows; w; w = w->next)
        if (!w->retired && w->actual && !find_monitor(w->actual)) {
            w->actual = 0;
            report_window(w);
            if (!running || session != generation)
                return;
            reconcile_scene(w->scene);
            if (!running || session != generation)
                return;
        }
}
static void post_window_event(android_window *w, TKPEventType type, TKPRect frame, bool value, double scale_value) {
    TKPEvent e = {.size = sizeof e, .type = type, .window = w->ref, .timestamp = core->monotonicTime()};
    switch (type) {
    case kTKPEventWindowMoved:
        e.u.moved.origin = frame.origin;
        break;
    case kTKPEventWindowResized:
        e.u.resized.size = frame.size;
        break;
    case kTKPEventWindowFocus:
        e.u.focus.focused = value;
        break;
    case kTKPEventWindowVisibility:
        e.u.visibility.visible = value;
        break;
    case kTKPEventWindowScaleChanged:
        e.u.scale.scale = scale_value;
        break;
    default:
        break;
    }
    core->postEvent(&e);
}
static void apply_message(android_message *m) {
    uint64_t generation = session;
    if (m->kind == message_gamepad || m->kind == message_gamepad_state || m->kind == message_sensor) {
        if (m->input_generation != input_generation)
            return;
        if (m->kind == message_gamepad && input_handler.gamepadConnected)
            input_handler.gamepadConnected(input_handler.context, m->window, m->text, m->connected);
        if (m->kind == message_gamepad_state && input_handler.gamepadChanged)
            input_handler.gamepadChanged(input_handler.context, m->window, &m->gamepad);
        if (m->kind == message_sensor && input_handler.sensorReading)
            input_handler.sensorReading(input_handler.context, &m->sensor);
        return;
    }
    if (!m->window && m->kind == message_event) {
        m->event.size = sizeof m->event;
        m->event.timestamp = core->monotonicTime();
        core->postEvent(&m->event);
        return;
    }
    pthread_mutex_lock(&native_lock);
    android_window *w = find_id_locked(m->window);
    if (!w && m->kind == message_completion && m->status == kTKPStatusCanceled)
        for (android_window *item = windows; item; item = item->next)
            if (item->id == m->window) {
                w = item;
                break;
            }
    bool stale = !w || (m->host && m->host != w->host_token);
    pthread_mutex_unlock(&native_lock);
    if (stale)
        return;
    switch (m->kind) {
    case message_state: {
        TKPRect previous = w->frame;
        bool focused = w->focused, visible = w->visible;
        double previous_scale = w->scale;
        w->frame = m->frame;
        w->scale = m->scale > 0 ? m->scale : 1;
        w->ready = m->ready;
        w->visible = m->visible;
        w->focused = m->focused && w->scene->role == kTKPSceneRoleInteractive;
        w->state = m->state;
        w->actual = m->ready ? native_monitor(m->display) : 0;
        if (previous.origin.x != w->frame.origin.x || previous.origin.y != w->frame.origin.y)
            post_window_event(w, kTKPEventWindowMoved, w->frame, 0, 0);
        if (previous.size.width != w->frame.size.width || previous.size.height != w->frame.size.height)
            post_window_event(w, kTKPEventWindowResized, w->frame, 0, 0);
        if (focused != w->focused)
            post_window_event(w, kTKPEventWindowFocus, w->frame, w->focused, 0);
        if (visible != w->visible)
            post_window_event(w, kTKPEventWindowVisibility, w->frame, w->visible, 0);
        if (previous_scale != w->scale)
            post_window_event(w, kTKPEventWindowScaleChanged, w->frame, 0, w->scale);
        report_window(w);
        if (running && session == generation)
            reconcile_scene(w->scene);
        break;
    }
    case message_completion:
        if (w->pending && w->serial == m->serial)
            finish_window(w, m->status);
        break;
    case message_surface:
        report_window(w);
        if (running && session == generation)
            redraw(w->ref);
        break;
    case message_event:
        if (w->scene->role == kTKPSceneRolePresentation && m->event.type >= kTKPEventPointer &&
            m->event.type <= kTKPEventPointerDelta)
            return;
        m->event.size = sizeof m->event;
        m->event.timestamp = core->monotonicTime();
        m->event.window = w->ref;
        if (m->event.type == kTKPEventDrag) {
            drag_text = m->text;
            TKPAndroidDeliverNativeEvent(&m->event);
            drag_text = NULL;
        } else
            core->postEvent(&m->event);
        break;
    default:
        break;
    }
}

TKPStatus TKPAndroidWindowsInitialize(void) {
    core = TKPAndroidBackend();
    if (!core || !java_windows || !java_request || !java_displays)
        return kTKPStatusUnavailable;
    pthread_mutex_lock(&native_lock);
    running = true;
    session = ++identity;
    displays_dirty = false;
    pthread_mutex_unlock(&native_lock);
    if (!refresh_monitors() && !monitor_count) {
        TKPAndroidWindowsShutdown();
        return kTKPStatusUnavailable;
    }
    default_scene = allocate_scene(kTKPSceneRoleInteractive, 0, NULL);
    if (!default_scene) {
        TKPAndroidWindowsShutdown();
        return kTKPStatusNoMemory;
    }
    default_scene->actual = primary_monitor();
    default_scene->state = kTKPSceneStateInactive;
    return kTKPStatusSuccess;
}
size_t TKPAndroidWindowsDrain(void) {
    if (!running)
        return 0;
    pthread_mutex_lock(&native_lock);
    bool dirty = displays_dirty;
    displays_dirty = false;
    android_message *messages = head;
    head = tail = NULL;
    pthread_mutex_unlock(&native_lock);
    size_t count = 0;
    scene_task *scene_batch = scene_tasks;
    scene_tasks = NULL;
    monitor_task *monitor_batch = monitor_tasks;
    monitor_tasks = NULL;
    uint64_t generation = session;
    if (dirty) {
        apply_topology();
        ++count;
    }
    while (scene_batch) {
        scene_task *t = scene_batch;
        scene_batch = t->next;
        if (running && generation == session) {
            process_scene(t);
            ++count;
        }
        free(t);
    }
    while (monitor_batch) {
        monitor_task *t = monitor_batch;
        monitor_batch = t->next;
        if (!running || generation != session) {
            free(t);
            continue;
        }
        const TKPMonitorSnapshot *actual = NULL;
        copy_snapshot(&actual);
        TKPMonitorResult result = t->result;
        if (result != kTKPMonitorResultCanceled && t->revision != revision)
            result = kTKPMonitorResultStale;
        TKPMonitorReply reply = {.size = sizeof reply, .result = result, .actual = actual};
        t->complete(t->context, t->id, &reply);
        destroy_snapshot(actual);
        free(t);
        ++count;
    }
    while (messages) {
        android_message *next = messages->next;
        if (running && generation == session) {
            apply_message(messages);
            ++count;
        }
        free(messages->text);
        free(messages);
        messages = next;
    }
    return count;
}
void TKPAndroidWindowsShutdown(void) {
    pthread_mutex_lock(&native_lock);
    running = false;
    pthread_mutex_unlock(&native_lock);
    input_stop();
    for (android_window *w = windows; w; w = w->next)
        if (!w->retired) {
            (void)simple_request(w, native_destroy, (TKPRect){0}, 0, NULL);
            pthread_mutex_lock(&native_lock);
            w->retired = true;
            invalidate_locked(w);
            pthread_mutex_unlock(&native_lock);
            core->windowDestroy(w->ref);
        }
    pthread_mutex_lock(&native_lock);
    while (surface_callbacks)
        pthread_cond_wait(&native_released, &native_lock);
    while (windows) {
        android_window *next = windows->next;
        free(windows->title);
        free(windows);
        windows = next;
    }
    while (head) {
        android_message *next = head->next;
        free(head->text);
        free(head);
        head = next;
    }
    tail = NULL;
    pthread_mutex_unlock(&native_lock);
    while (scenes) {
        TKPSceneRef next = scenes->next;
        free(scenes->restoration);
        free(scenes);
        scenes = next;
    }
    default_scene = NULL;
    while (scene_tasks) {
        scene_task *next = scene_tasks->next;
        free(scene_tasks);
        scene_tasks = next;
    }
    while (monitor_tasks) {
        monitor_task *next = monitor_tasks->next;
        free(monitor_tasks);
        monitor_tasks = next;
    }
    dispose_monitors(monitors, monitor_count);
    monitors = NULL;
    monitor_count = 0;
    revision = 0;
    stop_windows();
    stop_scenes();
}
void TKPAndroidWindowsConfigure(TKPInterface *t) {
    t->windowCreate = legacy_create;
    t->windowDestroy = destroy_window;
    t->windowSetTitle = set_title;
    t->windowGetFrame = get_frame;
    t->windowSetFrame = set_frame;
    t->windowSetVisible = set_visible;
    t->windowRequestRedraw = redraw;
    t->windowNativeSurface = native_surface;
    t->displayCount = display_count;
    t->displayInfo = display_info;
    t->clipboardCopyText = clipboard_copy;
    t->clipboardSetText = clipboard_set;
    t->textInputBegin = ime_begin;
    t->textInputEnd = ime_end;
    t->textInputSetCaret = ime_caret;
    t->textInputSetPurpose = ime_purpose;
    t->textInputSetSurroundingText = ime_surrounding;
}
const void *TKPAndroidWindowsExtension(const char *name, uint32_t version) {
    if (!name || !version)
        return NULL;
    if (!strcmp(name, kTKPMonitorsExtension))
        return &monitor_table;
    if (!strcmp(name, kTKPScenesExtension))
        return &scene_table;
    if (!strcmp(name, kTKPWindowingExtension))
        return &window_table;
    if (!strcmp(name, kTKPDisplayExtension))
        return &display_table;
    if (!strcmp(name, kTKPInputExtension))
        return &input_table;
    return NULL;
}
uint64_t TKPAndroidWindowIdentifier(TKPWindowRef ref) {
    android_window *w = find_window(ref);
    return w ? w->id : 0;
}
TKPWindowRef TKPAndroidWindowForIdentifier(uint64_t id) {
    pthread_mutex_lock(&native_lock);
    android_window *w = find_id_locked(id);
    TKPWindowRef ref = w ? w->ref : NULL;
    pthread_mutex_unlock(&native_lock);
    return ref;
}

/* App entry is called by a Java-created worker, so this thread is attached
 * to the VM and inherits the application's class loader. No SDL bootstrap. */
JNIEXPORT jint JNICALL Java_org_tunki_platform_PALActivity_nativeRun(JNIEnv *env, jclass cls, jstring library,
                                                                     jstring entry) {
    (void)cls;
    const char *name = (*env)->GetStringUTFChars(env, library, NULL),
               *symbol = (*env)->GetStringUTFChars(env, entry, NULL);
    if (!name || !symbol) {
        if (name)
            (*env)->ReleaseStringUTFChars(env, library, name);
        if (symbol)
            (*env)->ReleaseStringUTFChars(env, entry, symbol);
        return -1;
    }
    void *handle = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    int (*main_fn)(int, char **) = handle ? (int (*)(int, char **))dlsym(handle, symbol) : NULL;
    if (!main_fn)
        __android_log_print(ANDROID_LOG_ERROR, "TunkiPlatform", "Cannot resolve app entry %s: %s", symbol, dlerror());
    (*env)->ReleaseStringUTFChars(env, library, name);
    (*env)->ReleaseStringUTFChars(env, entry, symbol);
    char *argv[] = {(char *)"TunkiApplication", NULL};
    int result = main_fn ? main_fn(1, argv) : -1;
    if (handle)
        dlclose(handle);
    return result;
}
#else
uint64_t TKPAndroidWindowIdentifier(TKPWindowRef window) {
    (void)window;
    return 0;
}
TKPWindowRef TKPAndroidWindowForIdentifier(uint64_t id) {
    (void)id;
    return NULL;
}
#endif
