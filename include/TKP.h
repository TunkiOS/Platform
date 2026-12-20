/*
 * The platform abstraction layer: what the Tunki frameworks need
 * from the system they run on, and nothing else. A platform (Linux, Android,
 * ChromeOS, PureDarwin, or a test double) supplies one shared library that
 * exports `TKPGetInterface`; the frameworks call everything through the
 * table it returns.
 *
 * The contract is plain C on purpose. A table of function pointers has no
 * runtime of its own to agree on, so the library can be an ELF object loaded
 * beside Mach-O frameworks, built by any compiler for any architecture,
 * including ones Swift's runtime does not serve.
 *
 * Names follow CoreFoundation's conventions: types and functions carry the
 * TKP prefix in CamelCase, constants start with `k`, opaque handles are
 * `...Ref` pointers, a function with `Copy` in its name returns something
 * the caller releases with the table's `free`, and one with `Get` returns
 * something the platform keeps.
 *
 * Rules every implementation follows:
 *  - Every struct begins with its own size in bytes. A caller fills in the
 *    size it was built with; a callee reads only fields inside that size.
 *    New fields are only ever added at the end.
 *  - Strings are UTF-8, NUL-terminated. Memory a callee returns is released
 *    with the table's `free`.
 *  - Handles are opaque pointers; a handle is valid until its destroy call.
 *  - All calls but `wake`, `stop`, `postCallback` and `postEvent` are made on
 *    one thread, the one that calls `pumpEvents`. Callbacks run on that
 *    thread, inside `pumpEvents`, and do not call `pumpEvents` again. The one
 *    exception is a stream's `render` function in audio's callback mode,
 *    which runs on the platform's audio thread.
 *  - Members of the core table are all present. A member of an extension's
 *    table may be null when the platform lacks that one service, and a
 *    caller checks before calling; a handler's members may be null when the
 *    caller does not want that notification.
 *  - A call that can fail returns a `TKPStatus` and puts its result in an
 *    out parameter, which it leaves alone on failure. A request that
 *    finishes later takes a number the caller chooses and reports the same
 *    number with the status.
 *  - Fixed-width integer types are used wherever a size matters, so the
 *    layout is the same for every compiler of a target; `size_t` is only for
 *    lengths and counts, and `int` only for file descriptors.
 *  - Times are seconds as `double`: `monotonicTime` for events and frames,
 *    and durations and deadlines as seconds from now.
 *  - Geometry is in points, with the origin at the top left of the display.
 *  - Contract versions: `TKPGetInterface` and `extension` take the version
 *    the caller was built for and return the newest table at or below it, or
 *    null. A table only ever gains members at its end, so an older caller
 *    keeps working against a newer library.
 */
#ifndef TKP_H
#define TKP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Enumerations are declared so that Swift imports them well: a type with a
 * fixed width, an open set of cases that a newer platform may extend, and
 * for bit sets an OptionSet. C and C++ see plain enums. C++ and any compiler
 * without fixed-width enumerations in C get the integer type and an anonymous enum
 * instead, which has the same size and values; defining TKP_NO_FIXED_ENUMS
 * asks for that everywhere.
 */
