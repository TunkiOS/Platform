/* The Darwin client's classic Bluetooth, over its actual XPC messages, against a scripted daemon. No radio or daemon is used. */
#include "TKP.h"
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <Block.h>
#include <xpc/xpc.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* The event loop */

struct __TKPTimer { void (*callback)(void *); bool active; };
struct __TKPWatch { void (*ready)(void *, int, TKPWatchEvents); int descriptor; TKPWatchEvents interests; bool active; };
static struct __TKPTimer timers[2];
static struct __TKPWatch watches[8];
static double clock_now;
static bool pumping;
static pthread_mutex_t loop_lock = PTHREAD_MUTEX_INITIALIZER;
static void (*posted[4096])(void *);
static size_t posted_count;

static double loop_time(void) { return clock_now; }
static TKPStatus loop_timer(double interval, bool repeats, void (*callback)(void *), void *context, TKPTimerRef *timer) {
    CHECK(interval == 0.05 && repeats && !context);
    struct __TKPTimer *slot = timers[0].active ? &timers[1] : &timers[0];
    CHECK(!slot->active);
    *slot = (struct __TKPTimer){callback, true};
    *timer = slot;
    return kTKPStatusSuccess;
}
static void loop_cancel(TKPTimerRef timer) { CHECK(timer->active); timer->active = false; }
static TKPStatus loop_watch(int descriptor, TKPWatchEvents interests, void (*ready)(void *, int, TKPWatchEvents), void *context, TKPWatchRef *watch) {
    CHECK(!context && interests);
    for (unsigned i = 0; i < 8; i++) if (!watches[i].active) {
        watches[i] = (struct __TKPWatch){ready, descriptor, interests, true};
        *watch = &watches[i];
        return kTKPStatusSuccess;
    }
    return kTKPStatusNoMemory;
}
static void loop_unwatch(TKPWatchRef watch) { CHECK(watch->active); watch->active = false; }
static TKPStatus loop_post(void (*function)(void *), void *context) {
    CHECK(!context);
    pthread_mutex_lock(&loop_lock);
    CHECK(posted_count < 4096);
    posted[posted_count++] = function;
    pthread_mutex_unlock(&loop_lock);
    return kTKPStatusSuccess;
}
static const TKPInterface loop = {.monotonicTime = loop_time, .timerCreate = loop_timer, .timerCancel = loop_cancel,
    .watchDescriptor = loop_watch, .unwatchDescriptor = loop_unwatch, .postCallback = loop_post};
static const TKPInterface *backend = &loop;
static bool darwin_started = true;

static void pump(void) {
    pumping = true;
    for (unsigned i = 0; i < 2; i++) if (timers[i].active) timers[i].callback(NULL);
    for (unsigned i = 0; i < 8; i++) {
        if (!watches[i].active) continue;
        struct pollfd entry = {.fd = watches[i].descriptor, .events = (short)((watches[i].interests & kTKPWatchReadable ? POLLIN : 0) | (watches[i].interests & kTKPWatchWritable ? POLLOUT : 0))};
        if (poll(&entry, 1, 0) == 1) watches[i].ready(NULL, watches[i].descriptor, entry.revents & POLLIN ? kTKPWatchReadable : kTKPWatchWritable);
    }
    pthread_mutex_lock(&loop_lock);
    while (posted_count) {
        void (*function)(void *) = posted[--posted_count];
        pthread_mutex_unlock(&loop_lock);
        function(NULL);
        pthread_mutex_lock(&loop_lock);
    }
    pthread_mutex_unlock(&loop_lock);
    pumping = false;
}
#define UNTIL(condition) do { for (unsigned turn = 0; turn < 3000 && !(condition); turn++) { pump(); usleep(1000); } CHECK(condition); } while (0)
/* Long enough for a message to go there and back. */
static void settle(void) { for (unsigned i = 0; i < 20; i++) { pump(); usleep(1000); } }

/* The daemon */

typedef struct Daemon { dispatch_queue_t queue; xpc_handler_t handler; bool classic; } Daemon;
typedef struct Request { struct Request *next; uint64_t id; CFStringRef name; CFTypeRef fields; } Request;
static Daemon *daemons[2], *classic_daemon;
static pthread_mutex_t daemon_lock = PTHREAD_MUTEX_INITIALIZER;
static Request *requests;
static unsigned sessions, cancels;
static _Atomic bool absent, silent, turned_off, has_controller = true;
/* What the daemon says of the next request, instead of doing it. */
static const char *_Atomic refusal;

static void daemon_request(Daemon *daemon, xpc_object_t message);
static void daemon_greet(Daemon *daemon);

static xpc_connection_t daemon_connect(const char *service, dispatch_queue_t queue, uint64_t flags) {
    CHECK(strcmp(service, "org.pureswift.bluetoothd") == 0 && flags == 0);
    Daemon *daemon = calloc(1, sizeof *daemon);
    daemon->queue = queue;
    daemons[daemons[0] ? 1 : 0] = daemon;
    sessions++;
    return (xpc_connection_t)daemon;
}
static void daemon_set_handler(xpc_connection_t connection, xpc_handler_t handler) { ((Daemon *)connection)->handler = Block_copy(handler); }
static void daemon_resume(xpc_connection_t connection) {
    Daemon *daemon = (Daemon *)connection;
    if (absent) dispatch_async(daemon->queue, ^{ daemon->handler((xpc_object_t)XPC_ERROR_CONNECTION_INVALID); });
}
static void daemon_send(xpc_connection_t connection, xpc_object_t message) {
    Daemon *daemon = (Daemon *)connection;
    if (absent) return;
    xpc_retain(message);
    dispatch_async(daemon->queue, ^{
        if (xpc_dictionary_get_string(message, "command")) daemon_greet(daemon);
        else if (xpc_dictionary_get_uint64(message, "cancel")) cancels++;
        else {
            if (!daemon->classic) { daemon->classic = true; classic_daemon = daemon; daemon_greet(daemon); }
            daemon_request(daemon, message);
        }
        xpc_release(message);
    });
}
static void daemon_cancel(xpc_connection_t connection) {
    Daemon *daemon = (Daemon *)connection;
    dispatch_async(daemon->queue, ^{ daemon->handler((xpc_object_t)XPC_ERROR_CONNECTION_INVALID); });
}
static void daemon_release(void *object) {
    for (unsigned i = 0; i < 2; i++) if (object == daemons[i] && object) {
        if (classic_daemon == object) classic_daemon = NULL;
        Block_release(daemons[i]->handler);
        free(daemons[i]);
        daemons[i] = NULL;
        return;
    }
    xpc_release((xpc_object_t)object);
}
static uid_t daemon_euid(void) { return 501; }

