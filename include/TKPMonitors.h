/* Display discovery, identity and system-wide configuration. */
#ifndef TKP_MONITORS_H
#define TKP_MONITORS_H
#include "TKP.h"
#ifdef __cplusplus
extern "C" {
#endif
#define kTKPMonitorsExtension "org.tunki.monitors"
#define kTKPMonitorsVersion 1

typedef uint64_t TKPMonitorID;
typedef uint64_t TKPMonitorModeID;
#define kTKPInvalidMonitor ((TKPMonitorID)0)
#define kTKPInvalidMonitorMode ((TKPMonitorModeID)0)

typedef TKP_OPTIONS(uint32_t, TKPMonitorCapabilities) {
    kTKPMonitorCapabilityModes = 1 << 0,
    kTKPMonitorCapabilityWindowPreference = 1 << 1,
    kTKPMonitorCapabilityPresentation = 1 << 2,
    kTKPMonitorCapabilityInteractive = 1 << 3,
    kTKPMonitorCapabilityConfigureMode = 1 << 4,
    kTKPMonitorCapabilityConfigurePosition = 1 << 5,
    kTKPMonitorCapabilityConfigureScale = 1 << 6,
    kTKPMonitorCapabilityConfigureRotation = 1 << 7,
    kTKPMonitorCapabilityConfigurePrimary = 1 << 8,
    kTKPMonitorCapabilityConfigureEnabled = 1 << 9,
    kTKPMonitorCapabilityConfigureMirror = 1 << 10,
    kTKPMonitorCapabilityTemporary = 1 << 11,
    kTKPMonitorCapabilityPersistent = 1 << 12,
};

typedef TKP_OPTIONS(uint32_t, TKPMonitorFields) {
    kTKPMonitorFieldBounds = 1 << 0,
    kTKPMonitorFieldWorkArea = 1 << 1,
    kTKPMonitorFieldPixels = 1 << 2,
    kTKPMonitorFieldScale = 1 << 3,
    kTKPMonitorFieldRefresh = 1 << 4,
    kTKPMonitorFieldRotation = 1 << 5,
    kTKPMonitorFieldPrimary = 1 << 6,
    kTKPMonitorFieldEnabled = 1 << 7,
    kTKPMonitorFieldMirror = 1 << 8,
};

typedef TKP_ENUM(int32_t, TKPMonitorKind) {
    kTKPMonitorKindUnknown = 0,
    kTKPMonitorKindBuiltIn = 1,
    kTKPMonitorKindExternal = 2,
    kTKPMonitorKindVirtual = 3,
};

typedef TKP_ENUM(int32_t, TKPMonitorRotation) {
    kTKPMonitorRotationNormal = 0,
    kTKPMonitorRotation90 = 1,
    kTKPMonitorRotation180 = 2,
    kTKPMonitorRotation270 = 3,
    kTKPMonitorRotationFlipped = 4,
    kTKPMonitorRotationFlipped90 = 5,
    kTKPMonitorRotationFlipped180 = 6,
    kTKPMonitorRotationFlipped270 = 7,
};

typedef struct TKPMonitorMode {
    uint32_t size;
    TKPMonitorModeID identifier;
    uint32_t width, height;
    double refreshRate;
    bool preferred;
} TKPMonitorMode;

typedef struct TKPMonitorInfo {
    uint32_t size;
    TKPMonitorID identifier;
    const char *name;
    TKPMonitorKind kind;
    TKPMonitorFields fields;
    TKPMonitorCapabilities capabilities;
    TKPRect bounds, workArea;
    uint32_t pixelWidth, pixelHeight;
    double scale, refreshRate;
    TKPMonitorRotation rotation;
    bool primary, enabled;
    /** Identifier of the source display, or zero when not mirrored. */
    TKPMonitorID mirrorSource;
    TKPMonitorModeID currentMode;
    const TKPMonitorMode *modes;
    size_t modeCount;
} TKPMonitorInfo;

/** Immutable until destroySnapshot. IDs are valid only within a PAL session. */
typedef struct TKPMonitorSnapshot {
    uint32_t size;
    uint64_t revision;
    TKPMonitorCapabilities capabilities;
    const TKPMonitorInfo *monitors;
    size_t count;
} TKPMonitorSnapshot;

typedef struct TKPMonitorConfiguration {
    uint32_t size;
    TKPMonitorID monitor;
    /** Only fields present in this mask are changed. */
    TKPMonitorCapabilities changes;
    TKPMonitorModeID mode;
    TKPPoint position;
    double scale;
    TKPMonitorRotation rotation;
    bool primary, enabled;
    TKPMonitorID mirrorSource;
} TKPMonitorConfiguration;

typedef TKP_ENUM(int32_t, TKPMonitorOperation) {
    kTKPMonitorOperationValidate = 0,
    kTKPMonitorOperationTemporary = 1,
    kTKPMonitorOperationPersistent = 2,
    kTKPMonitorOperationConfirm = 3,
    kTKPMonitorOperationRollback = 4,
};

typedef TKP_ENUM(int32_t, TKPMonitorResult) {
    kTKPMonitorResultSuccess = 0,
    kTKPMonitorResultUnsupported = 1,
    kTKPMonitorResultInvalid = 2,
    kTKPMonitorResultDenied = 3,
    kTKPMonitorResultStale = 4,
    kTKPMonitorResultUnavailable = 5,
    kTKPMonitorResultCanceled = 6,
    kTKPMonitorResultFailed = 7,
};

typedef struct TKPMonitorRequest {
    uint32_t size;
    TKPMonitorOperation operation;
    uint64_t revision;
    const TKPMonitorConfiguration *configurations;
    size_t configurationCount;
    /** Confirm or rollback uses the token returned by Temporary. */
    uint64_t transaction;
    /** Seconds before automatic rollback; zero selects provider default. */
    double confirmationDuration;
    /** Confirm makes a temporary configuration persistent when requested and supported. */
    bool persist;
} TKPMonitorRequest;

typedef struct TKPMonitorReply {
    uint32_t size;
    TKPMonitorResult result;
    uint64_t transaction;
    /** Borrowed snapshot of actual topology, valid during completion. */
    const TKPMonitorSnapshot *actual;
} TKPMonitorReply;

typedef void (*TKPMonitorCompletion)(void *context, uint64_t request, const TKPMonitorReply *reply);

typedef struct TKPMonitorsInterface {
    uint32_t size;
    uint32_t version;
    /** Re-query after kTKPEventDisplaysChanged; retained snapshots remain immutable. */
    TKPStatus (*copySnapshot)(const TKPMonitorSnapshot **snapshot);
    void (*destroySnapshot)(const TKPMonitorSnapshot *snapshot);
    /** Requests copy all inputs. Accepted requests complete exactly once in pumpEvents. */
    TKPStatus (*configure)(uint64_t request, const TKPMonitorRequest *configuration, TKPMonitorCompletion completion, void *context);
    void (*cancel)(uint64_t request);
} TKPMonitorsInterface;
#ifdef __cplusplus
}
#endif
#endif
