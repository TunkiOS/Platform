/*
 * What a desktop environment offers an application beyond its windows:
 * notifications, the system's appearance, power and idle control, file and
 * link dialogs, application menus and status items, and media keys. An
 * optional extension named "org.tunki.desktop"; on Linux these are services reached
 * through the session bus and the desktop portals, on Android and Apple
 * systems they are the platform's own, and the caller sees none of that.
 * Handler callbacks run inside `pumpEvents`. A platform may leave a member
 * null when it lacks that service.
 *
 * Version 2 adds the application's dock tile: the icon that stands for the
 * running application in a dock, taskbar or launcher. Its badge, attention
 * requests and picture are members at the end of the table, its menu is the
 * one `setMenu` sets with `kTKPMenuDock`, and the handler gains
 * `dockMenuWillOpen` and `reopenRequested`. A platform that has no dock, or
 * no way to change one, leaves these members null.
 */
#ifndef TKP_DESKTOP_H
#define TKP_DESKTOP_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPDesktopExtension "org.tunki.desktop"
#define kTKPDesktopVersion 1
/** The version whose table and handler end with the dock tile's members. */
#define kTKPDesktopDockVersion 2

/** The menu number of the application's dock tile menu, for `setMenu`; status items cannot use it. */
#define kTKPMenuDock 0xFFFFFFFFu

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

/** How strongly the application asks for the person's attention. */
typedef TKP_ENUM(int32_t, TKPAttentionKind) {
    /** Asks once, for example with a short bounce or a highlight. */
    kTKPAttentionInformational = 0,
    /** Keeps asking until the application becomes active or the request is cancelled. */
    kTKPAttentionCritical = 1,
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

    /* Version 2 (kTKPDesktopDockVersion). */
    /**
     * The dock tile's menu is about to be shown. The application may call
     * `setMenu(kTKPMenuDock, ...)` from here to bring it up to date; a
     * platform that asks waits for this call to return before it shows the
     * menu, and one that does not ask shows the menu last set.
     */
    void (*dockMenuWillOpen)(void *context);
    /**
     * The person activated the application's dock tile while the
     * application was running, as a request to bring it forward or to show
     * a window when it has none. The platform does not know whether it has
     * windows; the application decides.
     */
    void (*reopenRequested)(void *context);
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

    /**
     * The application's menu bar, the menu of a status item (`menu` is a
     * number the application chooses; zero is the menu bar), or with
     * `kTKPMenuDock` the menu of the application's dock tile, where a
     * platform with a dock tile shows it along with its own entries. Replaces
     * what was set; a count of zero removes it. Choices are reported to
     * `menuItemChosen` with the same number.
     */
    TKPStatus (*setMenu)(uint32_t menu, const TKPMenuItem *items, size_t count);
    /** A status item (tray icon) with a picture of `width` × `height` BGRA pixels and a tip; its menu is the one with the same number. */
    TKPStatus (*setStatusItem)(uint32_t menu, const void *bgra, uint32_t width, uint32_t height, const char *tooltip);
    void (*removeStatusItem)(uint32_t menu);

    /** What is playing, for the system's media controls; strings are copied. */
    TKPStatus (*setNowPlaying)(const char *title, const char *artist, double duration, double position, bool playing);
    void (*clearNowPlaying)(void);

    /* Version 2 (kTKPDesktopDockVersion): the application's dock tile. */
    /**
     * A short label on the dock tile, such as "3" or "!"; null or an empty
     * string removes it. A platform that can only show a count shows a label
     * that is a whole number as that count, removes the badge for any other
     * label and returns `kTKPStatusUnsupported`.
     */
    TKPStatus (*setBadge)(const char *label);
    /**
     * Asks for the person's attention through the dock tile, and puts a
     * token for the request in `token`. A request ends when the application
     * becomes active, or when its token is passed to `cancelAttention`; an
     * unknown or finished token is ignored. A platform that cannot tell when
     * the application becomes active keeps a critical request until it is
     * cancelled.
     */
    TKPStatus (*requestAttention)(TKPAttentionKind kind, uint64_t *token);
    void (*cancelAttention)(uint64_t token);
    /**
     * A picture drawn on the dock tile in place of the application's icon,
     * such as a progress gauge: `width` × `height` BGRA pixels,
     * premultiplied, copied before the call returns. It may be set at any
     * time, with or without windows; null restores the application's icon.
     * This is the application's tile, apart from the windowing extension's
     * `setIcon`, which belongs to one window.
     */
    TKPStatus (*setDockPicture)(const void *bgra, uint32_t width, uint32_t height);
} TKPDesktopInterface;

#ifdef __cplusplus
}
#endif

#endif
