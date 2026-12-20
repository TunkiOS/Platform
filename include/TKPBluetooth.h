/*
 * Bluetooth Low Energy for a platform: scanning, connecting and GATT as a
 * central, and advertising as a peripheral. An optional extension of the
 * platform layer, named "org.tunki.bluetooth": a platform without a radio, or without
 * a backend yet, returns null for it.
 *
 * Devices and attributes are named by strings: a device by its address or a
 * platform identifier, services and characteristics by UUID text ("180D" or
 * a full 128-bit form). A call that starts work takes a request token the
 * caller chose, and the handler names that token when the work is done.
 * Handler callbacks run inside `pumpEvents`.
 */
#ifndef kTKPBluetoothStateH
#define kTKPBluetoothStateH

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPBluetoothExtension "org.tunki.bluetooth"
#define kTKPBluetoothVersion 1

typedef TKP_ENUM(int32_t, TKPBluetoothState) {
    kTKPBluetoothStateUnknown = 0,
    kTKPBluetoothStateUnsupported = 1,
    kTKPBluetoothStateUnauthorized = 2,
    kTKPBluetoothStatePoweredOff = 3,
    kTKPBluetoothStatePoweredOn = 4,
};

/** What the framework supplies to hear from the radio. Any member may be null. */
typedef struct TKPBluetoothHandler {
    uint32_t size;
    void *context;
    void (*stateChanged)(void *context, TKPBluetoothState state);
    /** A device was seen while scanning; `advertisement` is its raw advertising data. */
    void (*deviceDiscovered)(void *context, const char *device, const char *name, int32_t rssi, const uint8_t *advertisement, size_t length);
    /** A connect request finished; the status says how. A lost connection comes as a disconnect. */
    void (*connected)(void *context, uint64_t request, const char *device, TKPStatus status);
    void (*disconnected)(void *context, const char *device, TKPStatus reason);
    /** The services a device offers, as a list of UUID texts, after `discoverServices`. */
    void (*servicesDiscovered)(void *context, uint64_t request, const char *device, const char *const *services, size_t count, TKPStatus status);
    /** The characteristics of a service, with each one's properties as GATT's property bits. */
    void (*characteristicsDiscovered)(void *context, uint64_t request, const char *device, const char *service, const char *const *characteristics, const uint8_t *properties, size_t count, TKPStatus status);
    /** A read finished, or a notification arrived (`request` is 0 then). */
    void (*valueUpdated)(void *context, uint64_t request, const char *device, const char *characteristic, const uint8_t *value, size_t length, TKPStatus status);
    /** A write that asked for a response finished. */
    void (*writeFinished)(void *context, uint64_t request, const char *device, const char *characteristic, TKPStatus status);
    /** The fixed ATT bearer's negotiated MTU, in either connection role. */
    void (*mtuChanged)(void *context, const char *device, uint16_t mtu);
} TKPBluetoothHandler;

/** GATT property bits of a characteristic. */
typedef TKP_OPTIONS(uint8_t, TKPGATTProperties) {
    kTKPGATTRead = 1 << 1,
    kTKPGATTWriteWithoutResponse = 1 << 2,
    kTKPGATTWrite = 1 << 3,
    kTKPGATTNotify = 1 << 4,
    kTKPGATTIndicate = 1 << 5,
};

/** A characteristic a peripheral publishes. */
typedef struct TKPGATTCharacteristic {
    const char *uuid;
    TKPGATTProperties properties;
} TKPGATTCharacteristic;

typedef struct TKPGATTService {
    const char *uuid;
    bool primary;
    const TKPGATTCharacteristic *characteristics;
    size_t count;
} TKPGATTService;

/**
 * Requests from a remote central to a published characteristic. A read
 * fills `value` (up to `capacity`) and returns its length, or a negative
 * number to refuse; a write returns whether it was accepted.
 */
typedef struct TKPBluetoothServerHandler {
    uint32_t size;
    void *context;
    int32_t (*read)(void *context, const char *central, const char *characteristic, uint8_t *value, size_t capacity);
    bool (*write)(void *context, const char *central, const char *characteristic, const uint8_t *value, size_t length);
    void (*subscriptionChanged)(void *context, const char *central, const char *characteristic, bool subscribed);
    void (*centralDisconnected)(void *context, const char *central);
    /** Asynchronous publication completed. */
    void (*servicesPublished)(void *context, uint64_t request, TKPStatus status);
} TKPBluetoothServerHandler;

/** An opaque attribute instance scoped to the current connected peer and database. */
typedef uint64_t TKPGATTAttributeID;

typedef TKP_ENUM(uint8_t, TKPGATTAttributeKind) {
    kTKPGATTServiceInstance = 1,
    kTKPGATTCharacteristicInstance = 2,
    kTKPGATTDescriptorInstance = 3,
};