#if defined(__clang__)
/* Clang accepts a fixed underlying type on a C enumeration as an extension, with or without Objective-C. */
#define TKP_CLANG_FIXED_ENUMS 1
#endif
#if !defined(TKP_NO_FIXED_ENUMS) && !defined(__cplusplus) && defined(TKP_CLANG_FIXED_ENUMS)
#if __has_attribute(enum_extensibility)
#define TKP_ENUM_OPEN __attribute__((enum_extensibility(open)))
#else
#define TKP_ENUM_OPEN
#endif
#if __has_attribute(flag_enum)
#define TKP_ENUM_FLAGS __attribute__((flag_enum))
#else
#define TKP_ENUM_FLAGS
#endif
/* Fixed enumerations in C are a clang extension that strict modes warn about; the pragmas end before the enumerators. */
#define TKP_ENUM_BEGIN _Pragma("clang diagnostic push") _Pragma("clang diagnostic ignored \"-Wunknown-warning-option\"") _Pragma("clang diagnostic ignored \"-Wfixed-enum-extension\"") _Pragma("clang diagnostic ignored \"-Wpedantic\"") _Pragma("clang diagnostic ignored \"-Wc23-extensions\"") _Pragma("clang diagnostic ignored \"-Welaborated-enum-base\"")
#define TKP_ENUM_END _Pragma("clang diagnostic pop")
#define TKP_ENUM(_type, _name) TKP_ENUM_BEGIN enum _name : _type _name; enum TKP_ENUM_OPEN _name : _type TKP_ENUM_END
#define TKP_OPTIONS(_type, _name) TKP_ENUM_BEGIN enum _name : _type _name; enum TKP_ENUM_OPEN TKP_ENUM_FLAGS _name : _type TKP_ENUM_END
#else
#define TKP_ENUM(_type, _name) _type _name; enum
#define TKP_OPTIONS(_type, _name) _type _name; enum
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** How loud a log message is. */
typedef TKP_ENUM(int32_t, TKPLogLevel) {
    kTKPLogDebug = 0,
    kTKPLogInfo = 1,
    kTKPLogError = 2,
};

/** The version of the contract described here. */
#define kTKPVersion 1

/** Result of a call. Zero is success. */
typedef TKP_ENUM(int32_t, TKPStatus) {
    kTKPStatusSuccess = 0,
    kTKPStatusUnsupported = 1,
    kTKPStatusInvalid = 2,
    kTKPStatusNoMemory = 3,
    kTKPStatusUnavailable = 4,
    kTKPStatusPermissionDenied = 5,
    kTKPStatusCanceled = 6,
    kTKPStatusStale = 7,
};

/** A point, a size and a rectangle, in points. */
typedef struct TKPPoint { double x, y; } TKPPoint;
typedef struct TKPSize { double width, height; } TKPSize;
typedef struct TKPRect { TKPPoint origin; TKPSize size; } TKPRect;

/** A window the platform made. */
typedef struct __TKPWindow *TKPWindowRef;
/** A timer the platform is running. */
typedef struct __TKPTimer *TKPTimerRef;
/** A watch on a file descriptor. */
typedef struct __TKPWatch *TKPWatchRef;

/** What a watch on a file descriptor asks about, and what is ready, as bits. */
typedef TKP_OPTIONS(uint32_t, TKPWatchEvents) {
    kTKPWatchReadable = 1 << 0,
    kTKPWatchWritable = 1 << 1,
    kTKPWatchError = 1 << 2,
};

/** What a text field is for, so an input method can offer the right keyboard. */
typedef TKP_ENUM(int32_t, TKPTextInputPurpose) {
    kTKPTextInputNormal = 0,
    kTKPTextInputNumber = 1,
    kTKPTextInputEmail = 2,
    kTKPTextInputURL = 3,
    kTKPTextInputPhone = 4,
    kTKPTextInputPassword = 5,
};

/** What the native surface of a window is, for a renderer to attach to. */
typedef TKP_ENUM(int32_t, TKPSurfaceKind) {
    kTKPSurfaceNone = 0,
    kTKPSurfaceWayland = 1,
    kTKPSurfaceX11 = 2,
    kTKPSurfaceAndroid = 3,
    kTKPSurfaceCoreAnimation = 4,
    /** The window is an SDL window; the pointer is an `SDL_Window *`. */
    kTKPSurfaceSDL = 5,
};

