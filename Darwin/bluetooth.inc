#include "TKPBluetooth.h"
#include <dispatch/dispatch.h>
#include <xpc/xpc.h>

/* PureDarwin's pdbluetoothd owns the HCI controller and NimBLE host. Its
 * current privileged XPC interface exposes controller status and discovery
 * as a stream of lines, followed by a dictionary with done=true.
 * https://github.com/PureDarwin/PureDarwin/blob/5a6063e44899297b280ae8909bf5971343e716db/src/Userspace/pdbluetoothd/pdbt_xpc.h */
typedef struct BluetoothLine {
    struct BluetoothLine *next;
    char *text;
} BluetoothLine;

typedef struct BluetoothCommand {
    xpc_connection_t connection;
    dispatch_queue_t queue;
    dispatch_semaphore_t invalidated;
    pthread_mutex_t lock;
    BluetoothLine *head, *tail;
    bool done, failed, scan;
    double deadline;
} BluetoothCommand;

static TKPBluetoothHandler bluetooth_handler;
static TKPBluetoothState bluetooth_state_value = kTKPBluetoothStateUnknown;
static TKPTimerRef bluetooth_timer;
static BluetoothCommand *bluetooth_command;
static bool bluetooth_scanning;
static double bluetooth_next_command;
static uint64_t bluetooth_generation;

typedef struct BluetoothSeen {
    struct BluetoothSeen *next;
    char identifier[32];
} BluetoothSeen;
static BluetoothSeen *bluetooth_seen;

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
    command->connection = xpc_connection_create_mach_service("org.puredarwin.bluetoothd", command->queue, 0);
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
    if (geteuid() != 0) { bluetooth_report_state(kTKPBluetoothStateUnauthorized); return; }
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
    bool failed = command->failed;
    bool timedOut = !command->done && backend->monotonicTime() >= command->deadline;
    bool done = command->done || timedOut;
    pthread_mutex_unlock(&command->lock);
    uint64_t generation = bluetooth_generation;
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
    if (done) {
        bluetooth_close_command();
        bluetooth_next_command = backend->monotonicTime() + (bluetooth_scanning ? 0.25 : 5);
    }
    if (failed || timedOut) state = kTKPBluetoothStateUnsupported;
    bluetooth_report_state(state);
}

static void bluetooth_stop_scan(void) {
    bluetooth_generation++;
    bluetooth_scanning = false;
    bluetooth_clear_seen();
    if (bluetooth_command && bluetooth_command->scan) bluetooth_close_command();
    bluetooth_next_command = backend->monotonicTime() + 3;
}

static TKPStatus bluetooth_start_scan(const char *const *services, size_t count, bool duplicates) {
    (void)services;
    /* The daemon filters duplicates and sends no raw advertisements or UUIDs. */
    if (count || duplicates) return kTKPStatusUnsupported;
    if (geteuid() != 0 || bluetooth_state_value != kTKPBluetoothStatePoweredOn || !bluetooth_timer)
        return kTKPStatusUnavailable;
    if (bluetooth_scanning) return kTKPStatusSuccess;
    bluetooth_scanning = true;
    bluetooth_next_command = backend->monotonicTime();
    return kTKPStatusSuccess;
}

static void bluetooth_reset(void) {
    bluetooth_stop_scan();
    bluetooth_close_command();
    if (bluetooth_timer) { backend->timerCancel(bluetooth_timer); bluetooth_timer = NULL; }
    memset(&bluetooth_handler, 0, sizeof bluetooth_handler);
    bluetooth_state_value = kTKPBluetoothStateUnknown;
}

static void bluetooth_set_handler(const TKPBluetoothHandler *handler) {
    bluetooth_reset();
    if (!darwin_started || !handler || handler->size < offsetof(TKPBluetoothHandler, stateChanged)) return;
    memcpy(&bluetooth_handler, handler, handler->size < sizeof bluetooth_handler ? handler->size : sizeof bluetooth_handler);
    bluetooth_next_command = backend->monotonicTime();
    backend->timerCreate(0.05, true, bluetooth_tick, NULL, &bluetooth_timer);
}

static TKPBluetoothState bluetooth_state(void) {
    return geteuid() != 0 ? kTKPBluetoothStateUnauthorized : bluetooth_state_value;
}

/* Pairing in pdbluetoothd is restricted to system HID devices. Mapping that
 * command to a generic LE connection would give consumers false success.
 * The current Swift consumer calls the central entries directly, so these
 * return Unsupported instead of exposing null function pointers. */
static TKPStatus bluetooth_unsupported_device(uint64_t request, const char *device) {
    (void)request; (void)device; return kTKPStatusUnsupported;
}
static TKPStatus bluetooth_unsupported_attribute(uint64_t request, const char *device, const char *attribute) {
    (void)request; (void)device; (void)attribute; return kTKPStatusUnsupported;
}
static void bluetooth_disconnect(const char *device) { (void)device; }
static size_t bluetooth_maximum_write(const char *device) { (void)device; return 0; }
static TKPStatus bluetooth_write(uint64_t request, const char *device, const char *characteristic,
                                 const uint8_t *value, size_t length, bool response) {
    (void)value; (void)length; (void)response;
    return bluetooth_unsupported_attribute(request, device, characteristic);
}
static TKPStatus bluetooth_notifications(const char *device, const char *characteristic, bool enabled) {
    (void)enabled; return bluetooth_unsupported_attribute(0, device, characteristic);
}

static const TKPBluetoothInterface darwin_bluetooth = {
    .size = sizeof(TKPBluetoothInterface), .version = kTKPBluetoothVersion,
    .setHandler = bluetooth_set_handler, .state = bluetooth_state,
    .startScan = bluetooth_start_scan, .stopScan = bluetooth_stop_scan,
    .connect = bluetooth_unsupported_device, .disconnect = bluetooth_disconnect,
    .maximumWriteLength = bluetooth_maximum_write, .discoverServices = bluetooth_unsupported_device,
    .discoverCharacteristics = bluetooth_unsupported_attribute, .read = bluetooth_unsupported_attribute,
    .write = bluetooth_write, .setNotifications = bluetooth_notifications,
};
