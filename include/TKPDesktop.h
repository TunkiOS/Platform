/*
 * What a desktop environment offers an application beyond its windows:
 * notifications, the system's appearance, power and idle control, file and
 * link dialogs, application menus and status items, and media keys. An
 * optional extension named "org.tunki.desktop"; on Linux these are services reached
 * through the session bus and the desktop portals, on Android and Apple
 * systems they are the platform's own, and the caller sees none of that.
 * Handler callbacks run inside `pumpEvents`. A platform may leave a member
 * null when it lacks that service.
 */
#ifndef TKP_DESKTOP_H
#define TKP_DESKTOP_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPDesktopExtension "org.tunki.desktop"
#define kTKPDesktopVersion 1

/** The colour scheme the person prefers. */
typedef TKP_ENUM(int32_t, TKPColorScheme) {
    kTKPColorSchemeNoPreference = 0,
    kTKPColorSchemeLight = 1,
    kTKPColorSchemeDark = 2,
};

/** What an application asks the system not to do while it works. */
typedef TKP_OPTIONS(uint32_t, TKPInhibit) {
    kTKPInhibitIdle = 1 << 0,
    kTKPInhibitSleep = 1 << 1,
    kTKPInhibitScreenSaver = 1 << 2,
};

typedef TKP_ENUM(int32_t, TKPMediaKey) {
    kTKPMediaKeyPlayPause = 0,
    kTKPMediaKeyNext = 1,
    kTKPMediaKeyPrevious = 2,
    kTKPMediaKeyStop = 3,
};

/** A notification to show. Strings are copied before the call returns. */
typedef struct TKPNotification {
    uint32_t size;
    /** An identifier the application chooses; showing the same one again replaces it. */
    const char *identifier;
    const char *title;
    const char *body;
    /** Actions as `identifier` and `label` pairs: `actions[2 * i]` and `actions[2 * i + 1]`. */
    const char *const *actions;
    size_t actionCount;
    /** Seconds before it goes away, or zero for the system's choice. */
    double timeout;
} TKPNotification;

/** One entry of a menu. A separator has no title; a submenu has `children`. */
typedef struct TKPMenuItem {
    uint32_t size;
    /** Returned to the handler when the item is chosen; zero for none. */
    uint32_t tag;
    const char *title;
    /** A key and the modifiers that run it from the keyboard, as text such as "s"; null for none. */
    const char *keyEquivalent;
    TKPModifierFlags modifiers;
    bool enabled;
    bool checked;
    bool separator;
    const struct TKPMenuItem *children;
    size_t childCount;
} TKPMenuItem;

/** What the platform tells the application about these services. */
typedef struct TKPDesktopHandler {
    uint32_t size;
    void *context;
    /** An action of a notification was chosen; `action` is null for the notification itself. */
    void (*notificationActivated)(void *context, const char *identifier, const char *action);
    void (*notificationClosed)(void *context, const char *identifier);
    /** A menu or status item was chosen. */
    void (*menuItemChosen)(void *context, uint32_t menu, uint32_t tag);
    /** The scheme, accent colour or contrast setting changed. */
    void (*appearanceChanged)(void *context);
    /** A media key was pressed. */
    void (*mediaKeyPressed)(void *context, TKPMediaKey key);
    /** A file or link dialog finished; `paths` are file paths or URLs, and `count` is zero if it was cancelled. */
    void (*dialogFinished)(void *context, uint64_t request, const char *const *paths, size_t count, TKPStatus status);
    /** The system is about to sleep (`true`) or has woken (`false`). */
    void (*sleepChanged)(void *context, bool sleeping);
} TKPDesktopHandler;

typedef struct TKPDesktopInterface {
    uint32_t size;
    uint32_t version;

    TKPStatus (*start)(const TKPDesktopHandler *handler);
    void (*stop)(void);

    /** Notifications. */
    TKPStatus (*showNotification)(const TKPNotification *notification);
    void (*closeNotification)(const char *identifier);

    /** Appearance: the colour scheme, the accent colour as 0xRRGGBB (0 with none chosen) and whether more contrast is wanted. */
    TKPColorScheme (*colorScheme)(void);
    uint32_t (*accentColor)(void);
    bool (*prefersHighContrast)(void);
    bool (*prefersReducedMotion)(void);

    /** Power: keeps the system from idling or sleeping until the returned token is passed to `uninhibit`. */
    TKPStatus (*inhibit)(TKPInhibit what, const char *reason, uint64_t *token);
    void (*uninhibit)(uint64_t token);
    /** Whether the machine runs on battery, and its charge from 0 to 1, or a negative number with no battery. */
    bool (*onBattery)(void);
    double (*batteryLevel)(void);

    /** Dialogs, reported to `dialogFinished` with the same request. `types` is a list of patterns such as "*.png". */
    TKPStatus (*openFileDialog)(uint64_t request, TKPWindowRef parent, const char *title, const char *const *types, size_t typeCount, bool multiple, bool directories);
    TKPStatus (*saveFileDialog)(uint64_t request, TKPWindowRef parent, const char *title, const char *suggestedName);
    /** Opens a link or a file in the program the system picks. */
    TKPStatus (*openURL)(const char *url);
    /** Shows a file in the system's file manager. */
    TKPStatus (*revealFile)(const char *path);

    /** The application's menu bar, or the menu of a status item (`menu` is a number the application chooses; zero is the menu bar). Replaces what was set. */
    TKPStatus (*setMenu)(uint32_t menu, const TKPMenuItem *items, size_t count);
    /** A status item (tray icon) with a picture of `width` × `height` BGRA pixels and a tip; its menu is the one with the same number. */
    TKPStatus (*setStatusItem)(uint32_t menu, const void *bgra, uint32_t width, uint32_t height, const char *tooltip);
    void (*removeStatusItem)(uint32_t menu);

    /** What is playing, for the system's media controls; strings are copied. */
    TKPStatus (*setNowPlaying)(const char *title, const char *artist, double duration, double position, bool playing);
    void (*clearNowPlaying)(void);
} TKPDesktopInterface;

#ifdef __cplusplus
}
#endif

#endif