typedef TKP_ENUM(int32_t, TKPEventType) {
    kTKPEventWindowCloseRequested = 1,
    kTKPEventWindowResized = 2,
    kTKPEventWindowMoved = 3,
    kTKPEventWindowFocus = 4,
    kTKPEventWindowRedraw = 5,
    /** The window's scale (pixels per point) changed, as when it moves to another display. */
    kTKPEventWindowScaleChanged = 6,
    /** The window became hidden behind others or shown again. */
    kTKPEventWindowVisibility = 7,
    /** A display was added, removed or changed; query monitor snapshot or `displayCount` and `displayInfo` again. */
    kTKPEventDisplaysChanged = 8,
    kTKPEventPointer = 10,
    kTKPEventScroll = 11,
    kTKPEventKey = 12,
    kTKPEventText = 13,
    /** Relative pointer motion while the pointer is locked to a window. */
    kTKPEventPointerDelta = 17,
    kTKPEventGesture = 14,
    /** Text being composed by an input method, not yet final. */
    kTKPEventTextComposition = 15,
    /** A drag from another application over a window of this one. */
    kTKPEventDrag = 16,
    kTKPEventWake = 20,
    /** The application became active or inactive (`u.active`); an inactive one gets no input. */
    kTKPEventApplicationActive = 21,
    /** The application moved to the background or came back (`u.background`). */
    kTKPEventApplicationBackground = 22,
    /** The system asks the application to free memory it can do without. */
    kTKPEventMemoryWarning = 23,
    /** The system is about to end the application; it has a short time to save. */
    kTKPEventApplicationWillTerminate = 24,
    /** A link or file was sent to the application (`u.openURL`). */
    kTKPEventOpenURL = 25,
};

/** What made a pointer event. */
typedef TKP_ENUM(int32_t, TKPPointerKind) {
    kTKPPointerKindTouch = 0,
    kTKPPointerKindMouse = 1,
    kTKPPointerKindPen = 2,
};

/** Pointer buttons held, as bits; a touch in contact has the primary one. */
typedef TKP_OPTIONS(uint32_t, TKPPointerButtons) {
    kTKPPointerButtonPrimary = 1 << 0,
    kTKPPointerButtonSecondary = 1 << 1,
    kTKPPointerButtonMiddle = 1 << 2,
};

typedef TKP_ENUM(int32_t, TKPPointerPhase) {
    kTKPPointerDown = 0,
    kTKPPointerMove = 1,
    kTKPPointerUp = 2,
    kTKPPointerCancel = 3,
    kTKPPointerHover = 4,
    /** The pointer came into a window, or left it. */
    kTKPPointerEnter = 5,
    kTKPPointerLeave = 6,
};

/** The kind of a touch-pad or touch-screen gesture. */
typedef TKP_ENUM(int32_t, TKPGestureKind) {
    kTKPGesturePinch = 0,
    kTKPGestureRotate = 1,
    kTKPGestureSwipe = 2,
};

/** Where a gesture or drag is in its life. */
typedef TKP_ENUM(int32_t, TKPPhase) {
    kTKPPhaseBegan = 0,
    kTKPPhaseChanged = 1,
    kTKPPhaseEnded = 2,
    kTKPPhaseCancelled = 3,
};

/** What a drag may do with what it carries, as bits. */
typedef TKP_OPTIONS(uint32_t, TKPDragOperations) {
    kTKPDragOperationCopy = 1 << 0,
    kTKPDragOperationMove = 1 << 1,
    kTKPDragOperationLink = 1 << 2,
};

/** Modifier keys held during an event, as bits. */
typedef TKP_OPTIONS(uint32_t, TKPModifierFlags) {
    kTKPModifierShift = 1 << 0,
    kTKPModifierControl = 1 << 1,
    kTKPModifierAlt = 1 << 2,
    kTKPModifierCommand = 1 << 3,
};

/**
 * One input or window event. Which members of the union are meaningful
 * depends on `type`; the rest are zero. `text`, `characters` and `url` are
 * only valid during the callback.
 */