#define xpc_connection_create_mach_service daemon_connect
#define xpc_connection_set_event_handler daemon_set_handler
#define xpc_connection_resume daemon_resume
#define xpc_connection_send_message daemon_send
#define xpc_connection_cancel daemon_cancel
#define xpc_release daemon_release
#define geteuid daemon_euid
#include "../Darwin/bluetooth.inc"
#undef xpc_release

static const TKPBluetoothClassicInterface *classic;
static const char *headset = "AA:BB:CC:DD:EE:01";
static const char *channel_text = "00000000-0000-4000-8000-00000000000A", *prompt_text = "00000000-0000-4000-8000-0000000000AA";

static CFTypeRef number(int64_t value) { return CFNumberCreate(NULL, kCFNumberSInt64Type, &value); }

/* Sends an event, or with an ID a reply. `body` is what the case has, and is consumed. */
static void emit(Daemon *daemon, uint64_t id, CFStringRef name, CFTypeRef body, bool unnamed, bool failed) {
    CFMutableDictionaryRef payload = native_dictionary(), fields = native_dictionary();
    if (body && unnamed) CFDictionarySetValue(fields, CFSTR("_0"), body);
    CFDictionarySetValue(payload, name, body && !unnamed ? body : fields);
    CFDataRef data = CFPropertyListCreateData(NULL, failed ? body : payload, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    CHECK(data);
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_uint64(message, "version", 1);
    xpc_dictionary_set_uint64(message, "request", id);
    xpc_dictionary_set_bool(message, "event", !id);
    xpc_dictionary_set_bool(message, "failed", failed);
    xpc_dictionary_set_data(message, "payload", CFDataGetBytePtr(data), (size_t)CFDataGetLength(data));
    daemon->handler(message);
    xpc_release(message); CFRelease(data); CFRelease(payload); CFRelease(fields);
    if (body) CFRelease(body);
}
static void fail(Daemon *daemon, uint64_t id, const char *text) {
    CFMutableDictionaryRef error = native_dictionary();
    native_put_string(error, CFSTR("domain"), "host");
    native_put_integer(error, CFSTR("code"), 1);
    native_put_string(error, CFSTR("message"), text);
    emit(daemon, id, CFSTR("error"), error, false, true);
}
/* From the test: on the connection's queue, as XPC would. */
static void tell(CFStringRef name, CFTypeRef body, bool unnamed) {
    Daemon *daemon = classic_daemon;
    dispatch_sync(daemon->queue, ^{ emit(daemon, 0, name, body, unnamed, false); });
}

static CFMutableDictionaryRef device_value(bool paired, bool connected, bool complete) {
    CFMutableDictionaryRef device = native_dictionary();
    native_put_string(device, CFSTR("peer"), headset);
    const void *service = CFSTR("1101");
    CFArrayRef services = CFArrayCreate(NULL, &service, complete ? 1 : 0, &kCFTypeArrayCallBacks);
    CFDictionarySetValue(device, CFSTR("services"), services); CFRelease(services);
    CFDictionarySetValue(device, CFSTR("paired"), paired ? kCFBooleanTrue : kCFBooleanFalse);
    CFDictionarySetValue(device, CFSTR("connected"), connected ? kCFBooleanTrue : kCFBooleanFalse);
    if (complete) {
        native_put_string(device, CFSTR("name"), "Headset");
        native_put_integer(device, CFSTR("deviceClass"), 0x240404);
        native_put_integer(device, CFSTR("rssi"), -40);
    }
    return device;
}
static CFMutableDictionaryRef channel_value(const char *identifier, const char *transport, int64_t channel, int64_t incoming, int64_t outgoing) {
    CFMutableDictionaryRef value = native_dictionary();
    native_put_string(value, CFSTR("identifier"), identifier);
    native_put_string(value, CFSTR("peer"), headset);
    native_put_string(value, CFSTR("transport"), transport);
    native_put_integer(value, CFSTR("number"), channel);
    native_put_integer(value, CFSTR("incomingMTU"), incoming);
    native_put_integer(value, CFSTR("outgoingMTU"), outgoing);
    return value;
}

static void daemon_greet(Daemon *daemon) {
    CFMutableDictionaryRef adapter = native_dictionary();
    native_put_string(adapter, CFSTR("address"), "00:01:02:03:04:05");
    emit(daemon, 0, CFSTR("adapter"), NULL, false, false);
    emit(daemon, 0, CFSTR("adapter"), adapter, true, false);
}
/* Answers what the client waits for, and keeps the rest for the test. */
static void daemon_request(Daemon *daemon, xpc_object_t message) {
    uint64_t id = xpc_dictionary_get_uint64(message, "request");
    size_t length = 0;
    const void *bytes = xpc_dictionary_get_data(message, "payload", &length);
    CFDataRef data = CFDataCreate(NULL, bytes, (CFIndex)length);
    CFDictionaryRef payload = CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL);
    CFRelease(data);
    CHECK(id && xpc_dictionary_get_uint64(message, "version") == 1 && payload && CFDictionaryGetCount(payload) == 1);
    const void *name, *fields;
    CFDictionaryGetKeysAndValues(payload, &name, &fields);
    Request *request = calloc(1, sizeof *request);
    *request = (Request){NULL, id, CFRetain(name), CFRetain(fields)};
    CFRelease(payload);
    pthread_mutex_lock(&daemon_lock);
    Request **slot = &requests;
    while (*slot) slot = &(*slot)->next;
    *slot = request;
    const char *refused = refusal;
    pthread_mutex_unlock(&daemon_lock);
    if (silent) return;
    static const char *const kept[] = {"connectClassic", "pairClassic", "findClassicRecords", "publishClassicRecord", "openClassicChannel", "listenClassicChannel", "receiveClassicChannel"};
    for (size_t i = 0; i < sizeof kept / sizeof *kept; i++) {
        CFStringRef text = native_string(kept[i]);
        bool same = CFEqual(name, text);
        CFRelease(text);
        if (same) return;
    }
    if (refused) { fail(daemon, id, refused); return; }
    if (CFEqual(name, CFSTR("classicController"))) {
        if (turned_off) { fail(daemon, id, "unavailable"); return; }
        CFMutableDictionaryRef value = has_controller ? native_dictionary() : NULL;
        if (value) {
            native_put_string(value, CFSTR("address"), "00:01:02:03:04:05");
            native_put_string(value, CFSTR("name"), "Computer");
            native_put_integer(value, CFSTR("deviceClass"), 0x100);
            CFDictionarySetValue(value, CFSTR("discoverable"), kCFBooleanTrue);
            CFDictionarySetValue(value, CFSTR("connectable"), kCFBooleanTrue);
        }
        emit(daemon, id, CFSTR("classicController"), value, true, false);
    } else if (CFEqual(name, CFSTR("listAdapters"))) {
        CFMutableArrayRef adapters = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (unsigned i = 0; i < 2 && has_controller; i++) {
            CFMutableDictionaryRef adapter = native_dictionary();
            /* The first was unplugged. */
            native_put_string(adapter, CFSTR("identifier"), i ? "00:01:02:03:04:05/public" : "00:01:02:03:04:04/public");
            CFDictionarySetValue(adapter, CFSTR("available"), i ? kCFBooleanTrue : kCFBooleanFalse);
            CFDictionarySetValue(adapter, CFSTR("enabled"), i && !turned_off ? kCFBooleanTrue : kCFBooleanFalse);
            CFArrayAppendValue(adapters, adapter); CFRelease(adapter);
        }
        emit(daemon, id, CFSTR("adapters"), adapters, true, false);
    } else if (CFEqual(name, CFSTR("setAdapterEnabled"))) {
        CHECK(CFEqual(native_get(fields, CFSTR("identifier")), CFSTR("00:01:02:03:04:05/public")));
        turned_off = native_get(fields, CFSTR("enabled")) == kCFBooleanFalse;
        emit(daemon, id, CFSTR("success"), NULL, false, false);
    } else if (CFEqual(name, CFSTR("listClassicDevices"))) {
        CFMutableArrayRef devices = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (unsigned i = 0; i < 2; i++) { CFTypeRef device = device_value(true, false, i == 0); CFArrayAppendValue(devices, device); CFRelease(device); }
        emit(daemon, id, CFSTR("classicDevices"), devices, true, false);
    } else emit(daemon, id, CFSTR("success"), NULL, false, false);
}

