#include "TKPBluetooth.h"
#include <dispatch/dispatch.h>
#include <xpc/xpc.h>
#include <time.h>

/* The existing line/done scan and status interface is retained for older
 * system images. The versioned XPC service keeps a persistent session. */
typedef struct BluetoothLine {
    struct BluetoothLine *next;
    char *text;
} BluetoothLine;

typedef struct BluetoothMessage {
    struct BluetoothMessage *next;
    xpc_object_t message;
} BluetoothMessage;

typedef struct BluetoothCommand {
    xpc_connection_t connection;
    dispatch_queue_t queue;
    dispatch_semaphore_t invalidated;
    pthread_mutex_t lock;
    BluetoothLine *head, *tail;
    BluetoothMessage *messages, *messageTail;
    size_t messageCount;
    bool done, failed, scan, legacyEndpoint;
    double deadline;
} BluetoothCommand;

static TKPBluetoothHandler bluetooth_handler;
static TKPBluetoothState bluetooth_state_value = kTKPBluetoothStateUnknown;
static TKPTimerRef bluetooth_timer;
static BluetoothCommand *bluetooth_command;
static bool bluetooth_scanning;
static double bluetooth_next_command;
static uint64_t bluetooth_generation;
static bool bluetooth_legacy_endpoint;

typedef struct BluetoothSeen {
    struct BluetoothSeen *next;
    char identifier[32];
} BluetoothSeen;
static BluetoothSeen *bluetooth_seen;

static void bluetooth_free_messages(BluetoothMessage *message) {
    while (message) { BluetoothMessage *next = message->next; xpc_release(message->message); free(message); message = next; }
}

static void bluetooth_free_lines(BluetoothLine *line) {
    while (line) { BluetoothLine *next = line->next; free(line->text); free(line); line = next; }
}

static void bluetooth_clear_seen(void) {
    while (bluetooth_seen) {
        BluetoothSeen *next = bluetooth_seen->next;
        free(bluetooth_seen);
        bluetooth_seen = next;
    }
}

static void bluetooth_receive(BluetoothCommand *command, xpc_object_t message) {
    xpc_type_t type = xpc_get_type(message);
    if (type != XPC_TYPE_ERROR && type != XPC_TYPE_DICTIONARY) return;
    pthread_mutex_lock(&command->lock);
    if (type == XPC_TYPE_ERROR) {
        command->failed = command->done = true;
    } else if (xpc_dictionary_get_uint64(message, "version") == 1) {
        BluetoothMessage *item = command->messageCount < 256 ? calloc(1, sizeof *item) : NULL;
        if (item) {
            item->message = xpc_retain(message);
            if (command->messageTail) command->messageTail->next = item; else command->messages = item;
            command->messageTail = item; command->messageCount++;
        } else command->failed = command->done = true;
    } else {
        const char *text = xpc_dictionary_get_string(message, "line");
        if (text) {
            BluetoothLine *line = calloc(1, sizeof *line);
            if (line) line->text = strdup(text);
            if (line && line->text) {
                if (command->tail) command->tail->next = line; else command->head = line;
                command->tail = line;
            } else { free(line); command->failed = true; }
        }
        if (xpc_dictionary_get_bool(message, "done")) command->done = true;
    }
    pthread_mutex_unlock(&command->lock);
    if (message == XPC_ERROR_CONNECTION_INVALID) dispatch_semaphore_signal(command->invalidated);
}

static void bluetooth_close_command(void) {
    BluetoothCommand *command = bluetooth_command;
    bluetooth_command = NULL;
    if (!command) return;
    /* Cancellation schedules the final invalidation on this private queue.
     * Wait for it before freeing the context or unloading the PAL. The XPC
     * thread never calls a framework callback, so there is no loop deadlock. */
    xpc_connection_cancel(command->connection);
    dispatch_semaphore_wait(command->invalidated, DISPATCH_TIME_FOREVER);
    dispatch_sync(command->queue, ^{});
    xpc_release(command->connection);
    bluetooth_free_lines(command->head);
    bluetooth_free_messages(command->messages);
    pthread_mutex_destroy(&command->lock);
    dispatch_release(command->invalidated);
    dispatch_release(command->queue);
    free(command);
}

