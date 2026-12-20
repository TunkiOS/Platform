/* Local service identities are retained independently of UUIDs and are mapped
 * to the daemon's allocated handles after an acknowledged registration. */
typedef struct NativeLocalAttribute {
    struct NativeLocalAttribute *next;
    TKPGATTAttributeID identifier;
    uint16_t handle;
} NativeLocalAttribute;
typedef struct NativeLocalService {
    struct NativeLocalService *next;
    TKPGATTAttributeID identifier;
    uint16_t handle;
    NativeLocalAttribute *attributes;
} NativeLocalService;
typedef struct NativeLocalTransaction {
    struct NativeLocalTransaction *next;
    char *identifier;
    double deadline;
} NativeLocalTransaction;

static NativeLocalService *native_local_services;
static NativeLocalTransaction *native_local_transactions;
static uint64_t native_local_handler_epoch;

static void native_local_free(NativeLocalService *service) {
    while (service->attributes) {
        NativeLocalAttribute *next = service->attributes->next;
        NativeSubscription **slot = &native_subscriptions;
        while (*slot) {
            if ((*slot)->handle != service->attributes->handle) { slot = &(*slot)->next; continue; }
            NativeSubscription *removed = *slot; *slot = removed->next; native_free_subscription(removed);
        }
        free(service->attributes); service->attributes = next;
    }
    free(service);
}

static void native_local_clear(void) {
    while (native_local_services) {
        NativeLocalService *next = native_local_services->next;
        native_local_free(native_local_services); native_local_services = next;
    }
    while (native_local_transactions) {
        NativeLocalTransaction *next = native_local_transactions->next;
        free(native_local_transactions->identifier); free(native_local_transactions); native_local_transactions = next;
    }
}

static NativeLocalService *native_local_find(TKPGATTAttributeID identifier) {
    for (NativeLocalService *service = native_local_services; service; service = service->next)
        if (service->identifier == identifier) return service;
    return NULL;
}

static NativeLocalAttribute *native_local_attribute(TKPGATTAttributeID identifier, uint16_t handle) {
    for (NativeLocalService *service = native_local_services; service; service = service->next)
        for (NativeLocalAttribute *entry = service->attributes; entry; entry = entry->next)
            if ((identifier && entry->identifier == identifier) || (handle && entry->handle == handle)) return entry;
    return NULL;
}

static bool native_local_contains(CFTypeRef definition, TKPGATTAttributeID identifier) {
    if (native_integer(native_get(definition, CFSTR("localID")), 0) == (int64_t)identifier) return true;
    CFTypeRef chars = native_get(definition, CFSTR("characteristics"));
    for (CFIndex i = 0; i < native_count(chars); i++) {
        CFTypeRef characteristic = CFArrayGetValueAtIndex(chars, i);
        if (native_integer(native_get(characteristic, CFSTR("localID")), 0) == (int64_t)identifier) return true;
        CFTypeRef descriptors = native_get(characteristic, CFSTR("descriptors"));
        for (CFIndex j = 0; j < native_count(descriptors); j++)
            if (native_integer(native_get(CFArrayGetValueAtIndex(descriptors, j), CFSTR("localID")), 0) == (int64_t)identifier) return true;
    }
    return false;
}

static bool native_local_reserve(CFMutableSetRef ids, TKPGATTAttributeID identifier) {
    if (!identifier || identifier > INT64_MAX || native_local_find(identifier) || native_local_attribute(identifier, 0)) return false;
    for (NativeRequest *request = native_requests; request; request = request->next)
        if (request->operation == NativeLocalPublish && native_local_contains(request->publication, identifier)) return false;
    int64_t value = (int64_t)identifier;
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt64Type, &value);
    if (!number) return false;
    bool available = !CFSetContainsValue(ids, number);
    if (available) CFSetAddValue(ids, number);
    CFRelease(number);
    return available;
}

