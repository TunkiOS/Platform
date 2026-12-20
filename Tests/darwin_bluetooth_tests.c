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
    bool resumed, legacyEndpoint;
} MockConnection;
static MockConnection *mock_connection;
static bool native_mode;
static void mock_native_request(MockConnection *peer, xpc_object_t message);
static void mock_native_adapter(MockConnection *peer);

static xpc_connection_t mock_connect(const char *service, dispatch_queue_t queue, uint64_t flags) {
    CHECK((strcmp(service, "org.pureswift.bluetoothd") == 0 || strcmp(service, "org.puredarwin.bluetoothd") == 0) && flags == 0 && !mock_connection);
    mock_connection = calloc(1, sizeof *mock_connection);
    CHECK(mock_connection);
    mock_connection->queue = queue;
    mock_connection->legacyEndpoint = strcmp(service, "org.puredarwin.bluetoothd") == 0;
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
        if (!native_mode && !peer->legacyEndpoint) {
            peer->handler((xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
            xpc_release(message); return;
        }
        if (native_mode && !command) { mock_native_request(peer, message); xpc_release(message); return; }
        CHECK(command);
        if (strcmp(command, "status") == 0) {
            if (native_mode) mock_native_adapter(peer);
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

static void test_native(void);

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
    test_native();
    puts("Darwin Bluetooth XPC discovery and GATT tests passed");
    return 0;
}

static const char *native_peer = "11:22:33:44:55:66/public";
static const char *native_central = "22:33:44:55:66:77/public";
static unsigned channel_received, channel_sent, channel_closed;
static const char *channel_outgoing = "00000000-0000-4000-8000-000000000101";
static const char *channel_incoming = "00000000-0000-4000-8000-000000000102";
static CFStringRef client_link, server_link;
static unsigned native_discovered, native_connected, native_services, native_characteristics, native_values, native_writes;
static unsigned native_published_count, native_read_count, native_write_count, native_subscribed, native_notify_count, native_responses;
static bool instance_test, instance_server_test;
static unsigned instance_published, instance_unpublished, instance_server_reads, instance_server_writes, instance_server_subscribed, instance_notified;
static TKPGATTAttributeID instance_services[2], instance_characteristics[2], instance_descriptor;
static unsigned instances_discovered, instance_values, instance_writes, instance_notifications, instance_read_errors, instance_invalidations;

static CFMutableDictionaryRef mock_entry(const char *uuid, uint16_t handle, uint16_t end, bool characteristic) {
    CFMutableDictionaryRef entry = native_dictionary();
    native_put_string(entry, CFSTR("uuid"), uuid);
    if (characteristic) {
        native_put_integer(entry, CFSTR("declarationHandle"), handle - 1);
        native_put_integer(entry, CFSTR("valueHandle"), handle);
        native_put_integer(entry, CFSTR("properties"), kTKPGATTRead | kTKPGATTWrite | kTKPGATTNotify);
    } else {
        native_put_integer(entry, CFSTR("handle"), handle);
        CFDictionarySetValue(entry, CFSTR("primary"), kCFBooleanTrue);
    }
    native_put_integer(entry, CFSTR("endHandle"), end);
    return entry;
}
static void mock_emit(MockConnection *peer, uint64_t id, CFStringRef type, CFTypeRef fields, bool associated) {
    CFMutableDictionaryRef body = native_dictionary();
    if (fields) {
        if (associated) CFDictionarySetValue(body, CFSTR("_0"), fields);
        else { CFRelease(body); body = (CFMutableDictionaryRef)CFRetain(fields); }
    }
    CFMutableDictionaryRef payload = native_dictionary();
    bool failed = CFEqual(type, CFSTR("error"));
    if (failed) { CFRelease(payload); payload = (CFMutableDictionaryRef)CFRetain(body); }
    else CFDictionarySetValue(payload, type, body);
    CFDataRef data = CFPropertyListCreateData(kCFAllocatorDefault, payload, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    CHECK(data);
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_uint64(message, "version", 1);
    xpc_dictionary_set_uint64(message, "request", id);
    xpc_dictionary_set_bool(message, "event", !id);
    xpc_dictionary_set_bool(message, "failed", failed);
    xpc_dictionary_set_data(message, "payload", CFDataGetBytePtr(data), (size_t)CFDataGetLength(data));
    peer->handler(message);
    xpc_release(message); CFRelease(data); CFRelease(payload); CFRelease(body);
}
static void mock_native_adapter(MockConnection *peer) {
    CFMutableDictionaryRef adapter = native_dictionary();
    native_put_integer(adapter, CFSTR("identifier"), 1);
    native_put_string(adapter, CFSTR("address"), "00:01:02:03:04:05");
    mock_emit(peer, 0, CFSTR("adapter"), adapter, true);
    CFRelease(adapter);
}
static CFMutableDictionaryRef mock_link(CFStringRef id, const char *address, bool central) {
    CFMutableDictionaryRef link = native_dictionary();
    CFDictionarySetValue(link, CFSTR("identifier"), id);
    native_put_string(link, CFSTR("peer"), address);
    CFDictionarySetValue(link, CFSTR("central"), central ? kCFBooleanTrue : kCFBooleanFalse);
    return link;
}
static void mock_native_request(MockConnection *peer, xpc_object_t message) {
    uint64_t id = xpc_dictionary_get_uint64(message, "request");
    CHECK(id && xpc_dictionary_get_uint64(message, "version") == 1);
    size_t length = 0;
    const void *bytes = xpc_dictionary_get_data(message, "payload", &length);
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, bytes, (CFIndex)length);
    CFPropertyListRef request = CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, NULL, NULL);
    CFRelease(data);
    CHECK(request);
    CFTypeRef fields = NULL;
    if ((fields = native_get(request, CFSTR("startScan")))) {
        CHECK(native_count(native_get(fields, CFSTR("services"))) == 1 && native_get(fields, CFSTR("duplicates")) == kCFBooleanTrue);
        mock_emit(peer, id, CFSTR("success"), NULL, false);
        CFMutableDictionaryRef report = native_dictionary();
        native_put_string(report, CFSTR("peer"), native_peer);
        native_put_string(report, CFSTR("name"), "Heart rate");
        native_put_integer(report, CFSTR("rssi"), -51);
        native_put_bytes(report, CFSTR("data"), (const uint8_t[]){3,3,13,24}, 4);
        mock_emit(peer, 0, CFSTR("advertisement"), report, false); CFRelease(report);
    } else if (native_get(request, CFSTR("connect"))) {
        CFMutableDictionaryRef link = mock_link(client_link, native_peer, true);
        mock_emit(peer, 0, CFSTR("connected"), link, true);
        mock_emit(peer, id, CFSTR("link"), link, true); CFRelease(link);
    } else if (native_get(request, CFSTR("publishLEChannel"))) {
        int psm = 0x80;
        CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &psm);
        mock_emit(peer, id, CFSTR("psm"), number, true); CFRelease(number);
    } else if (native_get(request, CFSTR("unlistenLEChannel"))) {
        mock_emit(peer, id, CFSTR("success"), NULL, false);
    } else if (native_get(request, CFSTR("openLEChannel"))) {
        CFStringRef channel = native_string(channel_outgoing);
        mock_emit(peer, id, CFSTR("channel"), channel, true); CFRelease(channel);
    } else if (native_get(request, CFSTR("leChannelInfo"))) {
        CFMutableDictionaryRef info = native_dictionary();
        native_put_integer(info, CFSTR("psm"), 0x80);
        native_put_integer(info, CFSTR("localMTU"), 64);
        native_put_integer(info, CFSTR("remoteMTU"), 64);
        mock_emit(peer, id, CFSTR("leChannelInfo"), info, false); CFRelease(info);
    } else if ((fields = native_get(request, CFSTR("sendLEChannel")))) {
        CFDataRef data = native_get(fields, CFSTR("data"));
        CHECK(data && CFDataGetLength(data) == 3 && !memcmp(CFDataGetBytePtr(data), "abc", 3));
        channel_sent++;
        mock_emit(peer, id, CFSTR("success"), NULL, false);
    } else if ((fields = native_get(request, CFSTR("receiveLEChannel")))) {
        if (channel_received == 0) {
            channel_received++;
            CFDataRef data = CFDataCreate(NULL, (const uint8_t *)"xyz", 3);
            mock_emit(peer, id, CFSTR("data"), data, true); CFRelease(data);
        }
        // A subsequent read waits for data until the channel is closed.
    } else if (native_get(request, CFSTR("closeLEChannel"))) {
        channel_closed++;
        mock_emit(peer, id, CFSTR("success"), NULL, false);
    } else if (native_get(request, CFSTR("exchangeMTU"))) {
        int mtu = 247;
        CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &mtu);
        mock_emit(peer, id, CFSTR("mtu"), number, true); CFRelease(number);
    } else if (native_get(request, CFSTR("discoverServices")) || native_get(request, CFSTR("discoverCharacteristics"))) {
        bool chars = native_get(request, CFSTR("discoverCharacteristics")) != NULL;
        CFMutableDictionaryRef entry = mock_entry(chars ? "2A37" : "180D", chars ? 3 : 1, 4, chars);
        CFMutableArrayRef array = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        CFArrayAppendValue(array, entry);
        if (instance_test) {
            CFMutableDictionaryRef second = mock_entry(chars ? "2A37" : "180D", chars ? 7 : 5, 9, chars);
            CFArrayAppendValue(array, second);
            CFRelease(second);
        }
        mock_emit(peer, id, chars ? CFSTR("characteristics") : CFSTR("services"), array, true);
        CFRelease(array); CFRelease(entry);
    } else if ((fields = native_get(request, CFSTR("read")))) {
        if (instance_test) {
            CHECK(native_integer(native_get(fields, CFSTR("handle")), 0) == 8);
            int64_t offset = native_integer(native_get(fields, CFSTR("offset")), 0);
            if (offset == 3) {
                CFMutableDictionaryRef error = native_dictionary();
                native_put_string(error, CFSTR("domain"), "att");
                native_put_integer(error, CFSTR("code"), 7);
                mock_emit(peer, id, CFSTR("error"), error, false);
                CFRelease(error); CFRelease(request); return;
            }
            CHECK(offset == 2);
        }
        CFDataRef value = CFDataCreate(NULL, (const uint8_t[]){9,8,7}, 3);
        mock_emit(peer, id, CFSTR("data"), value, true); CFRelease(value);
    } else if ((fields = native_get(request, CFSTR("write")))) {
        CHECK(native_integer(native_get(fields, CFSTR("handle")), 0) == (instance_test ? 7 : 3));
        CHECK(CFDataGetLength(native_get(fields, CFSTR("value"))) == 3);
        mock_emit(peer, id, CFSTR("success"), NULL, false);
    } else if (native_get(request, CFSTR("readRSSI"))) {
        int value = -43;
        CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &value);
        mock_emit(peer, id, CFSTR("rssi"), number, true);
        CFRelease(number);
    } else if (native_get(request, CFSTR("discoverDescriptors"))) {
        CFMutableDictionaryRef descriptor = native_dictionary();
        native_put_string(descriptor, CFSTR("uuid"), instance_test ? "2901" : "2902"); native_put_integer(descriptor, CFSTR("handle"), instance_test ? 8 : 4);
        CFMutableArrayRef array = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        CFArrayAppendValue(array, descriptor);
        if (instance_test) {
            CFMutableDictionaryRef cccd = native_dictionary();
            native_put_string(cccd, CFSTR("uuid"), "2902"); native_put_integer(cccd, CFSTR("handle"), 9);
            CFArrayAppendValue(array, cccd); CFRelease(cccd);
        }
        mock_emit(peer, id, CFSTR("descriptors"), array, true); CFRelease(array); CFRelease(descriptor);
    } else if ((fields = native_get(request, CFSTR("subscribe")))) {
        CHECK(native_integer(native_get(fields, CFSTR("descriptor")), 0) == (instance_test ? 9 : 4));
        CHECK(native_get(fields, CFSTR("notifications")) == kCFBooleanTrue);
        mock_emit(peer, id, CFSTR("success"), NULL, false);
        CFMutableDictionaryRef update = native_dictionary();
        CFDictionarySetValue(update, CFSTR("connection"), client_link);
        native_put_integer(update, CFSTR("handle"), instance_test ? 7 : 3); native_put_bytes(update, CFSTR("data"), (const uint8_t[]){9,8,7}, 3);
        mock_emit(peer, 0, CFSTR("value"), update, false); CFRelease(update);
    } else if ((fields = native_get(request, CFSTR("publish")))) {
        CHECK(native_count(native_get(native_get(fields, CFSTR("service")), CFSTR("characteristics"))) == 1);
        CFMutableDictionaryRef registration = native_dictionary();
        native_put_integer(registration, CFSTR("handle"), 10);
        int value = 12;
        CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &value);
        CFArrayRef array = CFArrayCreate(NULL, (const void **)&number, 1, &kCFTypeArrayCallBacks);
        CFDictionarySetValue(registration, CFSTR("characteristics"), array);
        if (instance_server_test) {
            CFTypeRef characteristics = native_get(native_get(fields, CFSTR("service")), CFSTR("characteristics"));
            CFTypeRef definition = CFArrayGetValueAtIndex(characteristics, 0);
            CHECK(native_count(native_get(definition, CFSTR("descriptors"))) == 1);
            int descriptorValue = 13, cccdValue = 14;
            CFNumberRef descriptor = CFNumberCreate(NULL, kCFNumberIntType, &descriptorValue);
            CFNumberRef cccd = CFNumberCreate(NULL, kCFNumberIntType, &cccdValue);
            const void *items[] = {descriptor, cccd};
            CFArrayRef descriptors = CFArrayCreate(NULL, items, 2, &kCFTypeArrayCallBacks);
            CFArrayRef sets = CFArrayCreate(NULL, (const void **)&descriptors, 1, &kCFTypeArrayCallBacks);
            CFDictionarySetValue(registration, CFSTR("descriptors"), sets);
            CFRelease(sets); CFRelease(descriptors); CFRelease(descriptor); CFRelease(cccd);
        }
        mock_emit(peer, id, CFSTR("registration"), registration, true);
        CFRelease(array); CFRelease(number); CFRelease(registration);
    } else if ((fields = native_get(request, CFSTR("advertise")))) {
        CHECK(CFDataGetLength(native_get(fields, CFSTR("data"))) >= 7);
        mock_emit(peer, id, CFSTR("success"), NULL, false);
        CFMutableDictionaryRef link = mock_link(server_link, native_central, false);
        mock_emit(peer, 0, CFSTR("connected"), link, true); CFRelease(link);
        CFMutableDictionaryRef mtu = native_dictionary();
        CFDictionarySetValue(mtu, CFSTR("connection"), server_link);
        native_put_integer(mtu, CFSTR("mtu"), 100);
        mock_emit(peer, 0, CFSTR("mtuChanged"), mtu, false); CFRelease(mtu);
        CFMutableDictionaryRef event = native_dictionary();
        native_put_string(event, CFSTR("peer"), native_central);
        native_put_string(event, CFSTR("transaction"), "00000000-0000-4000-8000-000000000003");
        native_put_integer(event, CFSTR("handle"), instance_server_test ? 13 : 12);
        native_put_integer(event, CFSTR("offset"), 1);
        native_put_integer(event, CFSTR("maximumLength"), 64);
        mock_emit(peer, 0, CFSTR("serverRead"), event, false);
        if (instance_server_test) native_put_string(event, CFSTR("transaction"), "00000000-0000-4000-8000-000000000004");
        CFMutableDictionaryRef written = native_dictionary();
        native_put_integer(written, CFSTR("handle"), 12); native_put_bytes(written, CFSTR("value"), (const uint8_t[]){1,2,3}, 3);
        CFArrayRef array = CFArrayCreate(NULL, (const void **)&written, 1, &kCFTypeArrayCallBacks);
        CFDictionarySetValue(event, CFSTR("writes"), array);
        mock_emit(peer, 0, CFSTR("serverWrite"), event, false);
        native_put_integer(event, CFSTR("configuration"), instance_server_test ? 2 : 1);
        native_put_integer(event, CFSTR("handle"), 12);
        mock_emit(peer, 0, CFSTR("subscription"), event, false);
        CFRelease(array); CFRelease(written); CFRelease(event);
    } else if ((fields = native_get(request, CFSTR("respond")))) {
        CHECK(native_integer(native_get(fields, CFSTR("status")), -1) == 0);
        native_responses++;
        mock_emit(peer, id, CFSTR("success"), NULL, false);
    } else if ((fields = native_get(request, CFSTR("notify")))) {
        CHECK(native_integer(native_get(fields, CFSTR("handle")), -1) == 12);
        native_notify_count++;
        mock_emit(peer, id, CFSTR("success"), NULL, false);
    } else if (native_get(request, CFSTR("stopScan")) || native_get(request, CFSTR("disconnect")) || native_get(request, CFSTR("unpublish")) || native_get(request, CFSTR("stopAdvertising"))) {
        mock_emit(peer, id, CFSTR("success"), NULL, false);
    } else CHECK(false);
    CFRelease(request);
}
static void native_discovery_callback(void *context, const char *peer, const char *name, int32_t rssi, const uint8_t *data, size_t length) {
    (void)context; CHECK(!strcmp(peer, native_peer) && !strcmp(name, "Heart rate") && rssi == -51 && length == 4 && data[2] == 13);
    native_discovered++;
}
static void native_connect_callback(void *context, uint64_t token, const char *peer, TKPStatus status) {
    (void)context; CHECK(token == 1 && !strcmp(peer, native_peer) && status == kTKPStatusSuccess);
    native_connected++;
}
static void native_services_callback(void *context, uint64_t token, const char *peer, const char *const *services, size_t count, TKPStatus status) {
    (void)context; CHECK(token == 2 && !strcmp(peer,native_peer) && status == kTKPStatusSuccess && count == 1 && !strcmp(services[0],"180D"));
    native_services++;
}
static void native_characteristics_callback(void *context, uint64_t token, const char *peer, const char *service, const char *const *chars, const uint8_t *properties, size_t count, TKPStatus status) {
    (void)context; CHECK(token == 3 && !strcmp(peer,native_peer) && !strcmp(service,"180D") && status == kTKPStatusSuccess && count == 1 && !strcmp(chars[0],"2A37") && properties[0] & kTKPGATTNotify);
    native_characteristics++;
}
static void native_value_callback(void *context, uint64_t token, const char *peer, const char *characteristic, const uint8_t *value, size_t length, TKPStatus status) {
    (void)context; CHECK((token == 4 || token == 0) && !strcmp(peer,native_peer) && !strcmp(characteristic,"2A37") && status == kTKPStatusSuccess && length == 3 && value[0] == 9);
    native_values++;
}
static void native_write_callback(void *context, uint64_t token, const char *peer, const char *characteristic, TKPStatus status) {
    (void)context; CHECK(token == 5 && !strcmp(peer,native_peer) && !strcmp(characteristic,"2A37") && status == kTKPStatusSuccess);
    native_writes++;
}
static void native_published_callback(void *context, uint64_t token, TKPStatus status) {
    (void)context; CHECK(token == 6 && status == kTKPStatusSuccess); native_published_count++;
}
static int32_t native_read_callback(void *context, const char *peer, const char *characteristic, uint8_t *value, size_t capacity) {
    (void)context; CHECK(!strcmp(peer,native_central) && !strcmp(characteristic,"2A37") && capacity >= 3); memcpy(value,"abc",3); native_read_count++; return 3;
}
static bool native_server_write_callback(void *context, const char *peer, const char *characteristic, const uint8_t *value, size_t length) {
    (void)context; CHECK(!strcmp(peer,native_central) && !strcmp(characteristic,"2A37") && length == 3 && value[0] == 1); native_write_count++; return true;
}
static void native_subscription_callback(void *context, const char *peer, const char *characteristic, bool subscribed) {
    (void)context; CHECK(!strcmp(peer,native_central) && !strcmp(characteristic,"2A37") && subscribed); native_subscribed++;
}
static void instance_discovered(void *context, uint64_t token, const char *peer, TKPGATTAttributeID parent,
                                TKPGATTAttributeKind kind, const TKPGATTAttributeInstance *attributes, size_t count, TKPGATTResult result) {
    (void)context;
    CHECK(!strcmp(peer, native_peer) && result.status == kTKPStatusSuccess);
    if (token == 10) {
        CHECK(kind == kTKPGATTServiceInstance && count == 2 && parent == 0);
        CHECK(!strcmp(attributes[0].uuid, attributes[1].uuid));
        instance_services[0] = attributes[0].identifier; instance_services[1] = attributes[1].identifier;
        CHECK(instance_services[0] != instance_services[1]);
    } else if (token == 11) {
        CHECK(kind == kTKPGATTCharacteristicInstance && count == 2 && parent == instance_services[1]);
        CHECK(!strcmp(attributes[0].uuid, attributes[1].uuid));
        instance_characteristics[0] = attributes[0].identifier; instance_characteristics[1] = attributes[1].identifier;
        CHECK(instance_characteristics[0] != instance_characteristics[1]);
    } else {
        CHECK(token == 12 && kind == kTKPGATTDescriptorInstance && count == 2 && parent == instance_characteristics[1]);
        instance_descriptor = attributes[0].identifier;
    }
    instances_discovered++;
}
static void instance_value(void *context, uint64_t token, const char *peer, TKPGATTAttributeID attribute,
                           const uint8_t *value, size_t length, TKPGATTResult result) {
    (void)context;
    CHECK(!strcmp(peer, native_peer));
    if (token == 16) {
        CHECK(attribute == instance_descriptor && result.status == kTKPStatusUnavailable && result.domain && !strcmp(result.domain, "att") && result.code == 7 && length == 0);
        instance_read_errors++;
        return;
    }
    CHECK((token == 13 && attribute == instance_descriptor) || (token == 0 && attribute == instance_characteristics[1]));
    CHECK(result.status == kTKPStatusSuccess && length == 3 && value[0] == 9);
    instance_values++;
}
static void instance_notification(void *context, uint64_t token, const char *peer, TKPGATTAttributeID attribute, bool enabled, TKPGATTResult result) {
    (void)context;
    CHECK(token == 15 && !strcmp(peer, native_peer) && attribute == instance_characteristics[1] && enabled && result.status == kTKPStatusSuccess);
    instance_notifications++;
}
static void instance_written(void *context, uint64_t token, const char *peer, TKPGATTAttributeID attribute, TKPGATTResult result) {
    (void)context;
    CHECK(token == 14 && !strcmp(peer, native_peer) && attribute == instance_characteristics[1] && result.status == kTKPStatusSuccess);
    instance_writes++;
}