static bool bluetooth_begin_command(bool scan) {
    BluetoothCommand *command = calloc(1, sizeof *command);
    if (!command) return false;
    pthread_mutex_init(&command->lock, NULL);
    command->queue = dispatch_queue_create("org.tunki.platform.darwin.bluetooth", DISPATCH_QUEUE_SERIAL);
    command->invalidated = dispatch_semaphore_create(0);
    command->legacyEndpoint = bluetooth_legacy_endpoint;
    const char *service = command->legacyEndpoint ? "org.puredarwin.bluetoothd" : "org.pureswift.bluetoothd";
    command->connection = xpc_connection_create_mach_service(service, command->queue, 0);
    if (!command->connection) {
        pthread_mutex_destroy(&command->lock);
        dispatch_release(command->queue);
        dispatch_release(command->invalidated);
        free(command);
        return false;
    }
    command->scan = scan;
    command->deadline = backend->monotonicTime() + (scan ? 7 : 3);
    bluetooth_command = command;
    xpc_connection_set_event_handler(command->connection, ^(xpc_object_t message) {
        bluetooth_receive(command, message);
    });
    xpc_connection_resume(command->connection);
    xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(request, "command", scan ? "scan" : "status");
    if (scan) xpc_dictionary_set_int64(request, "seconds", 3);
    xpc_connection_send_message(command->connection, request);
    xpc_release(request);
    return true;
}

static void bluetooth_report_state(TKPBluetoothState state) {
    if (state == bluetooth_state_value) return;
    bluetooth_state_value = state;
    if (bluetooth_handler.stateChanged) bluetooth_handler.stateChanged(bluetooth_handler.context, state);
}

#include "bluetooth_native.inc"

static void bluetooth_discovered(const char *line) {
    char identifier[32];
    int rssi, nameOffset = 0;
    if (sscanf(line, "%31s %d dBm %n", identifier, &rssi, &nameOffset) != 2 || !nameOffset || !strchr(identifier, ':')) return;
    for (BluetoothSeen *seen = bluetooth_seen; seen; seen = seen->next)
        if (strcmp(seen->identifier, identifier) == 0) return;
    BluetoothSeen *seen = calloc(1, sizeof *seen);
    if (!seen) return;
    strlcpy(seen->identifier, identifier, sizeof seen->identifier);
    seen->next = bluetooth_seen;
    bluetooth_seen = seen;
    const char *name = line + nameOffset;
    if (strncmp(name, "HID ", 4) == 0) name += 4;
    char *copy = strndup(name, strcspn(name, "\r\n"));
    if (bluetooth_handler.deviceDiscovered)
        bluetooth_handler.deviceDiscovered(bluetooth_handler.context, identifier, copy && *copy ? copy : NULL, rssi, NULL, 0);
    free(copy);
}

static void bluetooth_tick(void *context) {
    (void)context;
    if (!bluetooth_command) {
        if (backend->monotonicTime() < bluetooth_next_command) return;
        if (!bluetooth_begin_command(bluetooth_scanning)) {
            bluetooth_next_command = backend->monotonicTime() + 5;
            bluetooth_report_state(kTKPBluetoothStateUnsupported);
        }
        return;
    }
    BluetoothCommand *command = bluetooth_command;
    bool scan = command->scan;
    pthread_mutex_lock(&command->lock);
    BluetoothLine *lines = command->head;
    command->head = command->tail = NULL;
    BluetoothMessage *messages = command->messages;
    command->messages = command->messageTail = NULL;
    command->messageCount = 0;
    bool failed = command->failed;
    bool timedOut = !command->done && backend->monotonicTime() >= command->deadline;
    bool done = command->done || timedOut;
    pthread_mutex_unlock(&command->lock);
    uint64_t generation = bluetooth_generation;
    for (BluetoothMessage *message = messages; message && generation == bluetooth_generation; message = message->next) native_message(message->message);
    bluetooth_free_messages(messages);
    if (generation != bluetooth_generation) { bluetooth_free_lines(lines); return; }
    if (bluetooth_native) {
        bluetooth_free_lines(lines);
        if (!failed) { native_expire(); return; }
        native_lost();
        if (generation != bluetooth_generation) return;
        bluetooth_close_command();
        bluetooth_next_command = backend->monotonicTime() + 3;
        bluetooth_report_state(kTKPBluetoothStateUnsupported);
        return;
    }
    TKPBluetoothState state = bluetooth_state_value;
    for (BluetoothLine *line = lines; line && generation == bluetooth_generation; line = line->next) {
        if (strncmp(line->text, "error:", 6) == 0) {
            if (strstr(line->text, "only root")) state = kTKPBluetoothStateUnauthorized;
            else if (strstr(line->text, "no controller")) state = kTKPBluetoothStateUnsupported;
        } else if (scan) {
            if (strncmp(line->text, "scan done,", 10) == 0) state = kTKPBluetoothStatePoweredOn;
            else bluetooth_discovered(line->text);
        } else if (strncmp(line->text, "controller ", 11) == 0) {
            state = strstr(line->text, ", ready") ? kTKPBluetoothStatePoweredOn : kTKPBluetoothStateUnknown;
        }
    }
    bluetooth_free_lines(lines);
    if (generation != bluetooth_generation) return;
    if ((failed || timedOut) && !command->legacyEndpoint) {
        bluetooth_legacy_endpoint = true;
        bluetooth_close_command();
        bluetooth_next_command = backend->monotonicTime();
        return;
    }
    if (done) {
        bluetooth_close_command();
        bluetooth_next_command = backend->monotonicTime() + (bluetooth_scanning ? 0.25 : 5);
    }
    if (failed || timedOut) state = geteuid() == 0 ? kTKPBluetoothStateUnsupported : kTKPBluetoothStateUnauthorized;
    bluetooth_report_state(state);
}

