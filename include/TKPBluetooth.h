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
#define kTKPBluetoothPublishVersion 2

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
    /** Version 2: asynchronous publication completed. */
    void (*servicesPublished)(void *context, uint64_t request, TKPStatus status);
} TKPBluetoothServerHandler;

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
    /** Version 2: publishes services and reports readiness to the server handler. */
    TKPStatus (*publishServicesAsync)(uint64_t request, const TKPGATTService *services, size_t count);
} TKPBluetoothInterface;

#ifdef __cplusplus
}
#endif

#endif