static void instance_invalidated(void *context, const char *peer) {
    (void)context; CHECK(!strcmp(peer, native_peer)); instance_invalidations++;
}

static unsigned instance_rssi_reads;
static void instance_rssi(void *context, uint64_t token, const char *peer, int32_t rssi, TKPGATTResult result) {
    (void)context;
    CHECK(token == 19 && !strcmp(peer, native_peer) && rssi == -43 && result.status == kTKPStatusSuccess);
    instance_rssi_reads++;
}

static void test_instances(void) {
    instance_test = true;
    const TKPGATTClientInterface *gatt = darwin_bluetooth.gattClient;
    CHECK(darwin_bluetooth.version == kTKPBluetoothVersion && gatt);
    TKPGATTClientHandler handler = {.size = sizeof handler, .discovered = instance_discovered,
                                    .valueUpdated = instance_value, .writeFinished = instance_written, .notificationsChanged = instance_notification, .databaseInvalidated = instance_invalidated, .rssiRead = instance_rssi};
    gatt->setHandler(&handler);
    CHECK(gatt->readRSSI(19, native_peer) == kTKPStatusSuccess); pump_until(&instance_rssi_reads, 1);
    CHECK(gatt->discoverServices(10, native_peer, true) == kTKPStatusSuccess); pump_until(&instances_discovered, 1);
    CHECK(gatt->discoverCharacteristics(11, native_peer, instance_services[1]) == kTKPStatusSuccess); pump_until(&instances_discovered, 2);
    CHECK(gatt->discoverDescriptors(12, native_peer, instance_characteristics[1]) == kTKPStatusSuccess); pump_until(&instances_discovered, 3);
    CHECK(gatt->read(13, native_peer, instance_descriptor, 2) == kTKPStatusSuccess); pump_until(&instance_values, 1);
    CHECK(gatt->write(14, native_peer, instance_characteristics[1], 0, (const uint8_t[]){1,2,3}, 3, true) == kTKPStatusSuccess); pump_until(&instance_writes, 1);
    CHECK(gatt->setNotifications(15, native_peer, instance_characteristics[1], true) == kTKPStatusSuccess);
    pump_until(&instance_notifications, 1); pump_until(&instance_values, 2);
    CHECK(gatt->read(16, native_peer, instance_descriptor, 3) == kTKPStatusSuccess); pump_until(&instance_read_errors, 1);
    CHECK(gatt->read(17, native_peer, instance_descriptor ^ (1ULL << 16), 0) == kTKPStatusStale);
    CFMutableDictionaryRef changed = native_dictionary();
    CFDictionarySetValue(changed, CFSTR("connection"), client_link);
    mock_emit(mock_connection, 0, CFSTR("databaseChanged"), changed, false);
    CFRelease(changed);
    pump_until(&instance_invalidations, 1);
    CHECK(gatt->read(18, native_peer, instance_descriptor, 0) == kTKPStatusStale);
    gatt->setHandler(NULL);
    instance_test = false;
}

