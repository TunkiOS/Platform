/* Instance-aware client operations. The legacy UUID interface uses its own
 * lookup tables. The instance table preserves duplicate UUIDs and invalidates
 * IDs when a link or the remote attribute database changes. */

static TKPGATTAttributeKind native_instance_kind(CFTypeRef entry) {
    if (native_get(entry, CFSTR("valueHandle"))) return kTKPGATTCharacteristicInstance;
    if (native_get(entry, CFSTR("endHandle"))) return kTKPGATTServiceInstance;
    return kTKPGATTDescriptorInstance;
}

static CFTypeRef native_instance_handle(CFTypeRef entry) {
    return native_get(entry, native_instance_kind(entry) == kTKPGATTCharacteristicInstance ? CFSTR("valueHandle") : CFSTR("handle"));
}

static CFTypeRef native_instance_lookup(NativeDevice *device, TKPGATTAttributeID identifier) {
    uint16_t handle = (uint16_t)identifier;
    if (!device || !handle || (identifier >> 16) != device->instanceEpoch) return NULL;
    int64_t number = handle;
    CFNumberRef key = CFNumberCreate(NULL, kCFNumberSInt64Type, &number);
    CFTypeRef entry = key ? CFDictionaryGetValue(device->instances, key) : NULL;
    if (key) CFRelease(key);
    return entry;
}

static TKPGATTAttributeID native_instance_cache(NativeDevice *device, CFTypeRef entry) {
    CFTypeRef handle = native_instance_handle(entry);
    int64_t number = native_integer(handle, 0);
    if (!device || number < 1 || number > UINT16_MAX) return 0;
    CFDictionarySetValue(device->instances, handle, entry);
    return (device->instanceEpoch << 16) | (uint16_t)number;
}

static uint64_t native_instance_send(NativeDevice *device, CFStringRef operation, CFDictionaryRef fields,
                                     NativeOperation kind, uint64_t token, TKPGATTAttributeID identifier, bool enabled) {
    uint64_t id = native_send(operation, fields, kind, token, device->identifier, NULL, enabled);
    if (id) {
        native_requests->instance = identifier;
        native_requests->instanceEpoch = device->instanceEpoch;
    }
    return id;
}

static void native_gatt_set_handler(const TKPGATTClientHandler *handler) {
    memset(&native_gatt_handler, 0, sizeof native_gatt_handler);
    if (handler) memcpy(&native_gatt_handler, handler, handler->size < sizeof native_gatt_handler ? handler->size : sizeof native_gatt_handler);
}

