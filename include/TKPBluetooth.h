/*
 * Bluetooth for a platform. Low Energy: scanning, connecting and GATT as a
 * central, and advertising as a peripheral. Classic (BR/EDR), in the table's
 * optional `classic` member: inquiries, pairing, service records, and RFCOMM
 * and L2CAP channels. An optional extension of the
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

/*
 * Classic Bluetooth. A device is named by its address, as text such as
 * "11:22:33:44:55:66", and a service by UUID text.
 */

/** The computer's own controller. */
typedef struct TKPBluetoothController {
    uint32_t size;
    /** Empty if the platform doesn't tell it. */
    const char *address;
    const char *name;
    /** The 24-bit class of device, or 0 if it isn't known. */
    uint32_t deviceClass;
    bool powered;
    /** Whether other devices' inquiries find it. */
    bool discoverable;
} TKPBluetoothController;

/** What is known of another device. */
typedef struct TKPBluetoothDevice {
    uint32_t size;
    const char *address;
    /** Null until it is known. */
    const char *name;
    uint32_t deviceClass;
    /** The signal's strength in dBm, if `rssiKnown`. */
    int32_t rssi;
    bool rssiKnown;
    bool paired;
    bool connected;
    /** The services it was last known to offer, as UUID texts. */
    const char *const *services;
    size_t serviceCount;
} TKPBluetoothDevice;

/** What a device being paired needs of the user. */
typedef TKP_ENUM(int32_t, TKPBluetoothPairingKind) {
    /** The device's PIN: answered with its text. */
    kTKPBluetoothPairingPIN = 1,
    /** The number the device shows: answered with it. */
    kTKPBluetoothPairingPasskey = 2,
    /** Whether the device shows the same number as `passkey`. */
    kTKPBluetoothPairingConfirm = 3,
    /** Whether the device may pair, with nothing to compare. */
    kTKPBluetoothPairingAuthorize = 4,
    /** `passkey` is to be typed on the device. There is no answer to give. */
    kTKPBluetoothPairingDisplayPasskey = 5,
    /** `pin` is to be typed on the device. There is no answer to give. */
    kTKPBluetoothPairingDisplayPIN = 6,
};

typedef TKP_ENUM(int32_t, TKPBluetoothProtocol) {
    /** Numbered by server channel, 1 to 30. */
    kTKPBluetoothProtocolRFCOMM = 1,
    /** Numbered by protocol/service multiplexer (PSM). */
    kTKPBluetoothProtocolL2CAP = 2,
};

/** A service record: an SDP data element sequence of attribute numbers and values, as the protocol encodes it. */
typedef struct TKPBluetoothServiceRecord {
    const uint8_t *bytes;
    size_t length;
} TKPBluetoothServiceRecord;

/** A channel that opened, or didn't. */
typedef struct TKPBluetoothChannel {
    uint32_t size;
    /** The token of the `openChannel` it answers, or 0 for one that the device opened. */
    uint64_t request;
    const char *device;
    TKPBluetoothProtocol protocol;
    uint16_t number;
    /** The largest packets, in bytes, or 0 if the platform doesn't tell. */
    uint16_t incomingMTU;
    uint16_t outgoingMTU;
    /**
     * With a status of success, a connected descriptor that belongs to the
     * handler from then on; closing it closes the channel. An RFCOMM channel
     * is a stream of bytes; with L2CAP each read or write is one packet. The
     * handler sets whether it blocks. Otherwise -1.
     */
    int fd;
    TKPStatus status;
} TKPBluetoothChannel;