/** The attribute's UUID is metadata; its instance ID is the operation target. */
typedef struct TKPGATTAttributeInstance {
    TKPGATTAttributeID identifier;
    TKPGATTAttributeKind kind;
    const char *uuid;
    TKPGATTProperties properties;
    bool primary;
} TKPGATTAttributeInstance;

/** A platform status and, when available, the native protocol error domain and code. */
typedef struct TKPGATTResult {
    TKPStatus status;
    const char *domain;
    int64_t code;
} TKPGATTResult;

/** Instance-aware GATT client events. All pointers are borrowed for the duration of the callback. */
typedef struct TKPGATTClientHandler {
    uint32_t size;
    void *context;
    void (*discovered)(void *context, uint64_t request, const char *device, TKPGATTAttributeID parent, TKPGATTAttributeKind kind, const TKPGATTAttributeInstance *attributes, size_t count, TKPGATTResult result);
    void (*valueUpdated)(void *context, uint64_t request, const char *device, TKPGATTAttributeID attribute, const uint8_t *value, size_t length, TKPGATTResult result);
    void (*writeFinished)(void *context, uint64_t request, const char *device, TKPGATTAttributeID attribute, TKPGATTResult result);
    void (*notificationsChanged)(void *context, uint64_t request, const char *device, TKPGATTAttributeID characteristic, bool enabled, TKPGATTResult result);
    /** The peer's previous instance IDs are invalid and discovery must be repeated. */
    void (*databaseInvalidated)(void *context, const char *device);
    /** Signal strength in dBm, or 127 when the controller has no reading. */
    void (*rssiRead)(void *context, uint64_t request, const char *device, int32_t rssi, TKPGATTResult result);
} TKPGATTClientHandler;

/** Instance-aware GATT client operations, available when the provider implements instance-aware GATT. */
typedef struct TKPGATTClientInterface {
    uint32_t size;
    void (*setHandler)(const TKPGATTClientHandler *handler);
    TKPStatus (*discoverServices)(uint64_t request, const char *device, bool primary);
    TKPStatus (*discoverIncludedServices)(uint64_t request, const char *device, TKPGATTAttributeID service);
    TKPStatus (*discoverCharacteristics)(uint64_t request, const char *device, TKPGATTAttributeID service);
    TKPStatus (*discoverDescriptors)(uint64_t request, const char *device, TKPGATTAttributeID characteristic);
    TKPStatus (*read)(uint64_t request, const char *device, TKPGATTAttributeID attribute, uint16_t offset);
    TKPStatus (*write)(uint64_t request, const char *device, TKPGATTAttributeID attribute, uint16_t offset, const uint8_t *value, size_t length, bool withResponse);
    TKPStatus (*setNotifications)(uint64_t request, const char *device, TKPGATTAttributeID characteristic, bool enabled);
    TKPStatus (*readRSSI)(uint64_t request, const char *device);
} TKPGATTClientInterface;

/** Attribute permissions supported by the host's local GATT database. */
typedef TKP_OPTIONS(uint8_t, TKPGATTAttributePermissions) {
    kTKPGATTAttributeRead = 1 << 0,
    kTKPGATTAttributeWrite = 1 << 1,
    kTKPGATTAttributeReadEncrypted = 1 << 2,
    kTKPGATTAttributeWriteEncrypted = 1 << 3,
    kTKPGATTAttributeReadAuthenticated = 1 << 4,
    kTKPGATTAttributeWriteAuthenticated = 1 << 5,
    kTKPGATTAttributeAuthorized = 1 << 6,
};

/** A characteristic or descriptor's client-assigned, unique local identity. */
typedef struct TKPGATTLocalAttribute {
    TKPGATTAttributeID identifier;
    const char *uuid;
    TKPGATTAttributePermissions permissions;
    const uint8_t *value;
    size_t length;
} TKPGATTLocalAttribute;

typedef struct TKPGATTLocalCharacteristic {
    TKPGATTLocalAttribute attribute;
    TKPGATTProperties properties;
    const TKPGATTLocalAttribute *descriptors;
    size_t descriptorCount;
} TKPGATTLocalCharacteristic;

typedef struct TKPGATTLocalService {
    TKPGATTAttributeID identifier;
    const char *uuid;
    bool primary;
    const TKPGATTLocalCharacteristic *characteristics;
    size_t characteristicCount;
    /** IDs of services already published in this session. */
    const TKPGATTAttributeID *includedServices;
    size_t includedServiceCount;
} TKPGATTLocalService;

/** The complete resulting value of an attribute in an atomic remote write. */
typedef struct TKPGATTLocalWrite {
    TKPGATTAttributeID attribute;
    const uint8_t *value;
    size_t length;
} TKPGATTLocalWrite;

