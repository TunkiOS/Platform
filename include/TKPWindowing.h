/*
 * Window management beyond making and moving a window: states, size limits,
 * parents and popups, icons, cursors, and the clipboard and drags with more
 * than plain text. An optional extension of the platform layer, named
 * "windowing". A platform without a window system leaves it out, or keeps
 * the state in records, as the POSIX library does.
 */
#ifndef TKP_WINDOWING_H
#define TKP_WINDOWING_H

#include "TKPScenes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPWindowingExtension "org.tunki.windowing"
#define kTKPWindowingVersion 1

/** How a window is shown. */
typedef TKP_ENUM(int32_t, TKPWindowState) {
    kTKPWindowStateNormal = 0,
    kTKPWindowStateMinimized = 1,
    kTKPWindowStateMaximized = 2,
    kTKPWindowStateFullscreen = 3,
};

/** What a window is, which decides how a window system places and decorates it. */
typedef TKP_ENUM(int32_t, TKPWindowRole) {
    kTKPWindowRoleNormal = 0,
    /** A window that belongs to a parent and stays above it. */
    kTKPWindowRoleDialog = 1,
    /** A menu or tooltip placed against a rectangle of its parent; it takes no activation. */
    kTKPWindowRolePopup = 2,
    /** A window with no frame that stays below the others, such as a desktop. */
    kTKPWindowRoleUtility = 3,
};

/** The pointer's picture. */
typedef TKP_ENUM(int32_t, TKPCursorShape) {
    kTKPCursorArrow = 0,
    kTKPCursorText = 1,
    kTKPCursorPointingHand = 2,
    kTKPCursorCrosshair = 3,
    kTKPCursorResizeHorizontal = 4,
    kTKPCursorResizeVertical = 5,
    kTKPCursorResizeDiagonalDown = 6,
    kTKPCursorResizeDiagonalUp = 7,
    kTKPCursorOpenHand = 8,
    kTKPCursorClosedHand = 9,
    kTKPCursorNotAllowed = 10,
    kTKPCursorBusy = 11,
    /** No picture at all. */
    kTKPCursorHidden = 12,
};

/** Which clipboard: the one a copy command fills, or the one a selection fills and a middle click pastes. */
typedef TKP_ENUM(int32_t, TKPClipboardKind) {
    kTKPClipboardGeneral = 0,
    kTKPClipboardSelection = 1,
};

typedef TKP_OPTIONS(uint32_t, TKPWindowCapabilities) {
    kTKPWindowCapabilityIndependent = 1 << 0,
    kTKPWindowCapabilityPosition = 1 << 1,
    kTKPWindowCapabilityResize = 1 << 2,
    kTKPWindowCapabilityMoveMonitor = 1 << 3,
    kTKPWindowCapabilityModePreference = 1 << 4,
    kTKPWindowCapabilityInput = 1 << 5,
    kTKPWindowCapabilityNativeSurface = 1 << 6,
    kTKPWindowCapabilitySoftwarePresentation = 1 << 7,
};

typedef struct TKPSceneWindowConfiguration {
    uint32_t size;
    TKPWindowConfig window;
    /** Null selects the default interactive scene. */
    TKPSceneRef scene;
    /** Zero inherits the scene placement preference. */
    TKPMonitorID monitor;
    TKPWindowRole role;
    TKPWindowRef parent;
    TKPRect anchor;
} TKPSceneWindowConfiguration;

typedef uint64_t TKPWindowID;
typedef TKP_ENUM(int32_t, TKPSurfaceState) {
    kTKPSurfaceStateUnavailable = 0,
    kTKPSurfaceStateReady = 1,
    kTKPSurfaceStateInvalidating = 2,
};

typedef struct TKPWindowInfo {
    uint32_t size;
    TKPWindowID identifier;
    TKPSceneRef scene;
    TKPMonitorID preferredMonitor, actualMonitor;
    TKPWindowCapabilities capabilities;
    uint64_t surfaceGeneration;
    TKPSurfaceState surfaceState;
    /** Whether the logical window has a native or virtual host. */
    bool ready;
} TKPWindowInfo;

typedef struct __TKPSurfaceLease *TKPSurfaceLeaseRef;
typedef struct TKPNativeSurface {
    uint32_t size;
    TKPSurfaceKind kind;
    void *handle;
    uint64_t generation;
    uint32_t pixelWidth, pixelHeight;
} TKPNativeSurface;

/** Synchronous invalidation on the native surface-owning thread. Stop all
 * rendering to this lease and release it before returning. It must not
 * wait for the PAL event pump or initiate UI calls. Release may occur on
 * a renderer thread during invalidation. Keep its callback context alive
 * until any concurrent invalidation callback returns. */