/* Takes a request that the client made, or returns null if there is none. */
static Request *look(CFStringRef name) {
    pthread_mutex_lock(&daemon_lock);
    Request **slot = &requests;
    while (*slot && !CFEqual((*slot)->name, name)) slot = &(*slot)->next;
    Request *request = *slot;
    if (request) *slot = request->next;
    pthread_mutex_unlock(&daemon_lock);
    return request;
}
static Request *expect(CFStringRef name, int line) {
    for (unsigned turn = 0; turn < 3000; turn++) {
        Request *request = look(name);
        if (request) return request;
        pump(); usleep(1000);
    }
    fprintf(stderr, "FAIL line %d: no request\n", line);
    exit(1);
}
#define EXPECT(name) expect(CFSTR(name), __LINE__)
static void done(Request *request) { CFRelease(request->name); CFRelease(request->fields); free(request); }
/* `body` is consumed. */
static void answer(Request *request, CFStringRef name, CFTypeRef body) {
    Daemon *daemon = classic_daemon;
    uint64_t id = request->id;
    dispatch_sync(daemon->queue, ^{ emit(daemon, id, name, body, true, false); });
    done(request);
}
static void refuse(Request *request, const char *text) {
    Daemon *daemon = classic_daemon;
    uint64_t id = request->id;
    dispatch_sync(daemon->queue, ^{ fail(daemon, id, text); });
    done(request);
}
static bool has(Request *request, CFStringRef key, CFTypeRef value) { CFTypeRef found = native_get(request->fields, key); return value ? found && CFEqual(found, value) : !found; }
static bool has_number(Request *request, CFStringRef key, int64_t value) { return native_integer(native_get(request->fields, key), INT64_MIN) == value; }
static void forget(void) {
    pthread_mutex_lock(&daemon_lock);
    while (requests) { Request *next = requests->next; done(requests); requests = next; }
    pthread_mutex_unlock(&daemon_lock);
}

/* The handler */

static unsigned controllers, changes, removals, finds, finishes, connections, pairings, asked, ended, lookups, publications, listens, channels;
static TKPStatus last;
static bool last_connected, replaces, stops;
static uint64_t last_token, last_pairing, last_record;
static uint32_t last_passkey;
static char last_pin[17];
static TKPBluetoothPairingKind last_kind;
static TKPBluetoothChannel channel;