static void instance_published_callback(void *context, uint64_t token, TKPGATTAttributeID service, TKPGATTResult result) {
    (void)context;
    CHECK(token == 20 && service == 100 && result.status == kTKPStatusSuccess);
    instance_published++;
}
static void instance_unpublished_callback(void *context, uint64_t token, TKPGATTAttributeID service, TKPGATTResult result) {
    (void)context;
    CHECK(token == 22 && service == 100 && result.status == kTKPStatusSuccess);
    instance_unpublished++;
}
static void instance_server_read(void *context, const char *transaction, const char *central, TKPGATTAttributeID attribute, uint16_t offset, size_t maximumLength) {
    (void)context;
    CHECK(!strcmp(central, native_central) && attribute == 102 && offset == 1 && maximumLength == 64);
    CHECK(darwin_bluetooth.gattServer->respond(transaction, 0, (const uint8_t[]){1,2,3}, 3) == kTKPStatusSuccess);
    CHECK(darwin_bluetooth.gattServer->respond(transaction, 0, NULL, 0) == kTKPStatusStale);
    instance_server_reads++;
}
static void instance_server_write(void *context, const char *transaction, const char *central, const TKPGATTLocalWrite *writes, size_t count, bool prepared) {
    (void)context; (void)prepared;
    CHECK(!strcmp(central, native_central) && count == 1 && writes[0].attribute == 101 && writes[0].length == 3 && writes[0].value[0] == 1);
    CHECK(darwin_bluetooth.gattServer->respond(transaction, 0, NULL, 0) == kTKPStatusSuccess);
    instance_server_writes++;
}
static void instance_server_subscription(void *context, const char *central, TKPGATTAttributeID attribute, uint16_t configuration) {
    (void)context;
    CHECK(!strcmp(central, native_central) && attribute == 101 && configuration == 2);
    instance_server_subscribed++;
}
static void instance_notification_callback(void *context, uint64_t token, const char *central, TKPGATTAttributeID characteristic, TKPGATTResult result) {
    (void)context;
    CHECK(token == 21 && !strcmp(central, native_central) && characteristic == 101 && result.status == kTKPStatusSuccess);
    instance_notified++;
}