typedef struct TKPEvent {
    uint32_t size;
    TKPEventType type;
    /** Monotonic time of the event, in seconds, as `monotonicTime` counts. */
    double timestamp;
    TKPWindowRef window;
    TKPModifierFlags modifiers;
    union {
        struct { TKPSize size; } resized;
        struct { TKPPoint origin; } moved;
        struct { bool focused; } focus;
        struct {
            TKPPointerPhase phase;
            TKPPoint location;
            /**
             * Names one pointer from `down` to `up` or `cancel`: a finger
             * or a pen's identifier; the mouse is always zero.
             */
            uint32_t pointerId;
            TKPPointerKind kind;
            /** The buttons held. A mouse that moves with none held reports `move` with zero. */
            TKPPointerButtons buttons;
            double pressure;
        } pointer;
        /**
         * Wheel or touch-pad motion in pixels: how far the content under the
         * pointer should move, with the person's scroll-direction setting
         * already applied.
         */
        struct { TKPPoint location; double dx, dy; bool precise; } scroll;
        /** Relative motion of a locked pointer, in pixels. */
        struct { double dx, dy; } pointerDelta;
        struct {
            /**
             * A USB HID usage ID from the Keyboard/Keypad page (0x07). It
             * names a physical key whatever the layout, so 0x1A is the key
             * where W sits on a US keyboard; providers map their own codes.
             */
            uint32_t keyCode;
            bool down;
            bool repeat;
            /** The text the key produces under the current layout, or null. Valid during the callback. */
            const char *characters;
        } key;
        struct { const char *text; } text;
        struct { bool active; } active;
        struct { bool background; } background;
        /** The link or file path; valid during the callback. */
        struct { const char *url; } openURL;
        struct { double scale; } scale;
        struct { bool visible; } visibility;
        struct {
            TKPGestureKind kind;
            TKPPhase phase;
            TKPPoint location;
            /** Change of scale for a pinch, as a ratio minus one. */
            double magnification;
            /** Change of angle for a rotation, in radians. */
            double rotation;
            /** Direction of a swipe as a unit vector. */
            TKPPoint direction;
        } gesture;
        struct {
            const char *text;
            /** The selected part of the composed text, as character offsets. */
            int32_t selectionStart;
            int32_t selectionLength;
        } composition;
        struct { TKPPhase phase; TKPPoint location; TKPDragOperations operations; } drag;
    } u;
} TKPEvent;

/** What the framework gives the platform when it starts it. */
typedef struct TKPHost {
    uint32_t size;
    void *context;
    /**
     * Called, inside `pumpEvents`, for each event. Pointer moves are
     * coalesced to the latest per pointer and window in a turn. When a
     * window loses the focus, a `cancel` is sent for each pointer in contact
     * before the focus event; no key-up events follow, so a host treats
     * every key as released.
     */
    void (*deliverEvent)(void *context, const TKPEvent *event);
} TKPHost;

typedef struct TKPWindowConfig {
    uint32_t size;
    const char *title;
    TKPRect frame;
    bool resizable;
    bool borderless;
} TKPWindowConfig;

typedef struct TKPDisplayInfo {
    uint32_t size;
    TKPRect frame;
    /** Pixels per point. */
    double scale;
    double refreshRate;
} TKPDisplayInfo;