static void controller_changed(void *context) { CHECK(pumping && context == &loop); controllers++; }
static void check_device(const TKPBluetoothDevice *device) {
    CHECK(device->size == sizeof *device && strcmp(device->address, headset) == 0);
    if (device->name) CHECK(strcmp(device->name, "Headset") == 0 && device->deviceClass == 0x240404 && device->rssiKnown && device->rssi == -40 && device->serviceCount == 1 && strcmp(device->services[0], "1101") == 0);
    else CHECK(!device->deviceClass && !device->rssiKnown && !device->serviceCount);
}
static void device_changed(void *context, const TKPBluetoothDevice *device) { (void)context; CHECK(pumping); check_device(device); last_connected = device->connected; changes++; }
static void device_removed(void *context, const char *device) { (void)context; CHECK(pumping && strcmp(device, headset) == 0); removals++; }
static void device_found(void *context, const TKPBluetoothDevice *device) { (void)context; CHECK(pumping); check_device(device); finds++; }
static void inquiry_finished(void *context, TKPStatus status) { (void)context; CHECK(pumping); last = status; finishes++; }
static void set_handler(void);
static void connected(void *context, uint64_t token, const char *device, TKPStatus status) {
    (void)context; CHECK(pumping && strcasecmp(device, headset) == 0);
    last = status; last_token = token; connections++;
    if (stops) classic->setHandler(NULL);
    if (replaces) set_handler();
}
static void paired(void *context, uint64_t token, const char *device, TKPStatus status) { (void)context; CHECK(pumping && token == 10 && strcmp(device, headset) == 0); last = status; pairings++; }
static void pairing_requested(void *context, uint64_t pairing, const char *device, TKPBluetoothPairingKind kind, uint32_t passkey, const char *pin) {
    (void)context; CHECK(pumping && strcmp(device, headset) == 0);
    last_pairing = pairing; last_kind = kind; last_passkey = passkey;
    snprintf(last_pin, sizeof last_pin, "%s", pin ? pin : "");
    asked++;
}
static void pairing_ended(void *context, uint64_t pairing) { (void)context; CHECK(pumping && pairing == last_pairing); ended++; }
static void records_found(void *context, uint64_t token, const char *device, const TKPBluetoothServiceRecord *records, size_t count, TKPStatus status) {
    (void)context; CHECK(pumping && token == 40 && strcmp(device, headset) == 0);
    if (status == kTKPStatusSuccess) CHECK(count == 2 && records[0].length == 2 && records[1].length == 5 && memcmp(records[1].bytes, "\x35\x03\x09\x00\x01", 5) == 0);
    else CHECK(!count);
    last = status; lookups++;
}
static void record_published(void *context, uint64_t token, uint64_t record, TKPStatus status) { (void)context; CHECK(pumping && token == 30); last_record = record; last = status; publications++; }
static uint16_t last_number;
static void listening(void *context, uint64_t token, TKPBluetoothProtocol protocol, uint16_t chosen, TKPStatus status) {
    (void)context; CHECK(pumping && token == 50 && protocol == kTKPBluetoothProtocolL2CAP); last_number = chosen; last = status; listens++;
}
static void channel_opened(void *context, const TKPBluetoothChannel *opened) {
    (void)context; CHECK(pumping && opened->size == sizeof *opened && strcmp(opened->device, headset) == 0 && (opened->fd >= 0) == (opened->status == kTKPStatusSuccess));
    channel = *opened; channel.device = NULL; channels++;
}
static TKPBluetoothClassicHandler handler = {.size = sizeof handler, .context = (void *)&loop, .controllerChanged = controller_changed, .deviceChanged = device_changed,
    .deviceRemoved = device_removed, .deviceFound = device_found, .inquiryFinished = inquiry_finished, .connected = connected, .paired = paired,
    .pairingRequested = pairing_requested, .pairingEnded = pairing_ended, .recordsFound = records_found, .recordPublished = record_published,
    .listening = listening, .channelOpened = channel_opened};
static void set_handler(void) { classic->setHandler(&handler); }

static unsigned visits;
static void visit_controller(void *context, const TKPBluetoothController *controller) {
    CHECK(context == &visits && controller->size == sizeof *controller && strcmp(controller->address, "00:01:02:03:04:05") == 0 && controller->powered == !turned_off);
    if (controller->powered) CHECK(strcmp(controller->name, "Computer") == 0 && controller->deviceClass == 0x100 && controller->discoverable);
    else CHECK(!*controller->name && !controller->deviceClass && !controller->discoverable);
    visits++;
}
static void visit_device(void *context, const TKPBluetoothDevice *device) { CHECK(context == &visits && device->paired && !device->connected); check_device(device); visits++; }

static void test_controller(void) {
    /* Answered without a handler, and before the loop has run. */
    CHECK(classic->controller(NULL, NULL) == kTKPStatusInvalid);
    CHECK(classic->controller(visit_controller, &visits) == kTKPStatusSuccess && visits == 1);
    CHECK(!look(CFSTR("setClassicCallback")));
    set_handler();
    done(EXPECT("setClassicCallback"));
    UNTIL(controllers == 1);
    tell(CFSTR("classicControllerChanged"), NULL, true);
    UNTIL(controllers == 2);
    CHECK(sessions == 1);

    CHECK(classic->setDiscoverable(true) == kTKPStatusSuccess);
    Request *request = EXPECT("setClassicDiscoverable");
    CHECK(has(request, CFSTR("enabled"), kCFBooleanTrue)); done(request);
    CHECK(classic->setName("Desk") == kTKPStatusSuccess && classic->setName(NULL) == kTKPStatusInvalid);
    request = EXPECT("setLocalName");
    CHECK(has(request, CFSTR("name"), CFSTR("Desk"))); done(request);
    refusal = "unauthorized";
    CHECK(classic->setDiscoverable(true) == kTKPStatusPermissionDenied);
    refusal = NULL;

    CHECK(classic->setPowered(true) == kTKPStatusSuccess && !turned_off);
    CHECK(!look(CFSTR("setAdapterEnabled")));
    CHECK(classic->setPowered(false) == kTKPStatusSuccess && turned_off);
    CHECK(classic->setPowered(false) == kTKPStatusSuccess);
    CHECK(classic->controller(visit_controller, &visits) == kTKPStatusSuccess && visits == 2);
    CHECK(classic->setPowered(true) == kTKPStatusSuccess && !turned_off);
    has_controller = false;
    CHECK(classic->controller(visit_controller, &visits) == kTKPStatusUnavailable && visits == 2);
    CHECK(classic->setPowered(true) == kTKPStatusUnavailable);
    has_controller = true;
}