static CFMutableDictionaryRef native_local_definition(const TKPGATTLocalAttribute *attribute, CFMutableSetRef ids) {
    if (!attribute->uuid || attribute->length > 512 || (attribute->length && !attribute->value) || !native_local_reserve(ids, attribute->identifier)) return NULL;
    CFMutableDictionaryRef definition = native_dictionary();
    native_put_integer(definition, CFSTR("localID"), (int64_t)attribute->identifier);
    native_put_string(definition, CFSTR("uuid"), attribute->uuid);
    native_put_integer(definition, CFSTR("permissions"), attribute->permissions);
    native_put_bytes(definition, CFSTR("value"), attribute->value, attribute->length);
    return definition;
}

static void native_gatt_server_set_handler(const TKPGATTServerHandler *handler) {
    if (!handler) {
        // Includes can only refer to already published services. Remove in
        // reverse publication order, and invalidate any pending registration.
        for (NativeLocalService *service = native_local_services; service; service = service->next) native_unpublish_handle(service->handle);
        for (NativeLocalTransaction *entry = native_local_transactions; entry; entry = entry->next) {
            CFStringRef transaction = native_string(entry->identifier);
            if (transaction) { native_respond(transaction, 0x0e, NULL, 0); CFRelease(transaction); }
        }
        native_local_clear();
        native_local_handler_epoch++;
    }
    memset(&native_gatt_server_handler, 0, sizeof native_gatt_server_handler);
    if (handler) memcpy(&native_gatt_server_handler, handler, handler->size < sizeof native_gatt_server_handler ? handler->size : sizeof native_gatt_server_handler);
}

