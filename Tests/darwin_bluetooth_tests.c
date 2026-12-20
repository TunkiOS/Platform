/* Exercise the Darwin client's actual XPC messages against a mock service. The test neither requires root nor contacts pdbluetoothd. */
#include "TKP.h"
#include <dispatch/dispatch.h>
#include <Block.h>
#include <xpc/xpc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct MockConnection {
    dispatch_queue_t queue;
    xpc_handler_t handler;
    bool resumed;
} MockConnection;
static MockConnection *mock_connection;

static xpc_connection_t mock_connect(const char *service, dispatch_queue_t queue, uint64_t flags) {
    CHECK(strcmp(service, "org.puredarwin.bluetoothd") == 0 && flags == 0 && !mock_connection);
    mock_connection = calloc(1, sizeof *mock_connection);
    CHECK(mock_connection);
    mock_connection->queue = queue;
    return (xpc_connection_t)mock_connection;
}
static uid_t mock_euid(void) { return 0; }

static void mock_set_handler(xpc_connection_t connection, xpc_handler_t handler) {
    MockConnection *peer = (MockConnection *)connection;
    CHECK(peer == mock_connection && !peer->handler);
    peer->handler = Block_copy(handler);
}
static void mock_resume(xpc_connection_t connection) {
    MockConnection *peer = (MockConnection *)connection;
    CHECK(peer == mock_connection && peer->handler);
    peer->resumed = true;
}
static void send_line(MockConnection *peer, const char *line) {
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
    if (line) xpc_dictionary_set_string(message, "line", line);
    else xpc_dictionary_set_bool(message, "done", true);
    peer->handler(message);
    xpc_release(message);
}

static void mock_send(xpc_connection_t connection, xpc_object_t message) {
    MockConnection *peer = (MockConnection *)connection;
    CHECK(peer == mock_connection && peer->resumed && xpc_get_type(message) == XPC_TYPE_DICTIONARY);
    xpc_retain(message);
    dispatch_async(peer->queue, ^{
        const char *command = xpc_dictionary_get_string(message, "command");
        CHECK(command);
        if (strcmp(command, "status") == 0) {
            send_line(peer, "controller 00:01:02:03:04:05/public, ready\n");
        } else if (strcmp(command, "scan") == 0) {
            CHECK(xpc_dictionary_get_int64(message, "seconds") == 3);
            send_line(peer, "aa:bb:cc:dd:ee:ff/public  -42 dBm HID Keyboard\n");
            send_line(peer, "aa:bb:cc:dd:ee:ff/public  -42 dBm HID Keyboard\n");
            send_line(peer, "ab:bc:cd:de:ef:f0/random  -60 dBm\n");
            send_line(peer, "scan done, 2 devices\n");
        } else CHECK(false);
        send_line(peer, NULL);
        xpc_release(message);
    });
}
static void mock_cancel(xpc_connection_t connection) {
    MockConnection *peer = (MockConnection *)connection;
    CHECK(peer == mock_connection);
    dispatch_async(peer->queue, ^{ peer->handler((xpc_object_t)XPC_ERROR_CONNECTION_INVALID); });
}
static void mock_release(void *object) {
    if (object == mock_connection) {
        Block_release(mock_connection->handler);
        free(mock_connection);
        mock_connection = NULL;
    } else xpc_release((xpc_object_t)object);
}

static double clock_now;
static double mock_time(void) { return clock_now; }
struct __TKPTimer { void (*callback)(void *); void *context; bool active; };
static struct __TKPTimer timer_slot;
static TKPStatus mock_timer_create(double interval, bool repeats, void (*callback)(void *), void *context, TKPTimerRef *timer) {
    CHECK(interval == 0.05 && repeats && !timer_slot.active);
    timer_slot = (struct __TKPTimer){callback, context, true};
    *timer = &timer_slot;
    return kTKPStatusSuccess;
}
static void mock_timer_cancel(TKPTimerRef timer) { CHECK(timer == &timer_slot && timer->active); timer->active = false; }
static const TKPInterface fake_backend = {.monotonicTime = mock_time, .timerCreate = mock_timer_create, .timerCancel = mock_timer_cancel};
static const TKPInterface *backend = &fake_backend;
static bool darwin_started = true;

#define xpc_connection_create_mach_service mock_connect
#define xpc_connection_set_event_handler mock_set_handler
#define xpc_connection_resume mock_resume
#define xpc_connection_send_message mock_send
#define xpc_connection_cancel mock_cancel
#define xpc_release mock_release
#define geteuid mock_euid
#include "../Darwin/bluetooth.inc"

static unsigned state_changes, discovered;
static bool stop_on_discovery;
static void state_changed(void *context, TKPBluetoothState state) {
    (void)context;
    CHECK(state == kTKPBluetoothStatePoweredOn);
    state_changes++;
}
static void device_discovered(void *context, const char *identifier, const char *name, int32_t rssi, const uint8_t *data, size_t length) {
    (void)context;
    CHECK(!data && length == 0);
    if (discovered % 2 == 0) {
        CHECK(strcmp(identifier, "aa:bb:cc:dd:ee:ff/public") == 0);
        CHECK(name && strcmp(name, "Keyboard") == 0 && rssi == -42);
    } else {
        CHECK(strcmp(identifier, "ab:bc:cd:de:ef:f0/random") == 0);
        CHECK(!name && rssi == -60);
    }
    discovered++;
    if (stop_on_discovery) darwin_bluetooth.stopScan();
}

static void pump_until(unsigned *value, unsigned expected) {
    for (unsigned attempt = 0; attempt < 5000 && *value < expected; attempt++) {
        if (timer_slot.active) timer_slot.callback(timer_slot.context);
        usleep(1000);
    }
    CHECK(*value == expected);
}

int main(void) {
    TKPBluetoothHandler handler = {.size = sizeof handler, .stateChanged = state_changed, .deviceDiscovered = device_discovered};
    darwin_bluetooth.setHandler(&handler);
    pump_until(&state_changes, 1);
    CHECK(darwin_bluetooth.state() == kTKPBluetoothStatePoweredOn);
    const char *services[] = {"180D"};
    CHECK(darwin_bluetooth.startScan(services, 1, false) == kTKPStatusUnsupported);
    CHECK(darwin_bluetooth.startScan(NULL, 0, true) == kTKPStatusUnsupported);
    CHECK(darwin_bluetooth.startScan(NULL, 0, false) == kTKPStatusSuccess);
    pump_until(&discovered, 2);
    darwin_bluetooth.stopScan();
    CHECK(darwin_bluetooth.startScan(NULL, 0, false) == kTKPStatusSuccess);
    stop_on_discovery = true;
    pump_until(&discovered, 3);
    CHECK(!bluetooth_scanning && !bluetooth_command);
    darwin_bluetooth.setHandler(NULL);
    CHECK(!timer_slot.active);
    CHECK(!mock_connection);
    puts("Darwin Bluetooth XPC discovery tests passed");
    return 0;
}
