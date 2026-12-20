/* Versioned Bluetooth XPC protocol. Only the event pump touches the device
 * table and outstanding operations. The XPC queue retains incoming messages
 * for that pump, keeping all framework callbacks on the PAL thread. */
#include <CoreFoundation/CoreFoundation.h>

typedef enum {
    NativeIgnore, NativeConnect, NativeMTU, NativeServices, NativeCharacteristics,
    NativeRead, NativeWrite, NativeDescriptors, NativeSubscribe, NativeDisconnect, NativePublish,
    NativeInstanceServices, NativeInstanceIncluded, NativeInstanceCharacteristics, NativeInstanceDescriptors,
    NativeInstanceRead, NativeInstanceWrite, NativeInstanceSubscribeDiscovery, NativeInstanceSubscribe, NativeInstanceRSSI,
    NativeLocalPublish, NativeLocalUnpublish, NativeLocalNotify,
    NativeChannelPublish, NativeChannelUnpublish, NativeChannelOpen, NativeChannelInfo, NativeChannelSend, NativeChannelReceive
} NativeOperation;

typedef struct NativeRequest {
    struct NativeRequest *next;
    uint64_t id, token;
    TKPGATTAttributeID instance;
    uint64_t instanceEpoch;
    NativeOperation operation;
    char *device, *attribute;
    bool enabled;
    CFTypeRef publication;
    double deadline;
} NativeRequest;

typedef struct NativeDevice {
    struct NativeDevice *next;
    char *identifier;
    CFStringRef connection;
    CFMutableDictionaryRef services, characteristics, instances;
    uint64_t instanceEpoch;
    size_t mtu;
    bool central;
} NativeDevice;

typedef struct NativePublishedCharacteristic {
    struct NativePublishedCharacteristic *next;
    uint16_t handle;
    char *uuid;
    uint8_t properties;
} NativePublishedCharacteristic;
typedef struct NativePublication {
    struct NativePublication *next;
    uint16_t handle;
    NativePublishedCharacteristic *characteristics;
} NativePublication;
typedef struct NativeSubscription {
    struct NativeSubscription *next;
    char *peer;
    uint16_t handle, configuration;
} NativeSubscription;

static TKPBluetoothServerHandler native_server_handler;
static NativePublication *native_publications;
static NativeSubscription *native_subscriptions;
static unsigned native_publish_pending;
static uint64_t native_publish_token;
static bool native_publish_failed, native_publish_cancelled;
static bool bluetooth_native;
static uint64_t native_next_id;
static NativeRequest *native_requests;
static NativeDevice *native_devices;
static uint64_t native_instance_epoch;
static TKPGATTClientHandler native_gatt_handler;
static TKPGATTServerHandler native_gatt_server_handler;
static void native_local_clear(void);
static void native_channel_clear(void);
static void native_channel_disconnect(const char *peer);

static CFMutableDictionaryRef native_dictionary(void) {
    return CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}