static TKPStatus native_gatt_publish(uint64_t token, const TKPGATTLocalService *service) {
    if (!bluetooth_native) return kTKPStatusUnavailable;
    if (!service || !service->uuid || service->characteristicCount > 1024 || service->includedServiceCount > 1024 ||
        (service->characteristicCount && !service->characteristics) || (service->includedServiceCount && !service->includedServices)) return kTKPStatusInvalid;
    CFMutableSetRef ids = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
    bool valid = native_local_reserve(ids, service->identifier);
    CFMutableArrayRef characteristics = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    CFMutableArrayRef included = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (size_t i = 0; valid && i < service->characteristicCount; i++) {
        const TKPGATTLocalCharacteristic *characteristic = &service->characteristics[i];
        CFMutableDictionaryRef definition = native_local_definition(&characteristic->attribute, ids);
        if (!definition || characteristic->descriptorCount > 1024 || (characteristic->descriptorCount && !characteristic->descriptors)) {
            if (definition) CFRelease(definition);
            valid = false; break;
        }
        CFMutableArrayRef descriptors = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (size_t j = 0; valid && j < characteristic->descriptorCount; j++) {
            CFMutableDictionaryRef descriptor = native_local_definition(&characteristic->descriptors[j], ids);
            if (!descriptor) { valid = false; break; }
            CFArrayAppendValue(descriptors, descriptor); CFRelease(descriptor);
        }
        CFDictionarySetValue(definition, CFSTR("descriptors"), descriptors);
        native_put_integer(definition, CFSTR("properties"), characteristic->properties);
        CFArrayAppendValue(characteristics, definition);
        CFRelease(descriptors); CFRelease(definition);
    }
    for (size_t i = 0; valid && i < service->includedServiceCount; i++) {
        NativeLocalService *reference = native_local_find(service->includedServices[i]);
        if (!reference) { valid = false; break; }
        int64_t handle = reference->handle;
        CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt64Type, &handle);
        CFArrayAppendValue(included, number); CFRelease(number);
    }
    uint64_t sent = 0;
    if (valid) {
        CFMutableDictionaryRef definition = native_dictionary(), fields = native_dictionary();
        native_put_integer(definition, CFSTR("localID"), (int64_t)service->identifier);
        native_put_string(definition, CFSTR("uuid"), service->uuid);
        CFDictionarySetValue(definition, CFSTR("primary"), service->primary ? kCFBooleanTrue : kCFBooleanFalse);
        CFDictionarySetValue(definition, CFSTR("characteristics"), characteristics);
        CFDictionarySetValue(definition, CFSTR("includedServices"), included);
        CFDictionarySetValue(fields, CFSTR("service"), definition);
        CFDictionarySetValue(fields, CFSTR("dynamic"), kCFBooleanTrue);
        sent = native_send(CFSTR("publish"), fields, NativeLocalPublish, token, NULL, NULL, false);
        if (sent) {
            native_requests->publication = CFRetain(definition);
            native_requests->instance = service->identifier;
            native_requests->instanceEpoch = native_local_handler_epoch;
        }
        CFRelease(definition); CFRelease(fields);
    }
    CFRelease(ids); CFRelease(characteristics); CFRelease(included);
    return !valid ? kTKPStatusInvalid : sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static TKPStatus native_gatt_unpublish(uint64_t token, TKPGATTAttributeID identifier) {
    NativeLocalService *service = native_local_find(identifier);
    if (!service) return kTKPStatusStale;
    CFMutableDictionaryRef fields = native_dictionary();
    native_put_integer(fields, CFSTR("handle"), service->handle);
    uint64_t sent = native_send(CFSTR("unpublish"), fields, NativeLocalUnpublish, token, NULL, NULL, false);
    if (sent) { native_requests->instance = identifier; native_requests->instanceEpoch = native_local_handler_epoch; }
    CFRelease(fields);
    return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static bool native_local_record(NativeLocalService *service, CFTypeRef definition, CFTypeRef handle) {
    int64_t value = native_integer(handle, 0), identifier = native_integer(native_get(definition, CFSTR("localID")), 0);
    if (value <= 0 || value > UINT16_MAX || identifier <= 0) return false;
    NativeLocalAttribute *attribute = calloc(1, sizeof *attribute);
    if (!attribute) return false;
    attribute->handle = (uint16_t)value; attribute->identifier = (uint64_t)identifier;
    attribute->next = service->attributes; service->attributes = attribute;
    return true;
}

static bool native_local_registration(NativeRequest *request, CFTypeRef registration) {
    int64_t handle = native_integer(native_get(registration, CFSTR("handle")), 0);
    if (handle <= 0 || handle > UINT16_MAX) return false;
    CFTypeRef chars = native_get(request->publication, CFSTR("characteristics"));
    CFTypeRef handles = native_get(registration, CFSTR("characteristics"));
    CFTypeRef descriptorHandles = native_get(registration, CFSTR("descriptors"));
    // An automatic CCCD may be appended after the caller's descriptors.
    bool valid = native_count(chars) == native_count(handles) && native_count(chars) == native_count(descriptorHandles);
    NativeLocalService *service = calloc(1, sizeof *service);
    if (!service) valid = false;
    if (valid) {
        service->handle = (uint16_t)handle; service->identifier = request->instance;
        for (CFIndex i = 0; valid && i < native_count(chars); i++) {
            CFTypeRef definition = CFArrayGetValueAtIndex(chars, i);
            valid = native_local_record(service, definition, CFArrayGetValueAtIndex(handles, i));
            CFTypeRef descriptors = native_get(definition, CFSTR("descriptors"));
            CFTypeRef registered = CFArrayGetValueAtIndex(descriptorHandles, i);
            if (native_count(descriptors) > native_count(registered)) valid = false;
            for (CFIndex j = 0; valid && j < native_count(descriptors); j++)
                valid = native_local_record(service, CFArrayGetValueAtIndex(descriptors, j), CFArrayGetValueAtIndex(registered, j));
        }
    }
    if (valid) { service->next = native_local_services; native_local_services = service; }
    else { if (service) native_local_free(service); native_unpublish_handle((uint16_t)handle); }
    return valid;
}

static bool native_local_reply(NativeRequest *request, CFTypeRef payload, bool failed) {
    if (request->operation < NativeLocalPublish || request->operation > NativeLocalNotify) return false;
    bool stale = request->instanceEpoch != native_local_handler_epoch;
    char *domain = failed ? native_copy_string(native_get(payload, CFSTR("domain"))) : NULL;
    TKPGATTResult result = {failed ? kTKPStatusUnavailable : kTKPStatusSuccess, domain, native_integer(native_get(payload, CFSTR("code")), 0)};
    if (request->operation == NativeLocalPublish) {
        CFTypeRef registration = native_get(native_get(payload, CFSTR("registration")), CFSTR("_0"));
        if (!failed && stale) {
            int64_t handle = native_integer(native_get(registration, CFSTR("handle")), 0);
            if (handle > 0 && handle <= UINT16_MAX) native_unpublish_handle((uint16_t)handle);
        } else if (!failed && !native_local_registration(request, registration)) result.status = kTKPStatusUnavailable;
        if (!stale && native_gatt_server_handler.published) native_gatt_server_handler.published(native_gatt_server_handler.context, request->token, request->instance, result);
    } else if (!stale && request->operation == NativeLocalUnpublish) {
        if (!failed) {
            NativeLocalService **slot = &native_local_services;
            while (*slot && (*slot)->identifier != request->instance) slot = &(*slot)->next;
            if (*slot) { NativeLocalService *service = *slot; *slot = service->next; native_local_free(service); }
        }
        if (native_gatt_server_handler.unpublished) native_gatt_server_handler.unpublished(native_gatt_server_handler.context, request->token, request->instance, result);
    } else if (!stale) {
        if (native_gatt_server_handler.notificationFinished)
            native_gatt_server_handler.notificationFinished(native_gatt_server_handler.context, request->token, request->device, request->instance, result);
        if (native_gatt_server_handler.notificationCapacityChanged)
            native_gatt_server_handler.notificationCapacityChanged(native_gatt_server_handler.context);
    }
    free(domain); return true;
}

static bool native_local_transaction(CFTypeRef transaction) {
    char *identifier = native_copy_string(transaction);
    if (!identifier) return false;
    for (NativeLocalTransaction *entry = native_local_transactions; entry; entry = entry->next)
        if (!strcmp(entry->identifier, identifier)) { free(identifier); return false; }
    NativeLocalTransaction *entry = calloc(1, sizeof *entry);
    if (!entry) { free(identifier); return false; }
    entry->identifier = identifier; entry->deadline = backend->monotonicTime() + 30;
    entry->next = native_local_transactions; native_local_transactions = entry;
    return true;
}

static void native_local_expire(double now) {
    NativeLocalTransaction **slot = &native_local_transactions;
    while (*slot) {
        if ((*slot)->deadline > now) { slot = &(*slot)->next; continue; }
        NativeLocalTransaction *expired = *slot;
        *slot = expired->next; free(expired->identifier); free(expired);
    }
}

static TKPStatus native_gatt_respond(const char *identifier, uint8_t status, const uint8_t *value, size_t length) {
    if (!identifier || length > 512 || (length && !value)) return kTKPStatusInvalid;
    NativeLocalTransaction **slot = &native_local_transactions;
    while (*slot && strcmp((*slot)->identifier, identifier)) slot = &(*slot)->next;
    if (!*slot || (*slot)->deadline <= backend->monotonicTime()) return kTKPStatusStale;
    CFStringRef transaction = native_string(identifier);
    if (!transaction) return kTKPStatusNoMemory;
    CFMutableDictionaryRef fields = native_dictionary();
    CFDictionarySetValue(fields, CFSTR("transaction"), transaction);
    native_put_integer(fields, CFSTR("status"), status);
    if (value) native_put_bytes(fields, CFSTR("value"), value, length);
    uint64_t sent = native_send(CFSTR("respond"), fields, NativeIgnore, 0, NULL, NULL, false);
    CFRelease(fields); CFRelease(transaction);
    if (!sent) return kTKPStatusUnavailable;
    NativeLocalTransaction *answered = *slot; *slot = answered->next;
    free(answered->identifier); free(answered); return kTKPStatusSuccess;
}

static bool native_local_event(CFTypeRef payload) {
    CFTypeRef fields = native_get(payload, CFSTR("serverRead"));
    if (fields) {
        NativeLocalAttribute *attribute = native_local_attribute(0, (uint16_t)native_integer(native_get(fields, CFSTR("handle")), 0));
        if (!attribute) return false;
        CFTypeRef transaction = native_get(fields, CFSTR("transaction"));
        char *identifier = native_copy_string(transaction), *peer = native_copy_string(native_get(fields, CFSTR("peer")));
        if (identifier && peer && native_gatt_server_handler.read && native_local_transaction(transaction))
            native_gatt_server_handler.read(native_gatt_server_handler.context, identifier, peer, attribute->identifier,
                (uint16_t)native_integer(native_get(fields, CFSTR("offset")), 0), (size_t)native_integer(native_get(fields, CFSTR("maximumLength")), 0));
        else native_respond(transaction, 2, NULL, 0);
        free(identifier); free(peer); return true;
    }
    fields = native_get(payload, CFSTR("serverWrite"));
    if (fields) {
        CFTypeRef writes = native_get(fields, CFSTR("writes"));
        size_t count = (size_t)native_count(writes);
        if (!count || count > UINT16_MAX) return false;
        TKPGATTLocalWrite *entries = calloc(count, sizeof *entries);
        if (!entries) return false;
        bool found = false, valid = true;
        for (size_t i = 0; i < count; i++) {
            CFTypeRef write = CFArrayGetValueAtIndex(writes, (CFIndex)i);
            NativeLocalAttribute *attribute = native_local_attribute(0, (uint16_t)native_integer(native_get(write, CFSTR("handle")), 0));
            CFTypeRef value = native_get(write, CFSTR("value"));
            if (attribute) found = true;
            if (!attribute || !value || CFGetTypeID(value) != CFDataGetTypeID()) valid = false;
            else entries[i] = (TKPGATTLocalWrite){attribute->identifier, CFDataGetBytePtr(value), (size_t)CFDataGetLength(value)};
        }
        if (!found) { free(entries); return false; }
        CFTypeRef transaction = native_get(fields, CFSTR("transaction"));
        char *identifier = native_copy_string(transaction), *peer = native_copy_string(native_get(fields, CFSTR("peer")));
        if (valid && identifier && peer && native_gatt_server_handler.write && native_local_transaction(transaction))
            native_gatt_server_handler.write(native_gatt_server_handler.context, identifier, peer, entries, count, native_get(fields, CFSTR("prepared")) == kCFBooleanTrue);
        else native_respond(transaction, 3, NULL, 0);
        free(identifier); free(peer); free(entries); return true;
    }
    fields = native_get(payload, CFSTR("subscription"));
    if (fields) {
        uint16_t handle = (uint16_t)native_integer(native_get(fields, CFSTR("handle")), 0);
        NativeLocalAttribute *attribute = native_local_attribute(0, handle);
        if (!attribute) return false;
        char *peer = native_copy_string(native_get(fields, CFSTR("peer")));
        uint16_t configuration = (uint16_t)native_integer(native_get(fields, CFSTR("configuration")), 0);
        if (peer) {
            NativeSubscription **slot = &native_subscriptions;
            while (*slot && ((*slot)->handle != handle || strcmp((*slot)->peer, peer))) slot = &(*slot)->next;
            if (*slot) {
                if (configuration) (*slot)->configuration = configuration;
                else { NativeSubscription *old = *slot; *slot = old->next; native_free_subscription(old); }
            } else if (configuration) {
                NativeSubscription *subscription = calloc(1, sizeof *subscription);
                if (subscription) {
                    subscription->peer = strdup(peer); subscription->handle = handle; subscription->configuration = configuration;
                    if (subscription->peer) { subscription->next = native_subscriptions; native_subscriptions = subscription; }
                    else free(subscription);
                }
            }
            if (native_gatt_server_handler.subscriptionChanged)
                native_gatt_server_handler.subscriptionChanged(native_gatt_server_handler.context, peer, attribute->identifier, configuration);
        }
        free(peer); return true;
    }
    return false;
}

static NativeSubscription *native_gatt_subscription(uint16_t handle, const char *central) {
    NativeSubscription *subscription = native_subscriptions;
    while (subscription && (subscription->handle != handle || strcmp(subscription->peer, central))) subscription = subscription->next;
    return subscription;
}

static TKPStatus native_gatt_can_notify(const char *const *centrals, size_t count, TKPGATTAttributeID identifier, size_t length) {
    const size_t maximumPending = 64;
    if (!bluetooth_native) return kTKPStatusUnavailable;
    if (length > 512 || count > maximumPending || (count && !centrals)) return kTKPStatusInvalid;
    NativeLocalAttribute *attribute = native_local_attribute(identifier, 0);
    if (!attribute) return kTKPStatusStale;
    size_t pending = 0;
    for (NativeRequest *request = native_requests; request; request = request->next)
        if (request->operation == NativeLocalNotify && request->instanceEpoch == native_local_handler_epoch) pending++;
    if (pending + count > maximumPending) return kTKPStatusNoMemory;
    for (size_t i = 0; i < count; i++) {
        const char *central = centrals[i];
        NativeDevice *device = central ? native_find(central) : NULL;
        if (!device) return kTKPStatusStale;
        if (device->mtu < 23 || length > device->mtu - 3) return kTKPStatusInvalid;
        NativeSubscription *subscription = native_gatt_subscription(attribute->handle, central);
        if (!subscription) return kTKPStatusInvalid;
        for (size_t j = 0; j < i; j++) if (!strcmp(central, centrals[j])) return kTKPStatusInvalid;
        if (!(subscription->configuration & 2)) continue;
        /* ATT permits only one unconfirmed indication per bearer. */
        for (NativeRequest *request = native_requests; request; request = request->next)
            if (request->operation == NativeLocalNotify && request->instanceEpoch == native_local_handler_epoch &&
                request->enabled && request->device && !strcmp(request->device, central))
                return kTKPStatusNoMemory;
    }
    return kTKPStatusSuccess;
}

static TKPStatus native_gatt_notify(uint64_t token, const char *central, TKPGATTAttributeID identifier, const uint8_t *value, size_t length) {
    if (length && !value) return kTKPStatusInvalid;
    TKPStatus status = native_gatt_can_notify(&central, 1, identifier, length);
    if (status != kTKPStatusSuccess) return status;
    NativeLocalAttribute *attribute = native_local_attribute(identifier, 0);
    NativeDevice *device = native_find(central);
    NativeSubscription *subscription = native_gatt_subscription(attribute->handle, central);
    bool confirm = (subscription->configuration & 2) != 0;
    CFMutableDictionaryRef fields = native_link_fields(device);
    native_put_integer(fields, CFSTR("handle"), attribute->handle);
    native_put_bytes(fields, CFSTR("value"), value, length);
    CFDictionarySetValue(fields, CFSTR("confirm"), confirm ? kCFBooleanTrue : kCFBooleanFalse);
    uint64_t sent = native_send(CFSTR("notify"), fields, NativeLocalNotify, token, central, NULL, confirm);
    if (sent) { native_requests->instance = identifier; native_requests->instanceEpoch = native_local_handler_epoch; }
    CFRelease(fields); return sent ? kTKPStatusSuccess : kTKPStatusUnavailable;
}

static const TKPGATTServerInterface darwin_gatt_server = {
    .size = sizeof(TKPGATTServerInterface), .setHandler = native_gatt_server_set_handler,
    .publish = native_gatt_publish, .unpublish = native_gatt_unpublish,
    .respond = native_gatt_respond, .notify = native_gatt_notify, .canNotify = native_gatt_can_notify,
};