static void bluetooth_stop_scan(void) {
    bluetooth_scanning = false;
    if (bluetooth_native) { native_send(CFSTR("stopScan"), NULL, NativeIgnore, 0, NULL, NULL, false); return; }
    bluetooth_generation++;
    bluetooth_clear_seen();
    if (bluetooth_command && bluetooth_command->scan) bluetooth_close_command();
    bluetooth_next_command = backend->monotonicTime() + 3;
}

static TKPStatus bluetooth_start_scan(const char *const *services, size_t count, bool duplicates) {
    if (bluetooth_native) {
        if (bluetooth_state_value != kTKPBluetoothStatePoweredOn) return kTKPStatusUnavailable;
        TKPStatus status = native_scan(services, count, duplicates);
        if (status == kTKPStatusSuccess) bluetooth_scanning = true;
        return status;
    }
    (void)services;
    /* The legacy daemon filters duplicates and sends no raw advertisements or UUIDs. */
    if (count || duplicates) return kTKPStatusUnsupported;
    if (geteuid() != 0 || bluetooth_state_value != kTKPBluetoothStatePoweredOn || !bluetooth_timer)
        return kTKPStatusUnavailable;
    if (bluetooth_scanning) return kTKPStatusSuccess;
    bluetooth_scanning = true;
    bluetooth_next_command = backend->monotonicTime();
    return kTKPStatusSuccess;
}

static void bluetooth_reset(void) {
    bluetooth_generation++;
    bluetooth_stop_scan();
    native_clear();
    bluetooth_close_command();
    if (bluetooth_timer) { backend->timerCancel(bluetooth_timer); bluetooth_timer = NULL; }
    memset(&bluetooth_handler, 0, sizeof bluetooth_handler);
    memset(&native_server_handler, 0, sizeof native_server_handler);
    memset(&native_gatt_handler, 0, sizeof native_gatt_handler);
    memset(&native_gatt_server_handler, 0, sizeof native_gatt_server_handler);
    bluetooth_state_value = kTKPBluetoothStateUnknown;
    bluetooth_legacy_endpoint = false;
}

static void bluetooth_ensure_timer(void) {
    if (bluetooth_timer || !darwin_started) return;
    bluetooth_next_command = backend->monotonicTime();
    backend->timerCreate(0.05, true, bluetooth_tick, NULL, &bluetooth_timer);
}
static void bluetooth_set_handler(const TKPBluetoothHandler *handler) {
    if (!native_server_handler.size) bluetooth_reset();
    else {
        bluetooth_stop_scan();
        for (NativeDevice *device = native_devices; device; device = device->next)
            if (device->central) native_disconnect(device->identifier);
        memset(&bluetooth_handler, 0, sizeof bluetooth_handler);
    }
    if (!darwin_started || !handler || handler->size < offsetof(TKPBluetoothHandler, stateChanged)) return;
    memcpy(&bluetooth_handler, handler, handler->size < sizeof bluetooth_handler ? handler->size : sizeof bluetooth_handler);
    bluetooth_ensure_timer();
    if (bluetooth_state_value != kTKPBluetoothStateUnknown && bluetooth_handler.stateChanged)
        bluetooth_handler.stateChanged(bluetooth_handler.context, bluetooth_state_value);
}

static TKPBluetoothState bluetooth_state(void) {
    return !bluetooth_native && geteuid() != 0 ? kTKPBluetoothStateUnauthorized : bluetooth_state_value;
}

