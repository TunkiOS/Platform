/*
 * Accessibility for a platform: a tree of elements the application
 * describes, which assistive technology (a screen reader) reads and acts on.
 * An optional extension named "org.tunki.accessibility". The application owns the
 * tree and updates it; the platform publishes it to the system's service.
 * Handler callbacks run inside `pumpEvents`.
 */
#ifndef TKP_ACCESSIBILITY_H
#define TKP_ACCESSIBILITY_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPAccessibilityExtension "org.tunki.accessibility"
#define kTKPAccessibilityVersion 1

typedef TKP_ENUM(int32_t, TKPAccessibilityRole) {
    kTKPAccessibilityRoleGroup = 0,
    kTKPAccessibilityRoleWindow = 1,
    kTKPAccessibilityRoleButton = 2,
    kTKPAccessibilityRoleLabel = 3,
    kTKPAccessibilityRoleTextField = 4,
    kTKPAccessibilityRoleCheckBox = 5,
    kTKPAccessibilityRoleSlider = 6,
    kTKPAccessibilityRoleList = 7,
    kTKPAccessibilityRoleListItem = 8,
    kTKPAccessibilityRoleImage = 9,
    kTKPAccessibilityRoleLink = 10,
    kTKPAccessibilityRoleTable = 11,
};

typedef TKP_OPTIONS(uint32_t, TKPAccessibilityState) {
    kTKPAccessibilityStateEnabled = 1 << 0,
    kTKPAccessibilityStateFocused = 1 << 1,
    kTKPAccessibilityStateSelected = 1 << 2,
    kTKPAccessibilityStateChecked = 1 << 3,
    kTKPAccessibilityStateExpanded = 1 << 4,
};

/** What assistive technology can ask an element to do. */
typedef TKP_ENUM(int32_t, TKPAccessibilityAction) {
    kTKPAccessibilityActionPress = 0,
    kTKPAccessibilityActionFocus = 1,
    kTKPAccessibilityActionIncrement = 2,
    kTKPAccessibilityActionDecrement = 3,
    kTKPAccessibilityActionScrollIntoView = 4,
};

/** One element. `identifier` is the application's own number, unique in the window; strings are copied. */
typedef struct TKPAccessibilityNode {
    uint32_t size;
    uint64_t identifier;
    /** The parent's identifier, or zero for the root. Children are shown in the order given. */
    uint64_t parent;
    TKPAccessibilityRole role;
    TKPAccessibilityState state;
    const char *label;
    const char *value;
    const char *hint;
    /** Where the element is, in the window's coordinates. */
    TKPRect frame;
} TKPAccessibilityNode;

typedef struct TKPAccessibilityHandler {
    uint32_t size;
    void *context;
    /** Assistive technology asked an element to act. */
    void (*actionRequested)(void *context, TKPWindowRef window, uint64_t identifier, TKPAccessibilityAction action);
    /** Assistive technology started or stopped using the application; build the tree only while it is on. */
    void (*activeChanged)(void *context, bool active);
} TKPAccessibilityHandler;

typedef struct TKPAccessibilityInterface {
    uint32_t size;
    uint32_t version;
    TKPStatus (*start)(const TKPAccessibilityHandler *handler);
    void (*stop)(void);
    bool (*isActive)(void);
    /** Replaces the window's elements with these. */
    TKPStatus (*setTree)(TKPWindowRef window, const TKPAccessibilityNode *nodes, size_t count);
    /** Says which element has the focus. */
    void (*setFocus)(TKPWindowRef window, uint64_t identifier);
    /** Has a screen reader say something now. */
    void (*announce)(const char *text);
} TKPAccessibilityInterface;

#ifdef __cplusplus
}
#endif

#endif