/** The table a platform provides. */
typedef struct TKPInterface {
    /** Size of this struct as the platform was built. */
    uint32_t size;
    /** The contract version the platform implements. */
    uint32_t version;
    /** A short name for diagnostics: "posix", "puredarwin". */
    const char *name;
    /** The platform library's own release, for diagnostics. */
    const char *implementationVersion;

    /** Starts the platform; the host stays valid until `shutdown`. */
    TKPStatus (*initialize)(const TKPHost *host);
    void (*shutdown)(void);

    /** Releases memory this table returned. */
    void (*free)(void *pointer);

    /** Seconds from an arbitrary start that never goes backward. */
    double (*monotonicTime)(void);

    /** Fills the buffer with bytes from the system's source of entropy. */
    TKPStatus (*randomBytes)(void *bytes, size_t length);

    /** Writes a message to the platform's log: syslog, logcat, the console. */
    void (*log)(TKPLogLevel level, const char *subsystem, const char *message);

    /**
     * Runs the platform's event handling, calling the host's
     * `deliverEvent` for each event and timer that came due, for at most
     * `timeout` seconds; a negative timeout waits until something happens.
     * Returns the number of events delivered.
     */
    size_t (*pumpEvents)(double timeout);
    /**
     * Queues an event as if the window system had sent it: for tests, for
     * input forwarded from another process, and for providers composed of
     * several libraries. Safe from any thread; `text` and `characters` are
     * copied. The same coalescing and cancel rules apply as to real input.
     */
    TKPStatus (*postEvent)(const TKPEvent *event);
    /** Makes a waiting `pumpEvents` return; safe from any thread. */
    void (*wake)(void);
    /** Pumps events until `stop` is called; for a program whose main thread has nothing else to do. */
    void (*run)(void);
    /** Makes `run` return after the current turn; safe from any thread. */
    void (*stop)(void);
    /**
     * Calls `function(context)` on the loop's thread in a later turn. Safe
     * from any thread, which is how work from another thread joins the loop;
     * the caller keeps `context` alive until the call.
     */
    TKPStatus (*postCallback)(void (*function)(void *context), void *context);

    /**
     * For a program that already has a loop of its own. The descriptor is
     * readable when `pumpEvents` would find something to do, or -1 if the
     * platform has none; `nextDeadline` is the seconds until the next timer
     * is due (negative with none). A host polls the descriptor for at most
     * that long, then calls `pumpEvents(0)`.
     */
    int (*pollDescriptor)(void);
    double (*nextDeadline)(void);
    /**
     * Calls `ready` in `pumpEvents` when the descriptor is ready for what
     * `interests` names; the watch ends with `unwatchDescriptor`. The
     * platform does not close the descriptor.
     */
    TKPStatus (*watchDescriptor)(int descriptor, TKPWatchEvents interests, void (*ready)(void *context, int descriptor, TKPWatchEvents events), void *context, TKPWatchRef *watch);
    void (*unwatchDescriptor)(TKPWatchRef watch);

    /** Timers: `callback` runs in `pumpEvents`, once or every `interval` seconds. */
    TKPStatus (*timerCreate)(double interval, bool repeats, void (*callback)(void *context), void *context, TKPTimerRef *timer);
    void (*timerCancel)(TKPTimerRef timer);

    /** Windows. */
    TKPStatus (*windowCreate)(const TKPWindowConfig *config, TKPWindowRef *window);
    void (*windowDestroy)(TKPWindowRef window);
    void (*windowSetTitle)(TKPWindowRef window, const char *title);
    TKPRect (*windowGetFrame)(TKPWindowRef window);
    void (*windowSetFrame)(TKPWindowRef window, TKPRect frame);
    void (*windowSetVisible)(TKPWindowRef window, bool visible);
    /** Asks for a `kTKPEventWindowRedraw` on the next turn of the loop. */
    void (*windowRequestRedraw)(TKPWindowRef window);
    /** The native surface of the window (not retained), or null with `kTKPSurfaceNone`. */
    void *(*windowNativeSurface)(TKPWindowRef window, TKPSurfaceKind *kind);

    /**
     * The connection to the windowing system a renderer needs along with a
     * window's surface (a `wl_display *` for Wayland, a `Display *` for
     * X11), or null with `kTKPSurfaceNone`. Not retained.
     */
    void *(*nativeDisplay)(TKPSurfaceKind *kind);

    /** Displays. */
    size_t (*displayCount)(void);
    TKPStatus (*displayInfo)(size_t index, TKPDisplayInfo *info);

    /** The clipboard's text; the string returned is released with `free`. */
    char *(*clipboardCopyText)(void);
    TKPStatus (*clipboardSetText)(const char *text);

    /** Text input: where the caret is, so a platform can place its editor. */
    void (*textInputBegin)(TKPWindowRef window);
    void (*textInputSetCaret)(TKPWindowRef window, TKPRect caret);
    void (*textInputEnd)(TKPWindowRef window);
    /** What the field is for, and the text around the caret, so an input method can offer better candidates. */
    void (*textInputSetPurpose)(TKPWindowRef window, TKPTextInputPurpose purpose);
    void (*textInputSetSurroundingText)(TKPWindowRef window, const char *text, int32_t cursor, int32_t anchor);

    /**
     * An optional capability by name; each name, with its table, is in
     * its own header (`kTKP...Extension` in `TKP<Name>.h`),
     * or null when the platform has none. `version` is the extension's
     * version the caller was built for.
     */
    const void *(*extension)(const char *name, uint32_t version);
} TKPInterface;

/**
 * The one symbol a platform library exports. Returns the table for the
 * newest contract at or below `version`, or null if there is none.
 */
const TKPInterface *TKPGetInterface(uint32_t version);

/** The type of `TKPGetInterface`, for a loader that looks it up by name. */
typedef const TKPInterface *(*TKPGetInterfaceFunction)(uint32_t version);

#ifdef __cplusplus
}
#endif

#endif