static unsigned instance_capacity_events;
static void instance_capacity_changed(void *context) {
    (void)context;
    instance_capacity_events++;
}

static void test_instance_server(void) {
    instance_server_test = true;
    const TKPGATTServerInterface *server = darwin_bluetooth.gattServer;
    CHECK(server);
    TKPGATTServerHandler handler = {.size = sizeof handler, .published = instance_published_callback,
        .unpublished = instance_unpublished_callback, .read = instance_server_read, .write = instance_server_write,
        .subscriptionChanged = instance_server_subscription, .notificationFinished = instance_notification_callback,
        .notificationCapacityChanged = instance_capacity_changed};
    server->setHandler(&handler);
    TKPGATTLocalAttribute descriptor = {.identifier = 102, .uuid = "2901", .permissions = kTKPGATTAttributeRead};
    TKPGATTLocalCharacteristic characteristic = {.attribute = {.identifier = 101, .uuid = "2A37",
        .permissions = kTKPGATTAttributeRead | kTKPGATTAttributeWrite}, .properties = kTKPGATTRead | kTKPGATTWrite | kTKPGATTIndicate,
        .descriptors = &descriptor, .descriptorCount = 1};
    TKPGATTLocalService service = {.identifier = 100, .uuid = "180D", .primary = true, .characteristics = &characteristic, .characteristicCount = 1};
    CHECK(server->publish(20, &service) == kTKPStatusSuccess);
    CHECK(server->publish(20, &service) == kTKPStatusInvalid);
    pump_until(&instance_published, 1);
    const char *uuids[] = {"180D"};
    CHECK(darwin_bluetooth.startAdvertising("Heartrate", uuids, 1) == kTKPStatusSuccess);
    pump_until(&instance_server_subscribed, 1);
    CHECK(instance_server_reads == 1 && instance_server_writes == 1);
    CHECK(darwin_bluetooth.maximumWriteLength(native_central) == 97);
    const char *targets[] = {native_central};
    CHECK(server->canNotify(targets, 1, 101, 98) == kTKPStatusInvalid);
    CHECK(server->canNotify(targets, 1, 101, 3) == kTKPStatusSuccess);
    CHECK(server->notify(21, native_central, 101, (const uint8_t[]){1,2,3}, 3) == kTKPStatusSuccess);
    CHECK(server->canNotify(targets, 1, 101, 3) == kTKPStatusNoMemory);
    CHECK(server->notify(21, native_central, 101, (const uint8_t[]){1,2,3}, 3) == kTKPStatusNoMemory);
    pump_until(&instance_notified, 1);
    CHECK(instance_capacity_events == 1);
    CHECK(server->canNotify(targets, 1, 101, 3) == kTKPStatusSuccess);
    CHECK(server->unpublish(22, 100) == kTKPStatusSuccess); pump_until(&instance_unpublished, 1);
    CHECK(server->notify(23, native_central, 101, NULL, 0) == kTKPStatusStale);
    server->setHandler(NULL);
    instance_server_test = false;
}