static CFStringRef native_string(const char *value) {
    return value ? CFStringCreateWithCString(kCFAllocatorDefault, value, kCFStringEncodingUTF8) : NULL;
}
static char *native_copy_string(CFTypeRef value) {
    if (!value || CFGetTypeID(value) != CFStringGetTypeID()) return NULL;
    CFIndex length = CFStringGetMaximumSizeForEncoding(CFStringGetLength(value), kCFStringEncodingUTF8) + 1;
    if (length <= 0 || length > 65536) return NULL;
    char *text = malloc((size_t)length);
    if (text && !CFStringGetCString(value, text, length, kCFStringEncodingUTF8)) { free(text); text = NULL; }
    return text;
}
static CFTypeRef native_get(CFTypeRef object, CFStringRef key) {
    return object && CFGetTypeID(object) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(object, key) : NULL;
}
static CFIndex native_count(CFTypeRef array) {
    return array && CFGetTypeID(array) == CFArrayGetTypeID() ? CFArrayGetCount(array) : 0;
}
static int64_t native_integer(CFTypeRef value, int64_t fallback) {
    int64_t result;
    return value && CFGetTypeID(value) == CFNumberGetTypeID() && CFNumberGetValue(value, kCFNumberSInt64Type, &result) ? result : fallback;
}
static void native_put_string(CFMutableDictionaryRef fields, CFStringRef key, const char *text) {
    CFStringRef string = native_string(text);
    if (string) { CFDictionarySetValue(fields, key, string); CFRelease(string); }
}
static void native_put_integer(CFMutableDictionaryRef fields, CFStringRef key, int64_t number) {
    CFNumberRef value = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &number);
    if (value) { CFDictionarySetValue(fields, key, value); CFRelease(value); }
}
static void native_put_bytes(CFMutableDictionaryRef fields, CFStringRef key, const uint8_t *bytes, size_t length) {
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, bytes, (CFIndex)length);
    if (data) { CFDictionarySetValue(fields, key, data); CFRelease(data); }
}
static uint64_t native_send(CFStringRef operation, CFDictionaryRef fields, NativeOperation kind, uint64_t token,
                            const char *device, const char *attribute, bool enabled) {
    if (!bluetooth_native || !bluetooth_command) return 0;
    NativeRequest *request = calloc(1, sizeof *request);
    if (!request) return 0;
    request->id = ++native_next_id;
    if (!request->id) request->id = ++native_next_id;
    request->operation = kind;
    request->token = token;
    request->device = device ? strdup(device) : NULL;
    request->attribute = attribute ? strdup(attribute) : NULL;
    request->enabled = enabled;
    request->deadline = backend->monotonicTime() + 45;
    if ((device && !request->device) || (attribute && !request->attribute)) {
        free(request->device); free(request->attribute); free(request); return 0;
    }
    CFMutableDictionaryRef payload = native_dictionary();
    CFMutableDictionaryRef empty = fields ? NULL : native_dictionary();
    CFDictionarySetValue(payload, operation, fields ? fields : empty);
    CFDataRef encoded = CFPropertyListCreateData(kCFAllocatorDefault, payload, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    if (empty) CFRelease(empty);
    CFRelease(payload);
    if (!encoded) { free(request->device); free(request->attribute); free(request); return 0; }
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_uint64(message, "version", 1);
    xpc_dictionary_set_uint64(message, "request", request->id);
    xpc_dictionary_set_data(message, "payload", CFDataGetBytePtr(encoded), (size_t)CFDataGetLength(encoded));
    CFRelease(encoded);
    request->next = native_requests;
    native_requests = request;
    xpc_connection_send_message(bluetooth_command->connection, message);
    xpc_release(message);
    return request->id;
}
static void native_request_free(NativeRequest *request) {
    if (request->publication) CFRelease(request->publication);
    free(request->device); free(request->attribute); free(request);
}
static NativeRequest *native_take(uint64_t id) {
    NativeRequest **link = &native_requests;
    while (*link && (*link)->id != id) link = &(*link)->next;
    NativeRequest *request = *link;
    if (request) *link = request->next;
    return request;
}
static NativeDevice *native_find(const char *identifier) {
    for (NativeDevice *device = native_devices; identifier && device; device = device->next)
        if (!strcmp(device->identifier, identifier)) return device;
    return NULL;
}
static NativeDevice *native_find_connection(CFTypeRef connection) {
    for (NativeDevice *device = native_devices; connection && device; device = device->next)
        if (CFEqual(device->connection, connection)) return device;
    return NULL;
}
static void native_device_free(NativeDevice *device) {
    native_channel_disconnect(device->identifier);
    free(device->identifier);
    CFRelease(device->connection); CFRelease(device->services); CFRelease(device->characteristics); CFRelease(device->instances);
    free(device);
}
static NativeDevice *native_add(CFTypeRef link) {
    CFTypeRef connection = native_get(link, CFSTR("identifier"));
    char *identifier = native_copy_string(native_get(link, CFSTR("peer")));
    if (!identifier || !connection || CFGetTypeID(connection) != CFStringGetTypeID()) { free(identifier); return NULL; }
    NativeDevice *device = native_find(identifier);
    if (!device) {
        device = calloc(1, sizeof *device);
        if (!device) { free(identifier); return NULL; }
        device->identifier = identifier;
        device->next = native_devices;
        native_devices = device;
        device->services = native_dictionary(); device->characteristics = native_dictionary();
        device->instances = native_dictionary();
    } else {
        free(identifier);
        if (CFEqual(device->connection, connection)) return device;
        native_channel_disconnect(device->identifier);
        CFRelease(device->connection);
        CFDictionaryRemoveAllValues(device->services); CFDictionaryRemoveAllValues(device->characteristics);
        CFDictionaryRemoveAllValues(device->instances);
    }
    device->connection = CFRetain(connection);
    device->instanceEpoch = ++native_instance_epoch;
    device->mtu = 23;
    device->central = native_get(link, CFSTR("central")) == kCFBooleanTrue;
    return device;
}
static CFMutableDictionaryRef native_link_fields(NativeDevice *device) {
    if (!device) return NULL;
    CFMutableDictionaryRef fields = native_dictionary();
    CFDictionarySetValue(fields, CFSTR("connection"), device->connection);
    return fields;
}
static CFTypeRef native_lookup(CFDictionaryRef table, const char *uuid) {
    CFStringRef key = native_string(uuid);
    CFTypeRef value = key ? CFDictionaryGetValue(table, key) : NULL;
    if (key) CFRelease(key);
    return value;
}
static void native_cache(CFMutableDictionaryRef table, CFTypeRef value) {
    CFTypeRef uuid = native_get(value, CFSTR("uuid"));
    if (uuid && CFGetTypeID(uuid) == CFStringGetTypeID() && !CFDictionaryContainsKey(table, uuid)) CFDictionarySetValue(table, uuid, value);
}
static void native_free_publication(NativePublication *publication) {
    while (publication->characteristics) {
        NativePublishedCharacteristic *next = publication->characteristics->next;
        free(publication->characteristics->uuid); free(publication->characteristics); publication->characteristics = next;
    }
    free(publication);
}
static void native_free_subscription(NativeSubscription *subscription) { free(subscription->peer); free(subscription); }
static void native_clear_publications(void) {
    while (native_publications) { NativePublication *next = native_publications->next; native_free_publication(native_publications); native_publications = next; }
    while (native_subscriptions) { NativeSubscription *next = native_subscriptions->next; native_free_subscription(native_subscriptions); native_subscriptions = next; }
}
static void native_clear(void) {
    bluetooth_native = false;
    native_clear_publications();
    native_local_clear();
    native_channel_clear();
    native_publish_pending = 0;
    while (native_requests) { NativeRequest *next = native_requests->next; native_request_free(native_requests); native_requests = next; }
    while (native_devices) { NativeDevice *next = native_devices->next; native_device_free(native_devices); native_devices = next; }
}
static TKPStatus native_connect(uint64_t token, const char *device) {
    if (!device) return kTKPStatusInvalid;
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_string(fields, CFSTR("peer"), device);
    uint64_t sent = native_send(CFSTR("connect"), fields, NativeConnect, token, device, NULL, false);
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static void native_disconnect(const char *identifier) {
    NativeDevice *device = native_find(identifier);
    CFMutableDictionaryRef fields = native_link_fields(device);
    if (fields) { native_send(CFSTR("disconnect"), fields, NativeDisconnect, 0, identifier, NULL, false); CFRelease(fields); }
}
static TKPStatus native_discover(uint64_t token, const char *identifier, const char *service) {
    NativeDevice *device = native_find(identifier);
    CFMutableDictionaryRef fields = native_link_fields(device);
    if (!fields) return kTKPStatusUnavailable;
    CFStringRef operation = CFSTR("discoverServices");
    NativeOperation kind = NativeServices;
    if (service) {
        CFTypeRef value = native_lookup(device->services, service);
        if (!value) { CFRelease(fields); return kTKPStatusInvalid; }
        CFDictionarySetValue(fields, CFSTR("service"), value);
        operation = CFSTR("discoverCharacteristics"); kind = NativeCharacteristics;
    } else CFDictionarySetValue(fields, CFSTR("primary"), kCFBooleanTrue);
    uint64_t sent = native_send(operation, fields, kind, token, identifier, service, false);
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static TKPStatus native_attribute(uint64_t token, const char *identifier, const char *uuid, NativeOperation kind,
                                  const uint8_t *value, size_t length, bool flag) {
    NativeDevice *device = native_find(identifier);
    CFMutableDictionaryRef fields = native_link_fields(device);
    if (!fields) return kTKPStatusUnavailable;
    CFTypeRef characteristic = native_lookup(device->characteristics, uuid);
    CFTypeRef handle = native_get(characteristic, CFSTR("valueHandle"));
    if (!handle) { CFRelease(fields); return kTKPStatusInvalid; }
    CFStringRef operation = CFSTR("read");
    if (kind == NativeDescriptors) {
        operation = CFSTR("discoverDescriptors");
        CFDictionarySetValue(fields, CFSTR("characteristic"), characteristic);
    } else {
        CFDictionarySetValue(fields, CFSTR("handle"), handle);
        native_put_integer(fields, CFSTR("offset"), 0);
        if (kind == NativeWrite) {
            if (length > 512 || (!value && length)) { CFRelease(fields); return kTKPStatusInvalid; }
            operation = CFSTR("write");
            native_put_bytes(fields, CFSTR("value"), value, length);
            CFDictionarySetValue(fields, CFSTR("withResponse"), flag ? kCFBooleanTrue : kCFBooleanFalse);
        }
    }
    uint64_t sent = native_send(operation, fields, kind, token, identifier, uuid, flag);
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static TKPStatus native_scan(const char *const *services, size_t count, bool duplicates) {
    if (count > 128 || (count && !services)) return kTKPStatusInvalid;
    CFMutableArrayRef array = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
    for (size_t i = 0; i < count; i++) {
        CFStringRef uuid = native_string(services[i]);
        if (!uuid) { CFRelease(array); return kTKPStatusInvalid; }
        CFArrayAppendValue(array, uuid); CFRelease(uuid);
    }
    CFMutableDictionaryRef fields = native_dictionary();
    CFDictionarySetValue(fields, CFSTR("services"), array);
    CFDictionarySetValue(fields, CFSTR("duplicates"), duplicates ? kCFBooleanTrue : kCFBooleanFalse);
    uint64_t sent = native_send(CFSTR("startScan"), fields, NativeIgnore, 0, NULL, NULL, false);
    CFRelease(fields); CFRelease(array);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static void native_discovery_result(NativeRequest *request, CFTypeRef list, TKPStatus status) {
    NativeDevice *device = native_find(request->device);
    bool characteristics = request->operation == NativeCharacteristics;
    size_t count = (size_t)native_count(list);
    if (!device || count > 65535) { status = kTKPStatusUnavailable; count = 0; }
    char **uuids = count ? calloc(count, sizeof *uuids) : NULL;
    uint8_t *properties = count ? calloc(count, sizeof *properties) : NULL;
    if (count && (!uuids || !properties)) { status = kTKPStatusNoMemory; count = 0; }
    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        CFTypeRef entry = CFArrayGetValueAtIndex(list, (CFIndex)i);
        char *uuid = native_copy_string(native_get(entry, CFSTR("uuid")));
        if (!uuid) continue;
        native_cache(characteristics ? device->characteristics : device->services, entry);
        uuids[used] = uuid;
        properties[used++] = (uint8_t)native_integer(native_get(entry, CFSTR("properties")), 0);
    }
    if (characteristics && bluetooth_handler.characteristicsDiscovered)
        bluetooth_handler.characteristicsDiscovered(bluetooth_handler.context, request->token, request->device, request->attribute, (const char *const *)uuids, properties, used, status);
    else if (!characteristics && bluetooth_handler.servicesDiscovered)
        bluetooth_handler.servicesDiscovered(bluetooth_handler.context, request->token, request->device, (const char *const *)uuids, used, status);
    for (size_t i = 0; i < used; i++) free(uuids[i]);
    free(uuids); free(properties);
}
static void native_value(uint64_t token, const char *device, const char *uuid, CFTypeRef value, TKPStatus status) {
    CFDataRef data = value && CFGetTypeID(value) == CFDataGetTypeID() ? value : NULL;
    if (bluetooth_handler.valueUpdated)
        bluetooth_handler.valueUpdated(bluetooth_handler.context, token, device, uuid, data ? CFDataGetBytePtr(data) : NULL, data ? (size_t)CFDataGetLength(data) : 0, status);
}
static void native_drop_device(NativeDevice *device, TKPStatus status) {
    NativeDevice **link = &native_devices;
    while (*link && *link != device) link = &(*link)->next;
    if (!*link) return;
    *link = device->next;
    NativeSubscription **subscription = &native_subscriptions;
    while (*subscription) {
        if (!strcmp((*subscription)->peer, device->identifier)) {
            NativeSubscription *removed = *subscription;
            *subscription = removed->next;
            native_free_subscription(removed);
        } else subscription = &(*subscription)->next;
    }
    if (device->central && bluetooth_handler.disconnected)
        bluetooth_handler.disconnected(bluetooth_handler.context, device->identifier, status);
    if (!device->central && native_server_handler.centralDisconnected)
        native_server_handler.centralDisconnected(native_server_handler.context, device->identifier);
    if (!device->central && native_gatt_server_handler.centralDisconnected)
        native_gatt_server_handler.centralDisconnected(native_gatt_server_handler.context, device->identifier);
    native_device_free(device);
}
static void native_unpublish_handle(uint16_t handle) {
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_integer(fields, CFSTR("handle"), handle);
    native_send(CFSTR("unpublish"), fields, NativeIgnore, 0, NULL, NULL, false);
    CFRelease(fields);
}
static void native_unpublish(void) {
    native_publish_cancelled = native_publish_pending > 0;
    for (NativePublication *publication = native_publications; publication; publication = publication->next) native_unpublish_handle(publication->handle);
    native_clear_publications();
}
static NativePublishedCharacteristic *native_published_handle(uint16_t handle) {
    for (NativePublication *publication = native_publications; publication; publication = publication->next)
        for (NativePublishedCharacteristic *characteristic = publication->characteristics; characteristic; characteristic = characteristic->next)
            if (characteristic->handle == handle) return characteristic;
    return NULL;
}
static void native_published(NativeRequest *request, CFTypeRef payload, bool failed) {
    CFTypeRef registration = native_get(native_get(payload, CFSTR("registration")), CFSTR("_0"));
    CFTypeRef handles = native_get(registration, CFSTR("characteristics"));
    int64_t service = native_integer(native_get(registration, CFSTR("handle")), 0);
    if (!failed && service > 0 && service <= 65535 && native_count(handles) == native_count(request->publication) && !native_publish_cancelled) {
        NativePublication *publication = calloc(1, sizeof *publication);
        if (publication) {
            publication->handle = (uint16_t)service;
            for (CFIndex i = 0; i < native_count(handles); i++) {
                CFTypeRef definition = CFArrayGetValueAtIndex(request->publication, i);
                int64_t handle = native_integer(CFArrayGetValueAtIndex(handles, i), 0);
                NativePublishedCharacteristic *characteristic = calloc(1, sizeof *characteristic);
                if (!characteristic || handle <= 0 || handle > 65535) { free(characteristic); failed = true; break; }
                characteristic->uuid = native_copy_string(native_get(definition, CFSTR("uuid")));
                if (!characteristic->uuid) { free(characteristic); failed = true; break; }
                characteristic->handle = (uint16_t)handle;
                characteristic->properties = (uint8_t)native_integer(native_get(definition, CFSTR("properties")), 0);
                characteristic->next = publication->characteristics; publication->characteristics = characteristic;
            }
            if (!failed) { publication->next = native_publications; native_publications = publication; }
            else native_free_publication(publication);
        } else failed = true;
    } else failed = true;
    if (failed) { native_publish_failed = true; if (service > 0 && service <= 65535) native_unpublish_handle((uint16_t)service); }
    if (native_publish_pending && --native_publish_pending == 0) {
        if (native_publish_failed || native_publish_cancelled) native_unpublish();
        if (native_publish_token && native_server_handler.servicesPublished)
            native_server_handler.servicesPublished(native_server_handler.context, native_publish_token, native_publish_failed || native_publish_cancelled ? kTKPStatusUnavailable : kTKPStatusSuccess);
    }
}
#include "bluetooth_gatt_client.inc"
static void native_respond(CFTypeRef transaction, uint8_t status, const uint8_t *value, size_t length);
#include "bluetooth_gatt_server.inc"
#include "bluetooth_l2cap.inc"

static void native_reply(NativeRequest *request, CFTypeRef payload, bool failed) {
    if (native_instance_reply(request, payload, failed) || native_local_reply(request, payload, failed) || native_channel_reply(request, payload, failed)) return;
    TKPStatus status = failed ? kTKPStatusUnavailable : kTKPStatusSuccess;
    NativeDevice *device = native_find(request->device);
    switch (request->operation) {
        case NativeConnect: {
            if (!failed) device = native_add(native_get(native_get(payload, CFSTR("link")), CFSTR("_0")));
            if (device && !failed) {
                CFMutableDictionaryRef fields = native_link_fields(device);
                uint64_t sent = native_send(CFSTR("exchangeMTU"), fields, NativeMTU, request->token, device->identifier, NULL, false);
                CFRelease(fields);
                if (sent) break;
            }
            if (bluetooth_handler.connected) bluetooth_handler.connected(bluetooth_handler.context, request->token, request->device, device && !failed ? kTKPStatusSuccess : kTKPStatusUnavailable);
            break;
        }
        case NativeMTU:
            if (device && !failed) device->mtu = (size_t)native_integer(native_get(native_get(payload, CFSTR("mtu")), CFSTR("_0")), 23);
            if (bluetooth_handler.connected) bluetooth_handler.connected(bluetooth_handler.context, request->token, request->device, device && bluetooth_native ? kTKPStatusSuccess : kTKPStatusUnavailable);
            break;
        case NativeDisconnect:
            if (device && !failed) native_drop_device(device, kTKPStatusSuccess);
            break;
        case NativeServices: case NativeCharacteristics:
            native_discovery_result(request, native_get(native_get(payload, request->operation == NativeServices ? CFSTR("services") : CFSTR("characteristics")), CFSTR("_0")), status);
            break;
        case NativeRead:
            native_value(request->token, request->device, request->attribute, native_get(native_get(payload, CFSTR("data")), CFSTR("_0")), status);
            break;
        case NativeWrite:
            if (request->enabled && bluetooth_handler.writeFinished) bluetooth_handler.writeFinished(bluetooth_handler.context, request->token, request->device, request->attribute, status);
            break;
        case NativeDescriptors: {
            CFTypeRef descriptors = native_get(native_get(payload, CFSTR("descriptors")), CFSTR("_0"));
            CFTypeRef characteristic = device ? native_lookup(device->characteristics, request->attribute) : NULL;
            int64_t properties = native_integer(native_get(characteristic, CFSTR("properties")), 0);
            for (CFIndex i = 0; !failed && device && i < native_count(descriptors); i++) {
                CFTypeRef descriptor = CFArrayGetValueAtIndex(descriptors, i);
                CFTypeRef uuid = native_get(descriptor, CFSTR("uuid"));
                CFTypeRef handle = native_get(descriptor, CFSTR("handle"));
                if (!uuid || !handle || !CFEqual(uuid, CFSTR("2902"))) continue;
                CFMutableDictionaryRef fields = native_link_fields(device);
                CFDictionarySetValue(fields, CFSTR("descriptor"), handle);
                CFDictionarySetValue(fields, CFSTR("notifications"), request->enabled && (properties & kTKPGATTNotify) ? kCFBooleanTrue : kCFBooleanFalse);
                CFDictionarySetValue(fields, CFSTR("indications"), request->enabled && !(properties & kTKPGATTNotify) && (properties & kTKPGATTIndicate) ? kCFBooleanTrue : kCFBooleanFalse);
                native_send(CFSTR("subscribe"), fields, NativeSubscribe, 0, NULL, NULL, false);
                CFRelease(fields); break;
            }
            break;
        }
        case NativePublish: native_published(request, payload, failed); break;
        default: break;
    }
}
static void native_respond(CFTypeRef transaction, uint8_t status, const uint8_t *value, size_t length) {
    if (!transaction) return;
    CFMutableDictionaryRef fields = native_dictionary();
    CFDictionarySetValue(fields, CFSTR("transaction"), transaction);
    native_put_integer(fields, CFSTR("status"), status);
    if (value) native_put_bytes(fields, CFSTR("value"), value, length);
    native_send(CFSTR("respond"), fields, NativeIgnore, 0, NULL, NULL, false);
    CFRelease(fields);
}
static void native_server_event(CFTypeRef payload) {
    if (native_local_event(payload)) return;
    CFTypeRef fields = native_get(payload, CFSTR("serverRead"));
    if (fields) {
        CFTypeRef transaction = native_get(fields, CFSTR("transaction"));
        char *peer = native_copy_string(native_get(fields, CFSTR("peer")));
        NativePublishedCharacteristic *characteristic = native_published_handle((uint16_t)native_integer(native_get(fields, CFSTR("handle")), 0));
        char *uuid = characteristic ? strdup(characteristic->uuid) : NULL;
        uint8_t value[512];
        int32_t length = peer && uuid && native_server_handler.read ? native_server_handler.read(native_server_handler.context, peer, uuid, value, sizeof value) : -1;
        native_respond(transaction, length >= 0 && length <= 512 ? 0 : 2, length >= 0 && length <= 512 ? value : NULL, length >= 0 && length <= 512 ? (size_t)length : 0);
        free(uuid); free(peer); return;
    }
    fields = native_get(payload, CFSTR("serverWrite"));
    if (fields) {
        char *peer = native_copy_string(native_get(fields, CFSTR("peer")));
        CFTypeRef writes = native_get(fields, CFSTR("writes"));
        bool accepted = peer && native_server_handler.write;
        uint64_t generation = bluetooth_generation;
        for (CFIndex i = 0; accepted && i < native_count(writes); i++) {
            CFTypeRef write = CFArrayGetValueAtIndex(writes, i);
            NativePublishedCharacteristic *characteristic = native_published_handle((uint16_t)native_integer(native_get(write, CFSTR("handle")), 0));
            CFTypeRef value = native_get(write, CFSTR("value"));
            char *uuid = characteristic ? strdup(characteristic->uuid) : NULL;
            accepted = uuid && value && CFGetTypeID(value) == CFDataGetTypeID() && native_server_handler.write(native_server_handler.context, peer, uuid, CFDataGetBytePtr(value), (size_t)CFDataGetLength(value));
            free(uuid);
            if (generation != bluetooth_generation) { free(peer); return; }
        }
        native_respond(native_get(fields, CFSTR("transaction")), accepted ? 0 : 3, NULL, 0);
        free(peer); return;
    }
    fields = native_get(payload, CFSTR("subscription"));
    if (fields) {
        char *peer = native_copy_string(native_get(fields, CFSTR("peer")));
        uint16_t handle = (uint16_t)native_integer(native_get(fields, CFSTR("handle")), 0);
        uint16_t configuration = (uint16_t)native_integer(native_get(fields, CFSTR("configuration")), 0);
        NativePublishedCharacteristic *characteristic = native_published_handle(handle);
        if (!peer || !characteristic) { free(peer); return; }
        NativeSubscription **slot = &native_subscriptions;
        while (*slot && ((*slot)->handle != handle || strcmp((*slot)->peer, peer))) slot = &(*slot)->next;
        if (!configuration && *slot) { NativeSubscription *old = *slot; *slot = old->next; native_free_subscription(old); }
        else if (configuration && *slot) (*slot)->configuration = configuration;
        else if (configuration) {
            NativeSubscription *subscription = calloc(1, sizeof *subscription);
            if (subscription) {
                subscription->peer = strdup(peer); subscription->handle = handle; subscription->configuration = configuration;
                if (subscription->peer) { subscription->next = native_subscriptions; native_subscriptions = subscription; } else free(subscription);
            }
        }
        char *uuid = strdup(characteristic->uuid);
        if (uuid && native_server_handler.subscriptionChanged) native_server_handler.subscriptionChanged(native_server_handler.context, peer, uuid, configuration != 0);
        free(uuid); free(peer);
    }
}
static void native_event(CFTypeRef payload) {
    CFTypeRef fields = native_get(payload, CFSTR("adapter"));
    if (fields) { bluetooth_report_state(native_get(fields, CFSTR("_0")) ? kTKPBluetoothStatePoweredOn : kTKPBluetoothStatePoweredOff); return; }
    fields = native_get(payload, CFSTR("advertisement"));
    if (fields) {
        if (!bluetooth_scanning || !bluetooth_handler.deviceDiscovered) return;
        char *peer = native_copy_string(native_get(fields, CFSTR("peer")));
        char *name = native_copy_string(native_get(fields, CFSTR("name")));
        CFTypeRef value = native_get(fields, CFSTR("data"));
        CFDataRef data = value && CFGetTypeID(value) == CFDataGetTypeID() ? value : NULL;
        if (peer) bluetooth_handler.deviceDiscovered(bluetooth_handler.context, peer, name, (int32_t)native_integer(native_get(fields, CFSTR("rssi")), 127), data ? CFDataGetBytePtr(data) : NULL, data ? (size_t)CFDataGetLength(data) : 0);
        free(peer); free(name); return;
    }
    fields = native_get(payload, CFSTR("connected"));
    if (fields) { native_add(native_get(fields, CFSTR("_0"))); return; }
    fields = native_get(payload, CFSTR("disconnected"));
    if (fields) {
        NativeDevice *device = native_find_connection(native_get(fields, CFSTR("connection")));
        if (device) native_drop_device(device, kTKPStatusUnavailable);
        return;
    }
    fields = native_get(payload, CFSTR("mtuChanged"));
    if (fields) {
        NativeDevice *device = native_find_connection(native_get(fields, CFSTR("connection")));
        int64_t mtu = native_integer(native_get(fields, CFSTR("mtu")), 0);
        if (device && mtu >= 23 && mtu <= 517) {
            device->mtu = (size_t)mtu;
            if (bluetooth_handler.mtuChanged) bluetooth_handler.mtuChanged(bluetooth_handler.context, device->identifier, (uint16_t)mtu);
        }
        return;
    }
    if (native_channel_event(payload)) return;
    fields = native_get(payload, CFSTR("databaseChanged"));
    if (fields) {
        NativeDevice *device = native_find_connection(native_get(fields, CFSTR("connection")));
        if (device) native_instance_invalidate(device);
        return;
    }
    fields = native_get(payload, CFSTR("value"));
    if (fields) {
        NativeDevice *device = native_find_connection(native_get(fields, CFSTR("connection")));
        if (!device) return;
        int64_t handle = native_integer(native_get(fields, CFSTR("handle")), -1);
        uint64_t generation = bluetooth_generation;
        native_instance_notification(device, handle, native_get(fields, CFSTR("data")));
        if (generation != bluetooth_generation) return;
        device = native_find_connection(native_get(fields, CFSTR("connection")));
        if (!device) return;
        CFIndex count = CFDictionaryGetCount(device->characteristics);
        const void **values = count ? calloc((size_t)count, sizeof *values) : NULL;
        if (!values) return;
        CFDictionaryGetKeysAndValues(device->characteristics, NULL, values);
        for (CFIndex i = 0; i < count; i++) {
            if (native_integer(native_get(values[i], CFSTR("valueHandle")), -2) != handle) continue;
            char *uuid = native_copy_string(native_get(values[i], CFSTR("uuid")));
            char *identifier = strdup(device->identifier);
            if (uuid && identifier) native_value(0, identifier, uuid, native_get(fields, CFSTR("data")), kTKPStatusSuccess);
            free(uuid); free(identifier); break;
        }
        free(values);
        return;
    }
    native_server_event(payload);
}
static void native_message(xpc_object_t message) {
    size_t length = 0;
    const void *bytes = xpc_dictionary_get_data(message, "payload", &length);
    if (xpc_dictionary_get_uint64(message, "version") != 1 || !bytes || !length || length > 1048576) return;
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, bytes, (CFIndex)length);
    CFPropertyListRef payload = CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, NULL, NULL);
    CFRelease(data);
    if (!payload) return;
    bluetooth_native = true;
    if (xpc_dictionary_get_bool(message, "event")) native_event(payload);
    else {
        NativeRequest *request = native_take(xpc_dictionary_get_uint64(message, "request"));
        if (request) { native_reply(request, payload, xpc_dictionary_get_bool(message, "failed")); native_request_free(request); }
    }
    CFRelease(payload);
}
static void native_lost(void) {
    uint64_t generation = bluetooth_generation;
    bluetooth_native = false;
    while (native_requests && generation == bluetooth_generation) {
        NativeRequest *request = native_take(native_requests->id);
        native_reply(request, NULL, true);
        native_request_free(request);
    }
    while (native_devices && generation == bluetooth_generation) native_drop_device(native_devices, kTKPStatusUnavailable);
    if (generation == bluetooth_generation) native_clear();
}
static void native_expire(void) {
    uint64_t generation = bluetooth_generation;
    double now = backend->monotonicTime();
    native_local_expire(now);
    native_channel_pump();
    for (;;) {
        NativeRequest *expired = NULL;
        for (NativeRequest *request = native_requests; request; request = request->next)
            if (now >= request->deadline) { expired = request; break; }
        if (!expired || generation != bluetooth_generation) return;
        expired = native_take(expired->id);
        xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
        xpc_dictionary_set_uint64(message, "version", 1);
        xpc_dictionary_set_uint64(message, "cancel", expired->id);
        xpc_connection_send_message(bluetooth_command->connection, message);
        xpc_release(message);
        native_reply(expired, NULL, true);
        native_request_free(expired);
    }
}

static TKPStatus native_publish(uint64_t token, const TKPGATTService *services, size_t count) {
    if (!bluetooth_native) return kTKPStatusUnsupported;
    if (!count || count > 128 || !services || native_publish_pending) return kTKPStatusInvalid;
    CFMutableArrayRef definitions = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
    for (size_t i = 0; i < count; i++) {
        if (!services[i].uuid || services[i].count > 256 || (services[i].count && !services[i].characteristics)) { CFRelease(definitions); return kTKPStatusInvalid; }
        CFMutableArrayRef chars = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
        for (size_t j = 0; j < services[i].count; j++) {
            const TKPGATTCharacteristic *characteristic = &services[i].characteristics[j];
            if (!characteristic->uuid) { CFRelease(chars); CFRelease(definitions); return kTKPStatusInvalid; }
            CFMutableDictionaryRef value = native_dictionary();
            native_put_string(value, CFSTR("uuid"), characteristic->uuid);
            native_put_integer(value, CFSTR("properties"), characteristic->properties);
            native_put_integer(value, CFSTR("permissions"), (characteristic->properties & kTKPGATTRead ? 1 : 0) | (characteristic->properties & (kTKPGATTWrite | kTKPGATTWriteWithoutResponse) ? 2 : 0));
            native_put_bytes(value, CFSTR("value"), NULL, 0);
            CFArrayRef empty = CFArrayCreate(kCFAllocatorDefault, NULL, 0, &kCFTypeArrayCallBacks);
            CFDictionarySetValue(value, CFSTR("descriptors"), empty);
            CFArrayAppendValue(chars, value);
            CFRelease(empty); CFRelease(value);
        }
        CFMutableDictionaryRef definition = native_dictionary();
        native_put_string(definition, CFSTR("uuid"), services[i].uuid);
        CFDictionarySetValue(definition, CFSTR("primary"), services[i].primary ? kCFBooleanTrue : kCFBooleanFalse);
        CFDictionarySetValue(definition, CFSTR("characteristics"), chars);
        CFArrayRef empty = CFArrayCreate(kCFAllocatorDefault, NULL, 0, &kCFTypeArrayCallBacks);
        CFDictionarySetValue(definition, CFSTR("includedServices"), empty);
        CFArrayAppendValue(definitions, definition);
        CFRelease(empty); CFRelease(definition); CFRelease(chars);
    }
    native_unpublish();
    native_publish_failed = native_publish_cancelled = false;
    native_publish_token = token;
    for (CFIndex i = 0; i < CFArrayGetCount(definitions); i++) {
        CFTypeRef definition = CFArrayGetValueAtIndex(definitions, i);
        CFMutableDictionaryRef fields = native_dictionary();
        CFDictionarySetValue(fields, CFSTR("service"), definition);
        CFDictionarySetValue(fields, CFSTR("dynamic"), kCFBooleanTrue);
        uint64_t id = native_send(CFSTR("publish"), fields, NativePublish, token, NULL, NULL, false);
        if (id) { native_requests->publication = CFRetain(native_get(definition, CFSTR("characteristics"))); native_publish_pending++; }
        else native_publish_failed = true;
        CFRelease(fields);
    }
    CFRelease(definitions);
    return native_publish_pending ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static int native_hex(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}
static size_t native_uuid_bytes(const char *uuid, uint8_t *bytes) {
    if (!uuid) return 0;
    uint8_t reversed[16];
    size_t count = 0;
    int high = -1;
    for (const char *c = uuid; *c; c++) {
        if (*c == '-') continue;
        int digit = native_hex(*c);
        if (digit < 0 || count >= 16) return 0;
        if (high < 0) high = digit;
        else { reversed[count++] = (uint8_t)(high * 16 + digit); high = -1; }
    }
    if (high >= 0 || (count != 2 && count != 4 && count != 16)) return 0;
    for (size_t i = 0; i < count; i++) bytes[i] = reversed[count - i - 1];
    return count;
}
static TKPStatus native_advertise(const char *name, const char *const *services, size_t count) {
    if (!bluetooth_native) return kTKPStatusUnsupported;
    if (count && !services) return kTKPStatusInvalid;
    uint8_t advertisement[31] = {2, 1, 6}, response[31];
    size_t used = 3, responseLength = 0;
    for (size_t width = 2; width <= 16; width *= width == 2 ? 2 : 4) {
        size_t header = used;
        for (size_t i = 0; i < count; i++) {
            uint8_t bytes[16]; size_t length = native_uuid_bytes(services[i], bytes);
            if (!length) return kTKPStatusInvalid;
            if (length != width) continue;
            if (used == header) {
                if (used + 2 > sizeof advertisement) return kTKPStatusInvalid;
                advertisement[used++] = 1;
                advertisement[used++] = width == 2 ? 3 : width == 4 ? 5 : 7;
            }
            if (used + length > sizeof advertisement) return kTKPStatusInvalid;
            memcpy(advertisement + used, bytes, length); used += length;
            advertisement[header] += (uint8_t)length;
        }
    }
    if (name && *name) {
        size_t length = strlen(name);
        if (length > 29) return kTKPStatusInvalid;
        response[0] = (uint8_t)(length + 1); response[1] = 9;
        memcpy(response + 2, name, length); responseLength = length + 2;
    }
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_bytes(fields, CFSTR("data"), advertisement, used);
    native_put_bytes(fields, CFSTR("scanResponse"), response, responseLength);
    CFDictionarySetValue(fields, CFSTR("connectable"), kCFBooleanTrue);
    uint64_t id = native_send(CFSTR("advertise"), fields, NativeIgnore, 0, NULL, NULL, false);
    CFRelease(fields);
    return id ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static TKPStatus native_notify(const char *uuid, const uint8_t *value, size_t length) {
    if (!bluetooth_native) return kTKPStatusUnsupported;
    if (!uuid || length > 512 || (length && !value)) return kTKPStatusInvalid;
    bool found = false;
    for (NativePublication *publication = native_publications; publication; publication = publication->next) {
        for (NativePublishedCharacteristic *characteristic = publication->characteristics; characteristic; characteristic = characteristic->next) {
            if (strcasecmp(uuid, characteristic->uuid)) continue;
            found = true;
            for (NativeSubscription *subscription = native_subscriptions; subscription; subscription = subscription->next) {
                if (subscription->handle != characteristic->handle) continue;
                NativeDevice *device = native_find(subscription->peer);
                CFMutableDictionaryRef fields = native_link_fields(device);
                if (!fields) continue;
                native_put_integer(fields, CFSTR("handle"), characteristic->handle);
                native_put_bytes(fields, CFSTR("value"), value, length);
                CFDictionarySetValue(fields, CFSTR("confirm"), subscription->configuration & 2 ? kCFBooleanTrue : kCFBooleanFalse);
                native_send(CFSTR("notify"), fields, NativeIgnore, 0, NULL, NULL, false);
                CFRelease(fields);
            }
        }
    }
    return found ? kTKPStatusSuccess : kTKPStatusInvalid;
}