/** What the framework supplies to hear of classic Bluetooth. Any member may be null; pointers are borrowed for the call. */
typedef struct TKPBluetoothClassicHandler {
    uint32_t size;
    void *context;
    /** The controller came, went or changed: `controller` tells how it is now. */
    void (*controllerChanged)(void *context);
    /** Something about a device changed, such as its connection, pairing or name. */
    void (*deviceChanged)(void *context, const TKPBluetoothDevice *device);
    /** The platform forgot a device. */
    void (*deviceRemoved)(void *context, const char *device);
    /** An inquiry had an answer. The same device may be found more than once. */
    void (*deviceFound)(void *context, const TKPBluetoothDevice *device);
    /** The inquiry ended other than by `stopInquiry`. */
    void (*inquiryFinished)(void *context, TKPStatus status);
    void (*connected)(void *context, uint64_t request, const char *device, TKPStatus status);
    void (*paired)(void *context, uint64_t request, const char *device, TKPStatus status);
    /**
     * A device being paired needs the user. `pairing` is what `replyPairing`
     * takes. Without this member, or an answer in 30 seconds, it is refused.
     */
    void (*pairingRequested)(void *context, uint64_t pairing, const char *device, TKPBluetoothPairingKind kind, uint32_t passkey, const char *pin);
    /** A request to the user is over without an answer: it was withdrawn, or took too long. */
    void (*pairingEnded)(void *context, uint64_t pairing);
    void (*recordsFound)(void *context, uint64_t request, const char *device, const TKPBluetoothServiceRecord *records, size_t count, TKPStatus status);
    /** `record` is what `unpublishRecord` takes. */
    void (*recordPublished)(void *context, uint64_t request, uint64_t record, TKPStatus status);
    /** `number` is the one that is listened on, also when the platform chose it. */
    void (*listening)(void *context, uint64_t request, TKPBluetoothProtocol protocol, uint16_t number, TKPStatus status);
    /** Without this member, channels that open are closed. */
    void (*channelOpened)(void *context, const TKPBluetoothChannel *channel);
} TKPBluetoothClassicHandler;

/**
 * Classic Bluetooth. A member is null if the platform can't do it. The
 * platform tells of changes, and takes requests that finish later, while a
 * handler is set.
 */
typedef struct TKPBluetoothClassicInterface {
    uint32_t size;
    void (*setHandler)(const TKPBluetoothClassicHandler *handler);

    /** Calls `visit` once, before returning, with the controller; unavailable without one. */
    TKPStatus (*controller)(void (*visit)(void *context, const TKPBluetoothController *controller), void *context);
    TKPStatus (*setPowered)(bool powered);
    TKPStatus (*setName)(const char *name);
    TKPStatus (*setDiscoverable)(bool discoverable);

    /** Calls `visit`, before returning, with each device that the platform knows. */
    TKPStatus (*devices)(void (*visit)(void *context, const TKPBluetoothDevice *device), void *context);
    /** Looks for devices until `stopInquiry`, or until the platform ends it. */
    TKPStatus (*startInquiry)(void);
    void (*stopInquiry)(void);

    TKPStatus (*connect)(uint64_t request, const char *device);
    /** Ends the connection to a device, with every channel to it. */
    TKPStatus (*disconnect)(const char *device);

    TKPStatus (*pair)(uint64_t request, const char *device);
    TKPStatus (*cancelPairing)(const char *device);
    /** Forgets a pairing. */
    TKPStatus (*unpair)(const char *device);
    /** Answers `pairingRequested`. `pin` and `passkey` are read only for the kinds that ask for them. */
    TKPStatus (*replyPairing)(uint64_t pairing, bool accepted, const char *pin, uint32_t passkey);

    /** Asks a device for its records of a service, or for all that are public if `service` is null. */
    TKPStatus (*findRecords)(uint64_t request, const char *device, const char *service);
    TKPStatus (*publishRecord)(uint64_t request, const TKPBluetoothServiceRecord *record);
    TKPStatus (*unpublishRecord)(uint64_t record);

    /**
     * Opens a channel by its number. With a number of 0, an RFCOMM channel
     * is the one that the device's record of `service` names.
     */
    TKPStatus (*openChannel)(uint64_t request, const char *device, TKPBluetoothProtocol protocol, uint16_t number, const char *service, bool encryptionRequired);
    /** Accepts channels that devices open. The platform chooses the number if it is 0. */
    TKPStatus (*listen)(uint64_t request, TKPBluetoothProtocol protocol, uint16_t number, bool encryptionRequired);
    TKPStatus (*stopListening)(TKPBluetoothProtocol protocol, uint16_t number);
} TKPBluetoothClassicInterface;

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
    /** Optional classic Bluetooth, with a handler of its own. */
    const TKPBluetoothClassicInterface *classic;
} TKPBluetoothInterface;

#ifdef __cplusplus
}
#endif

#endif