static unsigned channel_published, channel_unpublished, channel_opened;
static int channel_fd = -1;

static void l2cap_published(void *context, uint64_t token, uint16_t psm, TKPStatus status) {
    (void)context; CHECK(token == 31 && psm == 0x80 && status == kTKPStatusSuccess); channel_published++;
}
static void l2cap_unpublished(void *context, uint64_t token, uint16_t psm, TKPStatus status) {
    (void)context; CHECK(token == 32 && psm == 0x80 && status == kTKPStatusSuccess); channel_unpublished++;
}
static void l2cap_opened(void *context, uint64_t token, const char *peer, uint16_t psm, int fd, TKPStatus status) {
    (void)context;
    CHECK(psm == 0x80 && fd >= 0 && status == kTKPStatusSuccess);
    CHECK((token == 33 && !strcmp(peer, native_peer)) || (token == 0 && !strcmp(peer, native_central)));
    channel_fd = fd;
    channel_opened++;
}

static void test_l2cap(void) {
    const TKPL2CAPInterface *channel = darwin_bluetooth.l2cap;
    CHECK(channel && channel->size == sizeof *channel);
    TKPL2CAPHandler handler = {.size = sizeof handler, .published = l2cap_published,
        .unpublished = l2cap_unpublished, .opened = l2cap_opened};
    channel->setHandler(&handler);
    CHECK(channel->publish(31, true) == kTKPStatusSuccess);
    pump_until(&channel_published, 1);
    CHECK(channel->open(33, native_peer, 0x80) == kTKPStatusSuccess);
    pump_until(&channel_opened, 1);
    CHECK(write(channel_fd, "abc", 3) == 3);
    pump_until(&channel_sent, 1);
    char bytes[3];
    ssize_t length = -1;
    for (unsigned i = 0; i < 1000 && length < 0; i++) {
        timer_slot.callback(timer_slot.context);
        length = recv(channel_fd, bytes, sizeof bytes, MSG_DONTWAIT);
        if (length < 0) usleep(1000);
    }
    CHECK(length == 3 && !memcmp(bytes, "xyz", 3));
    close(channel_fd);
    pump_until(&channel_closed, 1);

    CFMutableDictionaryRef event = native_dictionary();
    CFDictionarySetValue(event, CFSTR("connection"), server_link);
    native_put_string(event, CFSTR("channel"), channel_incoming);
    native_put_integer(event, CFSTR("psm"), 0x80);
    mock_emit(mock_connection, 0, CFSTR("incomingChannel"), event, false);
    CFRelease(event);
    pump_until(&channel_opened, 2);
    close(channel_fd);
    pump_until(&channel_closed, 2);
    CHECK(channel->unpublish(32, 0x80) == kTKPStatusSuccess);
    pump_until(&channel_unpublished, 1);
    channel->setHandler(NULL);
}