static void test_devices(void) {
    visits = 0;
    CHECK(classic->devices(visit_device, &visits) == kTKPStatusSuccess && visits == 2);
    CHECK(classic->startInquiry() == kTKPStatusSuccess);
    tell(CFSTR("classicDeviceFound"), device_value(false, false, true), true);
    tell(CFSTR("classicDeviceFound"), device_value(false, false, false), true);
    UNTIL(finds == 2);
    tell(CFSTR("classicInquiryFinished"), NULL, false);
    UNTIL(finishes == 1);
    CHECK(last == kTKPStatusSuccess);
    forget();
    classic->stopInquiry();
    CHECK(!look(CFSTR("stopClassicInquiry")));
    CHECK(classic->startInquiry() == kTKPStatusSuccess);
    classic->stopInquiry();
    done(EXPECT("stopClassicInquiry"));

    CHECK(classic->connect(20, "aa:bb:cc:dd:ee:01") == kTKPStatusSuccess);
    CHECK(classic->connect(20, headset) == kTKPStatusInvalid && classic->connect(21, "nowhere") == kTKPStatusInvalid && classic->connect(21, NULL) == kTKPStatusInvalid);
    Request *request = EXPECT("connectClassic");
    CHECK(has(request, CFSTR("peer"), CFSTR("AA:BB:CC:DD:EE:01")));
    tell(CFSTR("classicDeviceChanged"), device_value(false, true, true), true);
    answer(request, CFSTR("success"), NULL);
    UNTIL(connections == 1);
    CHECK(changes == 1 && last_connected && last == kTKPStatusSuccess && last_token == 20);
    CHECK(classic->disconnect(headset) == kTKPStatusSuccess);
    done(EXPECT("disconnectClassic"));
    CHECK(classic->connect(20, headset) == kTKPStatusSuccess);
    refuse(EXPECT("connectClassic"), "timedOut");
    UNTIL(connections == 2);
    CHECK(last == kTKPStatusUnavailable);

    /* One that takes too long is cancelled. */
    CHECK(classic->connect(20, headset) == kTKPStatusSuccess);
    request = EXPECT("connectClassic");
    clock_now += 46;
    UNTIL(connections == 3);
    answer(request, CFSTR("success"), NULL);
    settle();
    CHECK(connections == 3 && cancels == 1);

    CHECK(classic->unpair(headset) == kTKPStatusSuccess);
    done(EXPECT("unpairClassic"));
    CFMutableDictionaryRef removed = native_dictionary();
    native_put_string(removed, CFSTR("peer"), headset);
    tell(CFSTR("classicDeviceRemoved"), removed, false);
    UNTIL(removals == 1);
}

static void prompt(const char *kind, int64_t shown, const char *pin) {
    CFMutableDictionaryRef value = native_dictionary();
    native_put_string(value, CFSTR("transaction"), prompt_text);
    native_put_string(value, CFSTR("peer"), headset);
    native_put_string(value, CFSTR("kind"), kind);
    if (shown >= 0) native_put_integer(value, CFSTR("number"), shown);
    if (pin) native_put_string(value, CFSTR("pin"), pin);
    unsigned before = asked;
    tell(CFSTR("classicPairingPrompt"), value, false);
    if (handler.pairingRequested) UNTIL(asked == before + 1);
}
static void expect_answer(bool accepted, CFTypeRef pin, int64_t passkey) {
    Request *request = EXPECT("classicPairingAnswer");
    CHECK(has(request, CFSTR("transaction"), CFSTR("00000000-0000-4000-8000-0000000000AA")) && has(request, CFSTR("accepted"), accepted ? kCFBooleanTrue : kCFBooleanFalse));
    CHECK(has(request, CFSTR("pin"), pin) && (passkey < 0 ? has(request, CFSTR("passkey"), NULL) : has_number(request, CFSTR("passkey"), passkey)));
    done(request);
}
static void test_pairing(void) {
    CHECK(classic->pair(10, headset) == kTKPStatusSuccess);
    Request *request = EXPECT("pairClassic");
    CHECK(has_number(request, CFSTR("io"), 4) && has(request, CFSTR("authenticated"), kCFBooleanFalse));
    prompt("pin", -1, NULL);
    CHECK(last_kind == kTKPBluetoothPairingPIN && !last_passkey && !*last_pin);
    CHECK(classic->replyPairing(last_pairing, true, NULL, 0) == kTKPStatusInvalid && classic->replyPairing(last_pairing, true, "12345678901234567", 0) == kTKPStatusInvalid);
    CHECK(classic->replyPairing(last_pairing, true, "0000", 7) == kTKPStatusSuccess);
    expect_answer(true, CFSTR("0000"), -1);
    CHECK(classic->replyPairing(last_pairing, true, "0000", 0) == kTKPStatusInvalid);
    prompt("passkey", -1, NULL);
    CHECK(last_kind == kTKPBluetoothPairingPasskey && classic->replyPairing(last_pairing, true, NULL, 1000000) == kTKPStatusInvalid);
    CHECK(classic->replyPairing(last_pairing, true, NULL, 0) == kTKPStatusSuccess);
    expect_answer(true, NULL, 0);
    prompt("confirm", 123456, NULL);
    CHECK(last_kind == kTKPBluetoothPairingConfirm && last_passkey == 123456 && classic->replyPairing(last_pairing, true, NULL, 123456) == kTKPStatusSuccess);
    expect_answer(true, NULL, -1);
    prompt("authorize", -1, NULL);
    CHECK(last_kind == kTKPBluetoothPairingAuthorize && classic->replyPairing(last_pairing, false, NULL, 0) == kTKPStatusSuccess);
    expect_answer(false, NULL, -1);
    prompt("displayPasskey", 42, NULL);
    CHECK(last_kind == kTKPBluetoothPairingDisplayPasskey && last_passkey == 42 && classic->replyPairing(last_pairing, true, NULL, 0) == kTKPStatusInvalid);
    expect_answer(true, NULL, -1);
    prompt("displayPIN", -1, "4711");
    CHECK(last_kind == kTKPBluetoothPairingDisplayPIN && strcmp(last_pin, "4711") == 0);
    expect_answer(true, NULL, -1);

    /* Withdrawn by the daemon, and not answered in time. */
    prompt("confirm", 1, NULL);
    CFMutableDictionaryRef over = native_dictionary();
    native_put_string(over, CFSTR("transaction"), prompt_text);
    tell(CFSTR("classicPairingEnded"), over, false);
    UNTIL(ended == 1);
    CHECK(classic->replyPairing(last_pairing, true, NULL, 0) == kTKPStatusInvalid);
    prompt("confirm", 2, NULL);
    clock_now += 31;
    UNTIL(ended == 2);
    expect_answer(false, NULL, -1);
    /* Nobody to ask. */
    handler.pairingRequested = NULL;
    set_handler();
    prompt("authorize", -1, NULL);
    expect_answer(false, NULL, -1);
    handler.pairingRequested = pairing_requested;
    set_handler();
    /* That was another handler's pairing. */
    refuse(request, "unauthorized");
    settle();
    CHECK(pairings == 0);
    CHECK(classic->pair(10, headset) == kTKPStatusSuccess);
    request = EXPECT("pairClassic");
    CHECK(classic->cancelPairing(headset) == kTKPStatusSuccess);
    done(EXPECT("cancelClassicPairing"));
    refuse(request, "cancelled");
    UNTIL(pairings == 1);
    CHECK(last == kTKPStatusUnavailable);
}

