/* Application scene identity and lifecycle, independent of monitor discovery. */
#ifndef TKP_SCENES_H
#define TKP_SCENES_H
#include "TKPMonitors.h"
#ifdef __cplusplus
extern "C" {
#endif
#define kTKPScenesExtension "org.tunki.scenes"
#define kTKPScenesVersion 1

typedef struct __TKPScene *TKPSceneRef;
typedef uint64_t TKPSceneID;

typedef TKP_ENUM(int32_t, TKPSceneRole) {
    kTKPSceneRoleInteractive = 0,
    kTKPSceneRolePresentation = 1,
};

typedef TKP_ENUM(int32_t, TKPSceneState) {
    kTKPSceneStateConnecting = 0,
    /** Connected and able to render, but without interactive activation. */
    kTKPSceneStateInactive = 1,
    /** The scene has interactive activation or native foreground status. */
    kTKPSceneStateActive = 2,
    kTKPSceneStateBackground = 3,
    kTKPSceneStateDetached = 4,
    kTKPSceneStateDisconnected = 5,
};

typedef TKP_OPTIONS(uint32_t, TKPSceneCapabilities) {
    kTKPSceneCapabilityInteractive = 1 << 0,
    kTKPSceneCapabilityPresentation = 1 << 1,
    kTKPSceneCapabilityMultipleWindows = 1 << 2,
    kTKPSceneCapabilityReassign = 1 << 3,
    kTKPSceneCapabilityActivate = 1 << 4,
};

typedef struct TKPSceneConfiguration {
    uint32_t size;
    TKPSceneRole role;
    /** Zero selects the system's preferred/default monitor. */
    TKPMonitorID monitor;
    /** Optional application restoration key, copied before return. */
    const char *restorationIdentifier;
} TKPSceneConfiguration;

typedef struct TKPSceneInfo {
    uint32_t size;
    TKPSceneID identifier;
    TKPSceneRole role;
    TKPSceneState state;
    TKPSceneCapabilities capabilities;
    TKPMonitorID preferredMonitor, actualMonitor;
    size_t windowCount;
    /** Borrowed from the scene, or null if none was supplied. */
    const char *restorationIdentifier;
} TKPSceneInfo;

typedef struct TKPSceneHandler {
    uint32_t size;
    void *context;
    /** Borrowed info during the callback; a disconnected scene is valid through the callback. */
    void (*changed)(void *context, TKPSceneRef scene, const TKPSceneInfo *info);
    void (*finished)(void *context, uint64_t request, TKPSceneRef scene, TKPStatus status);
} TKPSceneHandler;

typedef struct TKPScenesInterface {
    uint32_t size;
    uint32_t version;
    TKPStatus (*start)(const TKPSceneHandler *handler);
    /** Stops reporting callbacks. Pending native requests may still complete. */
    void (*stop)(void);
    TKPSceneCapabilities (*capabilities)(void);
    /** Provider-owned default scene; applications create additional scenes explicitly. */
    TKPSceneRef (*defaultScene)(void);
    /** Accepted requests publish logical handles immediately; readiness is asynchronous. */
    TKPStatus (*create)(uint64_t request, const TKPSceneConfiguration *configuration, TKPSceneRef *scene);
    TKPStatus (*destroy)(uint64_t request, TKPSceneRef scene);
    /** Passing zero detaches a presentation scene or selects the default for an interactive scene. */
    TKPStatus (*assignMonitor)(uint64_t request, TKPSceneRef scene, TKPMonitorID monitor);
    TKPStatus (*activate)(uint64_t request, TKPSceneRef scene);
    TKPStatus (*info)(TKPSceneRef scene, TKPSceneInfo *info);
    TKPStatus (*enumerate)(bool (*callback)(void *context, TKPSceneRef scene, const TKPSceneInfo *info), void *context);
    TKPStatus (*enumerateWindows)(TKPSceneRef scene, bool (*callback)(void *context, TKPWindowRef window), void *context);
} TKPScenesInterface;
#ifdef __cplusplus
}
#endif
#endif