static TKPStatus native_instance_discover(uint64_t token, const char *identifier, TKPGATTAttributeID parent,
                                         NativeOperation kind, bool primary) {
    NativeDevice *device = native_find(identifier);
    if (!bluetooth_native || !device) return kTKPStatusUnavailable;
    CFMutableDictionaryRef fields = native_link_fields(device);
    CFStringRef operation = CFSTR("discoverServices");
    if (kind == NativeInstanceServices) CFDictionarySetValue(fields, CFSTR("primary"), primary ? kCFBooleanTrue : kCFBooleanFalse);
    else {
        CFTypeRef entry = native_instance_lookup(device, parent);
        TKPGATTAttributeKind expected = kind == NativeInstanceDescriptors ? kTKPGATTCharacteristicInstance : kTKPGATTServiceInstance;
        if (!entry || native_instance_kind(entry) != expected) { CFRelease(fields); return kTKPStatusStale; }
        CFDictionarySetValue(fields, expected == kTKPGATTServiceInstance ? CFSTR("service") : CFSTR("characteristic"), entry);
        if (kind == NativeInstanceIncluded) operation = CFSTR("discoverIncludedServices");
        else if (kind == NativeInstanceCharacteristics) operation = CFSTR("discoverCharacteristics");
        else operation = CFSTR("discoverDescriptors");
    }
    uint64_t id = native_instance_send(device, operation, fields, kind, token, parent, false);
    CFRelease(fields);
    return id ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static TKPStatus native_gatt_services(uint64_t token, const char *device, bool primary) {
    return native_instance_discover(token, device, 0, NativeInstanceServices, primary);
}
static TKPStatus native_gatt_included(uint64_t token, const char *device, TKPGATTAttributeID service) {
    return native_instance_discover(token, device, service, NativeInstanceIncluded, false);
}
static TKPStatus native_gatt_characteristics(uint64_t token, const char *device, TKPGATTAttributeID service) {
    return native_instance_discover(token, device, service, NativeInstanceCharacteristics, false);
}
static TKPStatus native_gatt_descriptors(uint64_t token, const char *device, TKPGATTAttributeID characteristic) {
    return native_instance_discover(token, device, characteristic, NativeInstanceDescriptors, false);
}

static TKPStatus native_instance_transfer(uint64_t token, const char *identifier, TKPGATTAttributeID attribute, uint16_t offset,
                                         NativeOperation kind, const uint8_t *value, size_t length, bool response) {
    NativeDevice *device = native_find(identifier);
    if (!bluetooth_native || !device) return kTKPStatusUnavailable;
    CFTypeRef entry = native_instance_lookup(device, attribute);
    if (!entry || native_instance_kind(entry) == kTKPGATTServiceInstance) return kTKPStatusStale;
    if ((length && !value) || length > 512 || offset > 512 || length > (size_t)(512 - offset)) return kTKPStatusInvalid;
    CFMutableDictionaryRef fields = native_link_fields(device);
    CFDictionarySetValue(fields, CFSTR("handle"), native_instance_handle(entry));
    native_put_integer(fields, CFSTR("offset"), offset);
    if (kind == NativeInstanceWrite) {
        native_put_bytes(fields, CFSTR("value"), value, length);
        CFDictionarySetValue(fields, CFSTR("withResponse"), response ? kCFBooleanTrue : kCFBooleanFalse);
    }
    uint64_t sent = native_instance_send(device, kind == NativeInstanceRead ? CFSTR("read") : CFSTR("write"), fields, kind, token, attribute, response);
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static TKPStatus native_gatt_read(uint64_t token, const char *device, TKPGATTAttributeID attribute, uint16_t offset) {
    return native_instance_transfer(token, device, attribute, offset, NativeInstanceRead, NULL, 0, false);
}
static TKPStatus native_gatt_write(uint64_t token, const char *device, TKPGATTAttributeID attribute, uint16_t offset, const uint8_t *value, size_t length, bool response) {
    return native_instance_transfer(token, device, attribute, offset, NativeInstanceWrite, value, length, response);
}
static TKPStatus native_gatt_notifications(uint64_t token, const char *identifier, TKPGATTAttributeID attribute, bool enabled) {
    NativeDevice *device = native_find(identifier);
    if (!bluetooth_native || !device) return kTKPStatusUnavailable;
    CFTypeRef entry = native_instance_lookup(device, attribute);
    if (!entry || native_instance_kind(entry) != kTKPGATTCharacteristicInstance) return kTKPStatusStale;
    int64_t properties = native_integer(native_get(entry, CFSTR("properties")), 0);
    if (!(properties & (kTKPGATTNotify | kTKPGATTIndicate))) return kTKPStatusUnsupported;
    CFMutableDictionaryRef fields = native_link_fields(device);
    CFDictionarySetValue(fields, CFSTR("characteristic"), entry);
    uint64_t sent = native_instance_send(device, CFSTR("discoverDescriptors"), fields, NativeInstanceSubscribeDiscovery, token, attribute, enabled);
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static TKPStatus native_gatt_rssi(uint64_t token, const char *identifier) {
    NativeDevice *device = native_find(identifier);
    if (!bluetooth_native || !device) return kTKPStatusUnavailable;
    CFMutableDictionaryRef fields = native_link_fields(device);
    uint64_t sent = native_instance_send(device, CFSTR("readRSSI"), fields, NativeInstanceRSSI, token, 0, false);
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static bool native_instance_reply(NativeRequest *request, CFTypeRef payload, bool failed) {
    if (request->operation < NativeInstanceServices || request->operation > NativeInstanceRSSI) return false;
    NativeDevice *device = native_find(request->device);
    bool stale = !device || device->instanceEpoch != request->instanceEpoch;
    char *domain = failed ? native_copy_string(native_get(payload, CFSTR("domain"))) : NULL;
    TKPGATTResult result = {stale ? kTKPStatusStale : failed ? kTKPStatusUnavailable : kTKPStatusSuccess,
                            domain, native_integer(native_get(payload, CFSTR("code")), 0)};
    bool valid = !failed && !stale;
    if (request->operation <= NativeInstanceDescriptors) {
        TKPGATTAttributeKind kind = kTKPGATTServiceInstance;
        CFStringRef response = CFSTR("services");
        if (request->operation == NativeInstanceCharacteristics) { kind = kTKPGATTCharacteristicInstance; response = CFSTR("characteristics"); }
        if (request->operation == NativeInstanceDescriptors) { kind = kTKPGATTDescriptorInstance; response = CFSTR("descriptors"); }
        CFTypeRef list = native_get(native_get(payload, response), CFSTR("_0"));
        size_t count = valid ? (size_t)native_count(list) : 0;
        TKPGATTAttributeInstance *entries = count && count <= UINT16_MAX ? calloc(count, sizeof *entries) : NULL;
        if (count && !entries) { result.status = kTKPStatusNoMemory; count = 0; }
        size_t used = 0;
        for (size_t i = 0; i < count; i++) {
            CFTypeRef entry = CFArrayGetValueAtIndex(list, (CFIndex)i);
            char *uuid = native_copy_string(native_get(entry, CFSTR("uuid")));
            TKPGATTAttributeID instance = native_instance_kind(entry) == kind ? native_instance_cache(device, entry) : 0;
            if (!uuid || !instance) { free(uuid); continue; }
            entries[used++] = (TKPGATTAttributeInstance){instance, kind, uuid,
                (TKPGATTProperties)native_integer(native_get(entry, CFSTR("properties")), 0),
                native_get(entry, CFSTR("primary")) == kCFBooleanTrue};
        }
        if (native_gatt_handler.discovered)
            native_gatt_handler.discovered(native_gatt_handler.context, request->token, request->device, request->instance, kind, entries, used, result);
        for (size_t i = 0; i < used; i++) free((char *)entries[i].uuid);
        free(entries);
    } else if (request->operation == NativeInstanceRead) {
        CFTypeRef value = native_get(native_get(payload, CFSTR("data")), CFSTR("_0"));
        CFDataRef data = valid && value && CFGetTypeID(value) == CFDataGetTypeID() ? value : NULL;
        if (native_gatt_handler.valueUpdated)
            native_gatt_handler.valueUpdated(native_gatt_handler.context, request->token, request->device, request->instance,
                data ? CFDataGetBytePtr(data) : NULL, data ? (size_t)CFDataGetLength(data) : 0, result);
    } else if (request->operation == NativeInstanceWrite) {
        if (native_gatt_handler.writeFinished)
            native_gatt_handler.writeFinished(native_gatt_handler.context, request->token, request->device, request->instance, result);
    } else if (request->operation == NativeInstanceRSSI) {
        CFTypeRef value = native_get(native_get(payload, CFSTR("rssi")), CFSTR("_0"));
        int64_t rssi = valid ? native_integer(value, 127) : 127;
        if (rssi < -127 || rssi > 20) rssi = 127;
        if (native_gatt_handler.rssiRead)
            native_gatt_handler.rssiRead(native_gatt_handler.context, request->token, request->device, (int32_t)rssi, result);
    } else {
        if (request->operation == NativeInstanceSubscribeDiscovery && valid) {
            CFTypeRef descriptors = native_get(native_get(payload, CFSTR("descriptors")), CFSTR("_0"));
            CFTypeRef characteristic = native_instance_lookup(device, request->instance);
            int64_t properties = native_integer(native_get(characteristic, CFSTR("properties")), 0);
            for (CFIndex i = 0; i < native_count(descriptors); i++) {
                CFTypeRef descriptor = CFArrayGetValueAtIndex(descriptors, i);
                CFTypeRef uuid = native_get(descriptor, CFSTR("uuid"));
                CFTypeRef handle = native_instance_handle(descriptor);
                if (!uuid || !handle || !CFEqual(uuid, CFSTR("2902"))) continue;
                CFMutableDictionaryRef fields = native_link_fields(device);
                CFDictionarySetValue(fields, CFSTR("descriptor"), handle);
                CFDictionarySetValue(fields, CFSTR("notifications"), request->enabled && (properties & kTKPGATTNotify) ? kCFBooleanTrue : kCFBooleanFalse);
                CFDictionarySetValue(fields, CFSTR("indications"), request->enabled && !(properties & kTKPGATTNotify) && (properties & kTKPGATTIndicate) ? kCFBooleanTrue : kCFBooleanFalse);
                uint64_t sent = native_instance_send(device, CFSTR("subscribe"), fields, NativeInstanceSubscribe, request->token, request->instance, request->enabled);
                CFRelease(fields);
                if (sent) { free(domain); return true; }
                break;
            }
            result.status = kTKPStatusUnavailable;
        }
        if (native_gatt_handler.notificationsChanged)
            native_gatt_handler.notificationsChanged(native_gatt_handler.context, request->token, request->device, request->instance, request->enabled, result);
    }
    free(domain);
    return true;
}

static void native_instance_invalidate(NativeDevice *device) {
    bool hadInstances = CFDictionaryGetCount(device->instances) != 0;
    device->instanceEpoch = ++native_instance_epoch;
    CFDictionaryRemoveAllValues(device->instances);
    CFDictionaryRemoveAllValues(device->services);
    CFDictionaryRemoveAllValues(device->characteristics);
    if (hadInstances && native_gatt_handler.databaseInvalidated)
        native_gatt_handler.databaseInvalidated(native_gatt_handler.context, device->identifier);
}

static void native_instance_notification(NativeDevice *device, int64_t handle, CFTypeRef value) {
    if (handle <= 0 || handle > UINT16_MAX) return;
    TKPGATTAttributeID instance = (device->instanceEpoch << 16) | (uint16_t)handle;
    CFTypeRef entry = native_instance_lookup(device, instance);
    if (!entry) return;
    CFTypeRef uuid = native_get(entry, CFSTR("uuid"));
    bool changed = uuid && (CFEqual(uuid, CFSTR("2A05")) || CFEqual(uuid, CFSTR("00002A05-0000-1000-8000-00805F9B34FB")));
    char *identifier = strdup(device->identifier);
    if (!identifier) return;
    CFDataRef data = value && CFGetTypeID(value) == CFDataGetTypeID() ? value : NULL;
    uint64_t generation = bluetooth_generation;
    if (native_gatt_handler.valueUpdated)
        native_gatt_handler.valueUpdated(native_gatt_handler.context, 0, identifier, instance,
            data ? CFDataGetBytePtr(data) : NULL, data ? (size_t)CFDataGetLength(data) : 0,
            (TKPGATTResult){kTKPStatusSuccess, NULL, 0});
    if (changed && generation == bluetooth_generation) {
        device = native_find(identifier);
        if (device && device->instanceEpoch == (instance >> 16)) {
            native_instance_invalidate(device);
        }
    }
    free(identifier);
}

static const TKPGATTClientInterface darwin_gatt_client = {
    .size = sizeof(TKPGATTClientInterface), .setHandler = native_gatt_set_handler,
    .discoverServices = native_gatt_services, .discoverIncludedServices = native_gatt_included,
    .discoverCharacteristics = native_gatt_characteristics, .discoverDescriptors = native_gatt_descriptors,
    .read = native_gatt_read, .write = native_gatt_write, .setNotifications = native_gatt_notifications, .readRSSI = native_gatt_rssi,
};