static void test_records(void) {
    CHECK(classic->findRecords(40, headset, "1101") == kTKPStatusSuccess);
    Request *request = EXPECT("findClassicRecords");
    CHECK(has(request, CFSTR("service"), CFSTR("1101")));
    CFMutableArrayRef records = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    CFDataRef first = CFDataCreate(NULL, (const uint8_t *)"\x35\x00", 2), second = CFDataCreate(NULL, (const uint8_t *)"\x35\x03\x09\x00\x01", 5);
    CFArrayAppendValue(records, first); CFArrayAppendValue(records, second);
    CFRelease(first); CFRelease(second);
    answer(request, CFSTR("classicRecords"), records);
    UNTIL(lookups == 1);
    CHECK(last == kTKPStatusSuccess && classic->findRecords(40, headset, NULL) == kTKPStatusSuccess);
    request = EXPECT("findClassicRecords");
    CHECK(has(request, CFSTR("service"), NULL));
    refuse(request, "invalidParameter");
    UNTIL(lookups == 2);
    CHECK(last == kTKPStatusInvalid);

    TKPBluetoothServiceRecord record = {(const uint8_t *)"\x35\x03\x09\x00\x01", 5}, empty = {NULL, 0};
    CHECK(classic->publishRecord(30, &empty) == kTKPStatusInvalid && classic->publishRecord(30, &record) == kTKPStatusSuccess);
    request = EXPECT("publishClassicRecord");
    CHECK(CFDataGetLength(native_get(request->fields, CFSTR("record"))) == 5);
    answer(request, CFSTR("classicRecord"), number(0x10001));
    UNTIL(publications == 1);
    CHECK(last == kTKPStatusSuccess && last_record == 0x10001 && classic->unpublishRecord(last_record) == kTKPStatusSuccess);
    request = EXPECT("unpublishClassicRecord");
    CHECK(has_number(request, CFSTR("record"), 0x10001)); done(request);
    CHECK(classic->unpublishRecord(0) == kTKPStatusInvalid);
}

static ssize_t receive(int fd, void *bytes, size_t length) {
    for (unsigned i = 0; i < 1000; i++) {
        ssize_t count = recv(fd, bytes, length, MSG_DONTWAIT);
        if (count >= 0 || errno != EAGAIN) return count;
        pump(); usleep(1000);
    }
    errno = EAGAIN;
    return -1;
}
static void expect_sent(const char *text, size_t length) {
    Request *request = EXPECT("sendClassicChannel");
    CFDataRef data = native_get(request->fields, CFSTR("data"));
    CHECK(data && (size_t)CFDataGetLength(data) == length && memcmp(CFDataGetBytePtr(data), text, length) == 0);
    done(request);
}
static void give(const void *bytes, size_t length) {
    answer(EXPECT("receiveClassicChannel"), CFSTR("data"), CFDataCreate(NULL, bytes, (CFIndex)length));
}