static void test_native(void) {
    native_mode = true;
    client_link = CFSTR("00000000-0000-4000-8000-000000000001");
    server_link = CFSTR("00000000-0000-4000-8000-000000000002");
    TKPBluetoothHandler handler = {.size=sizeof handler, .stateChanged=state_changed, .deviceDiscovered=native_discovery_callback, .connected=native_connect_callback, .servicesDiscovered=native_services_callback, .characteristicsDiscovered=native_characteristics_callback, .valueUpdated=native_value_callback, .writeFinished=native_write_callback};
    unsigned expected = state_changes + 1;
    darwin_bluetooth.setHandler(&handler); pump_until(&state_changes, expected);
    CHECK(bluetooth_native && !mock_connection->legacyEndpoint);
    const char *services[] = {"180D"};
    CHECK(darwin_bluetooth.startScan(services, 1, true) == kTKPStatusSuccess); pump_until(&native_discovered, 1);
    darwin_bluetooth.stopScan();
    CHECK(darwin_bluetooth.connect(1,native_peer) == kTKPStatusSuccess); pump_until(&native_connected, 1);
    CHECK(darwin_bluetooth.maximumWriteLength(native_peer) == 244);
    CHECK(darwin_bluetooth.discoverServices(2,native_peer) == kTKPStatusSuccess); pump_until(&native_services, 1);
    CHECK(darwin_bluetooth.discoverCharacteristics(3,native_peer,"180D") == kTKPStatusSuccess); pump_until(&native_characteristics, 1);
    CHECK(darwin_bluetooth.read(4,native_peer,"2A37") == kTKPStatusSuccess); pump_until(&native_values, 1);
    CHECK(darwin_bluetooth.write(5,native_peer,"2A37",(const uint8_t[]){1,2,3},3,true) == kTKPStatusSuccess); pump_until(&native_writes, 1);
    CHECK(darwin_bluetooth.setNotifications(native_peer,"2A37",true) == kTKPStatusSuccess); pump_until(&native_values, 2);
    test_instances();
    TKPBluetoothServerHandler server = {.size=sizeof server,.read=native_read_callback,.write=native_server_write_callback,.subscriptionChanged=native_subscription_callback,.servicesPublished=native_published_callback};
    darwin_bluetooth.setServerHandler(&server);
    TKPGATTCharacteristic characteristic = {.uuid="2A37",.properties=kTKPGATTRead|kTKPGATTWrite|kTKPGATTNotify};
    TKPGATTService service = {.uuid="180D",.primary=true,.characteristics=&characteristic,.count=1};
    CHECK(darwin_bluetooth.publishServicesAsync(6,&service,1) == kTKPStatusSuccess); pump_until(&native_published_count, 1);
    CHECK(darwin_bluetooth.startAdvertising("Heartrate",services,1) == kTKPStatusSuccess); pump_until(&native_subscribed, 1);
    CHECK(native_read_count == 1 && native_write_count == 1);
    CHECK(darwin_bluetooth.notify("2A37",(const uint8_t[]){1,2,3},3) == kTKPStatusSuccess);
    dispatch_sync(mock_connection->queue, ^{});
    CHECK(native_responses == 2 && native_notify_count == 1);
    darwin_bluetooth.setServerHandler(NULL);
    test_instance_server();
    test_l2cap();
    darwin_bluetooth.setHandler(NULL);
    CHECK(!mock_connection && !timer_slot.active);
}