typedef void (*TKPSurfaceInvalidation)(void *context, TKPSurfaceLeaseRef lease);

typedef struct TKPWindowingHandler {
    uint32_t size;
    void *context;
    void (*finished)(void *context, uint64_t request, TKPWindowRef window, TKPStatus status);
    /** Window state and surface generation changed. Borrowed during callback. */
    void (*changed)(void *context, TKPWindowRef window, const TKPWindowInfo *info);
} TKPWindowingHandler;

typedef struct TKPWindowingInterface {
    uint32_t size;
    uint32_t version;

    /** Shows a window minimized, maximized, fullscreen on a display, or normally. `display` is an index, or -1 for the window's own. */
    TKPStatus (*setState)(TKPWindowRef window, TKPWindowState state, int32_t display);
    TKPWindowState (*getState)(TKPWindowRef window);
    /** Smallest and largest content size; zero for no limit. */
    void (*setSizeLimits)(TKPWindowRef window, TKPSize minimum, TKPSize maximum);
    /** Asks the window system to give the window the focus. */
    void (*activate)(TKPWindowRef window);
    bool (*isActive)(TKPWindowRef window);
    /** The name that groups the application's windows in a launcher, and a picture for them: `width` × `height` BGRA pixels, premultiplied. */
    void (*setApplicationId)(const char *identifier);
    TKPStatus (*setIcon)(TKPWindowRef window, const void *bgra, uint32_t width, uint32_t height);

    /** Makes a window a child of another with the role; a popup is placed at `anchor`, a rectangle in the parent's coordinates. */
    TKPStatus (*setParent)(TKPWindowRef window, TKPWindowRef parent, TKPWindowRole role, TKPRect anchor);
    /** Scale of the display the window is on, in pixels per point. */
    double (*scale)(TKPWindowRef window);

    /** The pointer's picture over a window; a custom image is `width` × `height` BGRA pixels with the point that is the pointer's tip. */
    void (*setCursor)(TKPWindowRef window, TKPCursorShape shape);
    TKPStatus (*setCursorImage)(TKPWindowRef window, const void *bgra, uint32_t width, uint32_t height, TKPPoint hotSpot);
    /** Keeps the pointer inside the window and reports relative motion only, as a game or a drag handle wants. */
    TKPStatus (*setPointerLocked)(TKPWindowRef window, bool locked);

    /** The clipboard as typed data. The data returned is released with the core table's `free`. */
    TKPStatus (*clipboardCopyData)(TKPClipboardKind kind, const char *mimeType, void **data, size_t *length);
    TKPStatus (*clipboardSetData)(TKPClipboardKind kind, const char *mimeType, const void *data, size_t length);
    /** The types on the clipboard, each passed to `callback`. */
    TKPStatus (*clipboardEnumerateTypes)(TKPClipboardKind kind, bool (*callback)(void *context, const char *mimeType), void *context);

    /** Drags into the window: the types a drag over it may carry, and the data of the drag in progress. */
    void (*setDropTypes)(TKPWindowRef window, const char *const *mimeTypes, size_t count);
    TKPStatus (*dragCopyData)(const char *mimeType, void **data, size_t *length);
    /** Says what the window will do with the drag in progress; called while handling a drag event. */
    void (*acceptDrag)(TKPWindowRef window, TKPDragOperations operation);

    /** Scene-aware asynchronous creation and placement. */
    TKPStatus (*startSceneWindows)(const TKPWindowingHandler *handler);
    /** Stops reporting callbacks. Pending native requests may still complete. */
    void (*stopSceneWindows)(void);
    TKPStatus (*createInScene)(uint64_t request, const TKPSceneWindowConfiguration *configuration, TKPWindowRef *window);
    TKPStatus (*info)(TKPWindowRef window, TKPWindowInfo *info);
    TKPStatus (*assignMonitor)(uint64_t request, TKPWindowRef window, TKPMonitorID monitor);
    TKPStatus (*preferMode)(uint64_t request, TKPWindowRef window, TKPMonitorModeID mode, double refreshRate);
    /** Acquires only a ready generation, or returns unavailable. The invalidation callback is required.
     * Acquisition and release are thread-safe; invalidation is synchronous with native destruction. */
    TKPStatus (*acquireSurface)(TKPWindowRef window, TKPSurfaceInvalidation invalidate, void *context,
                                TKPNativeSurface *surface, TKPSurfaceLeaseRef *lease);
    void (*releaseSurface)(TKPSurfaceLeaseRef lease);

} TKPWindowingInterface;

#ifdef __cplusplus
}
#endif

#endif