static void test_streams(void) {
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 0, NULL, true) == kTKPStatusInvalid);
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 31, NULL, true) == kTKPStatusInvalid);
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolL2CAP, 0x1002, NULL, true) == kTKPStatusInvalid);
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolL2CAP, 0, "1101", true) == kTKPStatusInvalid);
    CHECK(classic->openChannel(60, headset, 3, 1, NULL, true) == kTKPStatusInvalid);
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 0, "1101", true) == kTKPStatusSuccess);
    Request *request = EXPECT("openClassicChannel");
    CHECK(has(request, CFSTR("transport"), CFSTR("rfcomm")) && has_number(request, CFSTR("number"), 0) && has(request, CFSTR("service"), CFSTR("1101")) && has(request, CFSTR("secure"), kCFBooleanTrue));
    answer(request, CFSTR("classicChannel"), channel_value(channel_text, "rfcomm", 4, 990, 667));
    UNTIL(channels == 1);
    CHECK(channel.request == 60 && channel.protocol == kTKPBluetoothProtocolRFCOMM && channel.number == 4 && channel.incomingMTU == 990 && channel.outgoingMTU == 667);
    char bytes[16];
    CHECK(write(channel.fd, "hello", 5) == 5);
    expect_sent("hello", 5);
    give("abc", 3);
    CHECK(receive(channel.fd, bytes, sizeof bytes) == 3 && memcmp(bytes, "abc", 3) == 0);

    /* The device can't outrun a program that doesn't read. */
    static char block[60000], copy[60000];
    size_t given = 0, taken = 0;
    for (size_t i = 0; i < sizeof block; i++) block[i] = (char)(i * 7);
    Request *next;
    while (given < 100) {
        next = NULL;
        for (unsigned turn = 0; turn < 50 && !next; turn++) { next = look(CFSTR("receiveClassicChannel")); pump(); usleep(1000); }
        if (!next) break;
        answer(next, CFSTR("data"), CFDataCreate(NULL, (const uint8_t *)block, sizeof block));
        given++;
    }
    CHECK(given && given < 100);
    while (taken < given * sizeof block) {
        ssize_t count = receive(channel.fd, copy, sizeof copy);
        CHECK(count > 0);
        for (ssize_t i = 0; i < count; i++, taken++) CHECK(copy[i] == block[taken % sizeof block]);
    }

    /* What is written last goes out before the channel is closed, also while the device sends. */
    request = EXPECT("receiveClassicChannel");
    CHECK(write(channel.fd, "last", 4) == 4);
    close(channel.fd);
    answer(request, CFSTR("data"), CFDataCreate(NULL, (const uint8_t *)"lost", 4));
    expect_sent("last", 4);
    request = EXPECT("closeClassicChannel");
    CHECK(has(request, CFSTR("channel"), CFSTR("00000000-0000-4000-8000-00000000000A"))); done(request);
    CHECK(!classic_streams);

    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 5, NULL, false) == kTKPStatusSuccess);
    refuse(EXPECT("openClassicChannel"), "disconnected");
    UNTIL(channels == 2);
    CHECK(channel.status == kTKPStatusUnavailable && channel.fd == -1 && channel.number == 5);
}

static void test_packets(void) {
    CHECK(classic->listen(50, kTKPBluetoothProtocolL2CAP, 2, true) == kTKPStatusInvalid && classic->listen(50, kTKPBluetoothProtocolL2CAP, 0, true) == kTKPStatusSuccess);
    Request *request = EXPECT("listenClassicChannel");
    CHECK(has(request, CFSTR("transport"), CFSTR("l2cap")) && has_number(request, CFSTR("number"), 0));
    answer(request, CFSTR("classicChannelNumber"), number(0x1001));
    UNTIL(listens == 1);
    CHECK(last == kTKPStatusSuccess && last_number == 0x1001);
    tell(CFSTR("classicChannelOpened"), channel_value(channel_text, "l2cap", 0x1001, 65535, 48), true);
    UNTIL(channels == 3);
    CHECK(!channel.request && channel.protocol == kTKPBluetoothProtocolL2CAP && channel.number == 0x1001 && channel.incomingMTU == 65535 && channel.outgoingMTU == 48);

    /* Each packet stays one. */
    static char packet[65535], copy[65536];
    CHECK(send(channel.fd, "one", 3, 0) == 3 && send(channel.fd, packet, 48, 0) == 48 && send(channel.fd, "", 0, 0) == 0);
    CHECK(send(channel.fd, packet, 49, 0) == -1 && errno == EMSGSIZE);
    expect_sent("one", 3);
    expect_sent(packet, 48);
    expect_sent("", 0);
    packet[65534] = 9;
    give(packet, sizeof packet);
    give("", 0);
    give("two", 3);
    CHECK(receive(channel.fd, copy, sizeof copy) == sizeof packet && copy[65534] == 9);
    CHECK(receive(channel.fd, copy, sizeof copy) == 3 && memcmp(copy, "two", 3) == 0);
    /* More than the socket holds waits for the reader. */
    for (unsigned i = 0; i < 6; i++) {
        packet[0] = (char)i;
        if (i == 5) CHECK(receive(channel.fd, copy, sizeof copy) == sizeof packet && copy[0] == 0);
        Request *next = NULL;
        for (unsigned turn = 0; turn < 100 && !next; turn++) { next = look(CFSTR("receiveClassicChannel")); pump(); usleep(1000); }
        if (!next) { CHECK(i > 1); for (unsigned j = 0; j < i; j++) CHECK(receive(channel.fd, copy, sizeof copy) == sizeof packet && copy[0] == (char)j); break; }
        answer(next, CFSTR("data"), CFDataCreate(NULL, (const uint8_t *)packet, sizeof packet));
        CHECK(i < 5);
    }

    /* The device closes: what came before is read first, then that it is over. */
    give("end", 3);
    refuse(EXPECT("receiveClassicChannel"), "disconnected");
    UNTIL(!classic_streams);
    CHECK(receive(channel.fd, copy, sizeof copy) == 3);
    CHECK(receive(channel.fd, copy, sizeof copy) == -1 && errno == ECONNRESET);
    close(channel.fd);
    done(EXPECT("closeClassicChannel"));

    /* The program closes. */
    tell(CFSTR("classicChannelOpened"), channel_value(channel_text, "l2cap", 0x1001, 672, 672), true);
    UNTIL(channels == 4);
    CHECK(send(channel.fd, "bye", 3, 0) == 3);
    request = EXPECT("receiveClassicChannel");
    close(channel.fd);
    answer(request, CFSTR("data"), CFDataCreate(NULL, (const uint8_t *)"lost", 4));
    expect_sent("bye", 3);
    done(EXPECT("closeClassicChannel"));

    /* Nobody takes channels. */
    handler.channelOpened = NULL;
    set_handler();
    tell(CFSTR("classicChannelOpened"), channel_value(channel_text, "l2cap", 0x1001, 672, 672), true);
    done(EXPECT("closeClassicChannel"));
    handler.channelOpened = channel_opened;
    set_handler();
    CHECK(classic->stopListening(kTKPBluetoothProtocolL2CAP, 0x1001) == kTKPStatusSuccess);
    request = EXPECT("unlistenClassicChannel");
    CHECK(has_number(request, CFSTR("number"), 0x1001)); done(request);
}