/** Asynchronous server requests. Transaction IDs remain valid until answered or expired. */
typedef struct TKPGATTServerHandler {
    uint32_t size;
    void *context;
    void (*published)(void *context, uint64_t request, TKPGATTAttributeID service, TKPGATTResult result);
    void (*unpublished)(void *context, uint64_t request, TKPGATTAttributeID service, TKPGATTResult result);
    void (*read)(void *context, const char *transaction, const char *central, TKPGATTAttributeID attribute, uint16_t offset, size_t maximumLength);
    void (*write)(void *context, const char *transaction, const char *central, const TKPGATTLocalWrite *writes, size_t count, bool prepared);
    void (*subscriptionChanged)(void *context, const char *central, TKPGATTAttributeID characteristic, uint16_t configuration);
    void (*centralDisconnected)(void *context, const char *central);
    void (*notificationFinished)(void *context, uint64_t request, const char *central, TKPGATTAttributeID characteristic, TKPGATTResult result);
    /** A pending notification completed and capacity may be available. */
    void (*notificationCapacityChanged)(void *context);
} TKPGATTServerHandler;

/** Instance-aware local GATT services and deferred responses. */
typedef struct TKPGATTServerInterface {
    uint32_t size;
    void (*setHandler)(const TKPGATTServerHandler *handler);
    TKPStatus (*publish)(uint64_t request, const TKPGATTLocalService *service);
    TKPStatus (*unpublish)(uint64_t request, TKPGATTAttributeID service);
    TKPStatus (*respond)(const char *transaction, uint8_t status, const uint8_t *value, size_t length);
    /** Notify a subscribed central, choosing the negotiated indication/notification mode. */
    TKPStatus (*notify)(uint64_t request, const char *central, TKPGATTAttributeID characteristic, const uint8_t *value, size_t length);
    /** Preflight a batch on the platform event queue. No notification is sent by this call. */
    TKPStatus (*canNotify)(const char *const *centrals, size_t count, TKPGATTAttributeID characteristic, size_t length);
} TKPGATTServerInterface;

/** LE credit-based L2CAP channels as connected local byte streams. */
typedef struct TKPL2CAPHandler {
    uint32_t size;
    void *context;
    void (*published)(void *context, uint64_t request, uint16_t psm, TKPStatus status);
    void (*unpublished)(void *context, uint64_t request, uint16_t psm, TKPStatus status);
    /** A successful callback transfers ownership of fd to the caller.
     * Incoming channels have request zero. Closing fd closes the LE channel. */
    void (*opened)(void *context, uint64_t request, const char *device, uint16_t psm, int fd, TKPStatus status);
} TKPL2CAPHandler;

typedef struct TKPL2CAPInterface {
    uint32_t size;
    void (*setHandler)(const TKPL2CAPHandler *handler);
    TKPStatus (*publish)(uint64_t request, bool encryptionRequired);
    TKPStatus (*unpublish)(uint64_t request, uint16_t psm);
    TKPStatus (*open)(uint64_t request, const char *device, uint16_t psm);
} TKPL2CAPInterface;

typedef struct TKPBluetoothInterface {
    uint32_t size;
    uint32_t version;

    void (*setHandler)(const TKPBluetoothHandler *handler);
    TKPBluetoothState (*state)(void);

    /** Scanning: only devices advertising one of the services, or any with a count of zero. */
    TKPStatus (*startScan)(const char *const *services, size_t count, bool allowDuplicates);
    void (*stopScan)(void);

    TKPStatus (*connect)(uint64_t request, const char *device);
    void (*disconnect)(const char *device);
    /** The largest write without response a connection takes in one piece. */
    size_t (*maximumWriteLength)(const char *device);

    TKPStatus (*discoverServices)(uint64_t request, const char *device);
    TKPStatus (*discoverCharacteristics)(uint64_t request, const char *device, const char *service);
    TKPStatus (*read)(uint64_t request, const char *device, const char *characteristic);
    TKPStatus (*write)(uint64_t request, const char *device, const char *characteristic, const uint8_t *value, size_t length, bool withResponse);
    TKPStatus (*setNotifications)(const char *device, const char *characteristic, bool enabled);

    /**
     * Peripheral role. The GATT table is published whole, with the
     * characteristics' values served by the handler below, then advertised.
     */
    void (*setServerHandler)(const TKPBluetoothServerHandler *handler);
    TKPStatus (*publishServices)(const TKPGATTService *services, size_t count);
    void (*unpublishServices)(void);
    TKPStatus (*startAdvertising)(const char *localName, const char *const *services, size_t count);
    void (*stopAdvertising)(void);
    /** Sends a notification or indication of a characteristic's new value to the subscribed centrals. */
    TKPStatus (*notify)(const char *characteristic, const uint8_t *value, size_t length);
    /** Publishes services and reports readiness to the server handler. */
    TKPStatus (*publishServicesAsync)(uint64_t request, const TKPGATTService *services, size_t count);
    /** Optional instance-aware GATT client and server tables. */
    const TKPGATTClientInterface *gattClient;
    const TKPGATTServerInterface *gattServer;
    /** Optional LE credit-based L2CAP stream operations. */
    const TKPL2CAPInterface *l2cap;
} TKPBluetoothInterface;

#ifdef __cplusplus
}
#endif

#endif