static TKPStatus bluetooth_connect(uint64_t request, const char *device) {
    return bluetooth_native ? native_connect(request, device) : kTKPStatusUnsupported;
}
static TKPStatus bluetooth_services(uint64_t request, const char *device) {
    return bluetooth_native ? native_discover(request, device, NULL) : kTKPStatusUnsupported;
}
static TKPStatus bluetooth_characteristics(uint64_t request, const char *device, const char *service) {
    return bluetooth_native ? native_discover(request, device, service) : kTKPStatusUnsupported;
}
static TKPStatus bluetooth_read(uint64_t request, const char *device, const char *characteristic) {
    return bluetooth_native ? native_attribute(request, device, characteristic, NativeRead, NULL, 0, false) : kTKPStatusUnsupported;
}
static void bluetooth_disconnect(const char *device) { if (bluetooth_native) native_disconnect(device); }
static size_t bluetooth_maximum_write(const char *identifier) {
    NativeDevice *device = native_find(identifier);
    return device && device->mtu >= 3 ? device->mtu - 3 : 0;
}
static TKPStatus bluetooth_write(uint64_t request, const char *device, const char *characteristic,
                                 const uint8_t *value, size_t length, bool response) {
    return bluetooth_native ? native_attribute(request, device, characteristic, NativeWrite, value, length, response) : kTKPStatusUnsupported;
}
static TKPStatus bluetooth_notifications(const char *device, const char *characteristic, bool enabled) {
    return bluetooth_native ? native_attribute(0, device, characteristic, NativeDescriptors, NULL, 0, enabled) : kTKPStatusUnsupported;
}

static void bluetooth_set_server_handler(const TKPBluetoothServerHandler *handler) {
    if (!handler || handler->size < offsetof(TKPBluetoothServerHandler, read)) {
        if (bluetooth_native) { native_send(CFSTR("stopAdvertising"), NULL, NativeIgnore, 0, NULL, NULL, false); native_unpublish(); }
        memset(&native_server_handler, 0, sizeof native_server_handler);
        if (!bluetooth_handler.size) bluetooth_reset();
        return;
    }
    if (!darwin_started) return;
    memcpy(&native_server_handler, handler, handler->size < sizeof native_server_handler ? handler->size : sizeof native_server_handler);
    bluetooth_ensure_timer();
}
/* Version 1 clients expect publication to finish before advertising. Consume
 * only the publication replies here; other events stay queued for the pump. */
static BluetoothMessage *bluetooth_publication_reply(void) {
    BluetoothCommand *command = bluetooth_command;
    if (!command) return NULL;
    pthread_mutex_lock(&command->lock);
    BluetoothMessage **slot = &command->messages, *previous = NULL;
    while (*slot) {
        uint64_t id = xpc_dictionary_get_uint64((*slot)->message, "request");
        NativeRequest *request = native_requests;
        while (request && request->id != id) request = request->next;
        if (request && request->operation == NativePublish) break;
        previous = *slot; slot = &(*slot)->next;
    }
    BluetoothMessage *result = *slot;
    if (result) {
        *slot = result->next;
        if (command->messageTail == result) command->messageTail = previous;
        command->messageCount--; result->next = NULL;
    }
    pthread_mutex_unlock(&command->lock);
    return result;
}
static TKPStatus bluetooth_publish(const TKPGATTService *services, size_t count) {
    TKPStatus status = native_publish(0, services, count);
    if (status != kTKPStatusSuccess) return status;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    while (native_publish_pending && bluetooth_command) {
        BluetoothMessage *reply = bluetooth_publication_reply();
        if (reply) { native_message(reply->message); bluetooth_free_messages(reply); continue; }
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec - start.tv_sec >= 5) { native_unpublish(); return kTKPStatusUnavailable; }
        usleep(1000);
    }
    return native_publish_failed ? kTKPStatusUnavailable : kTKPStatusSuccess;
}
static TKPStatus bluetooth_publish_async(uint64_t token, const TKPGATTService *services, size_t count) { return native_publish(token, services, count); }
static void bluetooth_stop_advertising(void) { if (bluetooth_native) native_send(CFSTR("stopAdvertising"), NULL, NativeIgnore, 0, NULL, NULL, false); }

#include "bluetooth_classic.inc"

static const TKPBluetoothInterface darwin_bluetooth = {
    .size = sizeof(TKPBluetoothInterface), .version = kTKPBluetoothVersion,
    .setHandler = bluetooth_set_handler, .state = bluetooth_state,
    .startScan = bluetooth_start_scan, .stopScan = bluetooth_stop_scan,
    .connect = bluetooth_connect, .disconnect = bluetooth_disconnect,
    .maximumWriteLength = bluetooth_maximum_write, .discoverServices = bluetooth_services,
    .discoverCharacteristics = bluetooth_characteristics, .read = bluetooth_read,
    .write = bluetooth_write, .setNotifications = bluetooth_notifications,
    .setServerHandler = bluetooth_set_server_handler, .publishServices = bluetooth_publish,
    .unpublishServices = native_unpublish, .startAdvertising = native_advertise, .stopAdvertising = bluetooth_stop_advertising,
    .notify = native_notify, .publishServicesAsync = bluetooth_publish_async,
    .gattClient = &darwin_gatt_client, .gattServer = &darwin_gatt_server, .l2cap = &darwin_l2cap,
    .classic = &darwin_classic,
};