static void test_late_results(void) {
    /* What a request made for a handler that is gone is given back. */
    TKPBluetoothServiceRecord record = {(const uint8_t *)"\x35\x00", 2};
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 4, NULL, false) == kTKPStatusSuccess);
    CHECK(classic->publishRecord(30, &record) == kTKPStatusSuccess && classic->listen(50, kTKPBluetoothProtocolL2CAP, 0, false) == kTKPStatusSuccess);
    Request *open = EXPECT("openClassicChannel"), *publish = EXPECT("publishClassicRecord"), *listen = EXPECT("listenClassicChannel");
    unsigned before = channels;
    set_handler();
    answer(open, CFSTR("classicChannel"), channel_value(channel_text, "rfcomm", 4, 990, 990));
    answer(publish, CFSTR("classicRecord"), number(7));
    answer(listen, CFSTR("classicChannelNumber"), number(0x1003));
    done(EXPECT("closeClassicChannel"));
    Request *request = EXPECT("unpublishClassicRecord");
    CHECK(has_number(request, CFSTR("record"), 7)); done(request);
    request = EXPECT("unlistenClassicChannel");
    CHECK(has_number(request, CFSTR("number"), 0x1003) && has(request, CFSTR("transport"), CFSTR("l2cap"))); done(request);
    settle();
    CHECK(channels == before && publications == 1 && listens == 1 && !classic_requests);

    /* A handler that is replaced in a callback loses none of the events that wait. */
    CHECK(classic->connect(20, headset) == kTKPStatusSuccess);
    request = EXPECT("connectClassic");
    unsigned finds_before = finds;
    replaces = true;
    Daemon *daemon = classic_daemon;
    dispatch_sync(daemon->queue, ^{
        emit(daemon, request->id, CFSTR("success"), NULL, false, false);
        emit(daemon, 0, CFSTR("classicDeviceFound"), device_value(false, false, true), true, false);
    });
    done(request);
    UNTIL(finds == finds_before + 1);
    replaces = false;
}

static void test_loss(void) {
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 4, NULL, false) == kTKPStatusSuccess);
    unsigned opened = channels;
    answer(EXPECT("openClassicChannel"), CFSTR("classicChannel"), channel_value(channel_text, "rfcomm", 4, 990, 990));
    UNTIL(channels == opened + 1);
    CHECK(classic->startInquiry() == kTKPStatusSuccess && classic->connect(20, headset) == kTKPStatusSuccess);
    prompt("confirm", 1, NULL);
    unsigned connected_before = connections, finished = finishes, over = ended, told = controllers, before = sessions;
    Daemon *daemon = classic_daemon;
    dispatch_sync(daemon->queue, ^{ daemon->handler((xpc_object_t)XPC_ERROR_CONNECTION_INTERRUPTED); });
    /* Refused until the loop has told of the loss. */
    CHECK(classic->startInquiry() == kTKPStatusUnavailable);
    UNTIL(controllers == told + 1);
    CHECK(connections == connected_before + 1 && last == kTKPStatusUnavailable && finishes == finished + 1 && ended == over + 1);
    char byte;
    CHECK(receive(channel.fd, &byte, 1) == 0);
    close(channel.fd);
    CHECK(classic->controller(visit_controller, &visits) == kTKPStatusUnavailable && sessions == before);
    /* It comes back. */
    forget();
    clock_now += 4;
    done(EXPECT("setClassicCallback"));
    UNTIL(controllers == told + 2);
    CHECK(sessions == before + 1);

    /* One that doesn't answer is given up. */
    silent = true;
    CHECK(classic->setDiscoverable(false) == kTKPStatusUnavailable);
    silent = false;

    /* A callback may end it all. */
    CHECK(classic->connect(20, headset) == kTKPStatusSuccess);
    stops = true;
    refuse(EXPECT("connectClassic"), "timedOut");
    UNTIL(!classic_session);
    stops = false;
    CHECK(!timers[0].active && !timers[1].active && !classic_requests);

    /* Without a daemon there is no news, and nothing works. */
    absent = true;
    told = controllers;
    clock_now += 10;
    set_handler();
    for (unsigned i = 0; i < 20; i++) { clock_now += 1; pump(); usleep(1000); }
    CHECK(controllers == told && classic->startInquiry() == kTKPStatusUnavailable && classic->connect(20, headset) == kTKPStatusUnavailable);
    classic->setHandler(NULL);
    absent = false;
}

/* Low Energy and classic Bluetooth have a handler and a session each. */
static void test_both(void) {
    TKPBluetoothHandler energy = {.size = sizeof energy};
    clock_now += 10;
    set_handler();
    settle();
    darwin_bluetooth.setHandler(&energy);
    UNTIL(bluetooth_native);
    CHECK(daemons[0] && daemons[1]);
    darwin_bluetooth.setHandler(&energy);
    darwin_bluetooth.setHandler(NULL);
    CHECK(classic_session && classic->controller(visit_controller, &visits) == kTKPStatusSuccess);
    darwin_bluetooth.setHandler(&energy);
    UNTIL(bluetooth_native);
    classic->setHandler(NULL);
    CHECK(!classic_session && bluetooth_command && bluetooth_native);
    darwin_bluetooth.setHandler(NULL);
    CHECK(!daemons[0] && !daemons[1] && !timers[0].active && !timers[1].active);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    classic = darwin_bluetooth.classic;
    CHECK(classic && classic->size == sizeof *classic);
    test_controller();
    test_devices();
    test_pairing();
    test_records();
    test_streams();
    test_packets();
    test_late_results();
    test_loss();
    test_both();
    for (unsigned i = 0; i < 8; i++) CHECK(!watches[i].active);
    puts("Darwin classic Bluetooth XPC tests passed");
    return 0;
}
