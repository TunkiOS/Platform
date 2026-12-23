/* Classic Bluetooth over the D-Bus services of chromeos_mock.py, with BlueZ or Floss. No radio is used: with BlueZ, whose channels are the kernel's, they can only fail here. */
#include "TKPLoader.h"
#include "TKPBluetooth.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); } } while (0)
static const TKPInterface *core;
static const TKPBluetoothClassicInterface *classic;
static const char *headset = "AA:BB:CC:DD:EE:01";
static bool floss, pumping, answers, last_connected;
static unsigned controllers, found, changes, removed, connections, pairings, asked, ended, published, listens, channels, lookups;
static TKPStatus last;
static TKPBluetoothPairingKind last_kind;
static uint32_t last_passkey;
static uint64_t last_pairing, last_record;
static char last_pin[17], name[64];
/* What the user answers. */
static bool accepts;
static const char *pin;
static uint32_t passkey;

static void event(void *context, const TKPEvent *event) { (void)context; (void)event; }
static void pump(void) { pumping = true; core->pumpEvents(.05); pumping = false; }
static void wait_for_counter(unsigned *counter, unsigned expected, unsigned turns, int line) {
    for (unsigned i = 0; i < turns && *counter < expected; i++) pump();
    if (*counter < expected) { fprintf(stderr, "FAIL line %d: expected %u, got %u\n", line, expected, *counter); exit(1); }
}
#define WAIT(counter, expected) wait_for_counter(&counter, expected, 200, __LINE__)

static void controller_changed(void *context) { CHECK(pumping && context == &core); controllers++; }
static void check_headset(const TKPBluetoothDevice *device) {
    CHECK(device->size == sizeof *device && strcmp(device->address, headset) == 0 && strcmp(device->name, "Classic fixture") == 0);
    CHECK(device->deviceClass == 0x240404 && device->serviceCount == 1 && strcmp(device->services[0], "00001101-0000-1000-8000-00805f9b34fb") == 0);
}
static void device_changed(void *context, const TKPBluetoothDevice *device) { (void)context; CHECK(pumping); check_headset(device); last_connected = device->connected; changes++; }
static void device_removed(void *context, const char *device) { (void)context; CHECK(pumping && strcmp(device, headset) == 0); removed++; }
static void device_found(void *context, const TKPBluetoothDevice *device) { (void)context; CHECK(pumping); check_headset(device); CHECK(device->rssiKnown && device->rssi == -51); found++; }
static void connected(void *context, uint64_t request, const char *device, TKPStatus status) { (void)context; CHECK(pumping && request == 20 && strcmp(device, headset) == 0); last = status; connections++; }
static void paired(void *context, uint64_t request, const char *device, TKPStatus status) { (void)context; CHECK(pumping && request == 10 && strcmp(device, headset) == 0); last = status; pairings++; }
static void pairing_requested(void *context, uint64_t pairing, const char *device, TKPBluetoothPairingKind kind, uint32_t number, const char *text) {
    (void)context; CHECK(pumping && strcmp(device, headset) == 0);
    last_pairing = pairing; last_kind = kind; last_passkey = number;
    snprintf(last_pin, sizeof last_pin, "%s", text ? text : "");
    asked++;
    if (answers) CHECK(classic->replyPairing(pairing, accepts, pin, passkey) == kTKPStatusSuccess);
}
static void pairing_ended(void *context, uint64_t pairing) { (void)context; CHECK(pumping && pairing == last_pairing); ended++; }
static void record_published(void *context, uint64_t request, uint64_t record, TKPStatus status) { (void)context; CHECK(pumping && request == 30); last_record = record; last = status; published++; }
static void records_found(void *context, uint64_t request, const char *device, const TKPBluetoothServiceRecord *records, size_t count, TKPStatus status) {
    (void)context; CHECK(pumping && request == 40 && strcmp(device, headset) == 0);
    if (floss) {
        /* What Floss reads of a record: the service, RFCOMM channel 3 and the name. */
        static const uint8_t bytes[] = { 0x35, 0x22, 0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x01, 0x09, 0x00, 0x04, 0x35, 0x0C, 0x35, 0x03, 0x19, 0x01, 0x00,
            0x35, 0x05, 0x19, 0x00, 0x03, 0x08, 0x03, 0x09, 0x01, 0x00, 0x25, 0x04, 'P', 'o', 'r', 't' };
        CHECK(status == kTKPStatusSuccess && count == 1 && records->length == sizeof bytes && memcmp(records->bytes, bytes, sizeof bytes) == 0);
    } else CHECK(count == 0 && status == kTKPStatusUnavailable);
    lookups++;
}
static void listening(void *context, uint64_t request, TKPBluetoothProtocol protocol, uint16_t number, TKPStatus status) {
    (void)context; CHECK(pumping && request == 50); if (floss) CHECK(protocol == kTKPBluetoothProtocolRFCOMM ? number == 6 && status == kTKPStatusSuccess : status == kTKPStatusUnavailable); listens++;
}
static bool expects_channel;
static void expect_bytes(int fd, const char *expected) {
    char bytes[8];
    struct pollfd entry = { .fd = fd, .events = POLLIN };
    CHECK(poll(&entry, 1, 2000) == 1 && read(fd, bytes, sizeof bytes) == (ssize_t)strlen(expected) && memcmp(bytes, expected, strlen(expected)) == 0);
}
static void channel_opened(void *context, const TKPBluetoothChannel *channel) {
    (void)context; CHECK(pumping && channel->size == sizeof *channel && strcmp(channel->device, headset) == 0);
    channels++;
    if (!expects_channel) { CHECK(channel->request == 60 && channel->fd == -1 && channel->status == kTKPStatusUnavailable); return; }
    CHECK(channel->status == kTKPStatusSuccess && channel->fd >= 0 && channel->incomingMTU == 990 && channel->outgoingMTU == 330);
    CHECK(channel->protocol == kTKPBluetoothProtocolRFCOMM && (channel->request == 60 ? channel->number == 3 : channel->request == 0 && channel->number == 6));
    expect_bytes(channel->fd, "hi");
    CHECK(write(channel->fd, "back", 4) == 4);
    expect_bytes(channel->fd, "back");
    close(channel->fd);
}

static void visit_controller(void *context, const TKPBluetoothController *controller) {
    ++*(unsigned *)context;
    CHECK(controller->size == sizeof *controller && strcmp(controller->address, "00:AA:01:00:00:23") == 0 && controller->deviceClass == 0x6C010C && controller->powered);
    snprintf(name, sizeof name, "%s%s", controller->name, controller->discoverable ? " (discoverable)" : "");
}
static void visit_unpowered(void *context, const TKPBluetoothController *controller) { ++*(unsigned *)context; CHECK(!controller->powered && !controller->discoverable && !*controller->address); }
static void visit_device(void *context, const TKPBluetoothDevice *device) { ++*(unsigned *)context; check_headset(device); }

/* Pairs, as the mock's next step does it. */
static void pair(TKPStatus expected, unsigned requests, unsigned endings, unsigned turns, int line) {
    unsigned before = pairings, asked_before = asked, ended_before = ended;
    CHECK(classic->pair(10, headset) == kTKPStatusSuccess);
    wait_for_counter(&pairings, before + 1, turns, line);
    if (last != expected || asked != asked_before + requests || ended != ended_before + endings) {
        fprintf(stderr, "FAIL line %d: status %d, %u requests, %u endings\n", line, last, asked - asked_before, ended - ended_before); exit(1);
    }
}
#define PAIR(expected, requests, endings) pair(expected, requests, endings, 200, __LINE__)

int main(int argc, char **argv) {
    CHECK(argc == 3);
    TKPLibraryRef library = NULL;
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &core, &library) == kTKPStatusSuccess);
    TKPHost host = { .size = sizeof host, .deliverEvent = event };
    CHECK(core->initialize(&host) == kTKPStatusSuccess);
    const TKPBluetoothInterface *bluetooth = core->extension(kTKPBluetoothExtension, kTKPBluetoothVersion);
    CHECK(bluetooth && bluetooth->size == sizeof *bluetooth && bluetooth->classic);
    classic = bluetooth->classic;
    CHECK(classic->size == sizeof *classic);
    unsigned visits = 0;
    floss = strcmp(argv[2], "floss") == 0;

    /* Without a handler, work that would finish later isn't taken. */
    CHECK(classic->connect(20, headset) == kTKPStatusInvalid);
    TKPBluetoothClassicHandler handler = { .size = sizeof handler, .context = &core, .controllerChanged = controller_changed, .deviceChanged = device_changed,
        .deviceRemoved = device_removed, .deviceFound = device_found, .connected = connected, .paired = paired, .pairingRequested = pairing_requested,
        .pairingEnded = pairing_ended, .recordsFound = records_found, .recordPublished = record_published, .listening = listening, .channelOpened = channel_opened };
    classic->setHandler(&handler);
    WAIT(controllers, 1);

    CHECK(classic->controller(visit_controller, &visits) == kTKPStatusSuccess && visits == 1 && strcmp(name, "Fixture") == 0);
    unsigned before = controllers;
    CHECK(classic->setName("Tunki & co") == kTKPStatusSuccess && classic->setDiscoverable(true) == kTKPStatusSuccess);
    WAIT(controllers, before + 2);
    CHECK(classic->controller(visit_controller, &visits) == kTKPStatusSuccess && strcmp(name, "Tunki & co (discoverable)") == 0);

    /* Only the classic device: the mock's other one is Low Energy only. */
    visits = 0;
    CHECK(classic->devices(visit_device, &visits) == kTKPStatusSuccess && visits == 1);
    CHECK(classic->startInquiry() == kTKPStatusSuccess);
    WAIT(found, 1);
    classic->stopInquiry();
    CHECK(changes == 0);

    /* The mock's steps, in its order. */
    answers = true; accepts = false;
    PAIR(kTKPStatusUnavailable, 1, 0);
    CHECK(last_kind == kTKPBluetoothPairingConfirm && last_passkey == 123456);
    CHECK(classic->replyPairing(last_pairing, true, NULL, 0) == kTKPStatusInvalid);
    accepts = true; pin = "0000";
    PAIR(kTKPStatusSuccess, 1, 0);
    CHECK(last_kind == kTKPBluetoothPairingPIN);
    pin = NULL;
    PAIR(kTKPStatusUnavailable, 1, 0); /* accepted, but with no PIN */
    passkey = 4321;
    PAIR(kTKPStatusSuccess, 1, 0);
    CHECK(last_kind == kTKPBluetoothPairingPasskey);
    passkey = 1000000;
    PAIR(kTKPStatusUnavailable, 1, 0); /* more than six digits */
    PAIR(kTKPStatusSuccess, 1, 0);
    CHECK(last_kind == kTKPBluetoothPairingAuthorize);
    answers = false;
    PAIR(kTKPStatusSuccess, 1, 0);
    CHECK(last_kind == kTKPBluetoothPairingDisplayPasskey && last_passkey == 42);
    PAIR(kTKPStatusSuccess, 1, 0);
    CHECK(last_kind == kTKPBluetoothPairingDisplayPIN && strcmp(last_pin, "9876") == 0);
    PAIR(kTKPStatusUnavailable, 1, 1); /* withdrawn by the system */
    pair(kTKPStatusUnavailable, 1, 1, 800, __LINE__); /* no answer in 30 seconds */
    handler.pairingRequested = NULL;
    classic->setHandler(&handler);
    PAIR(kTKPStatusUnavailable, 0, 0); /* nobody to ask */
    handler.pairingRequested = pairing_requested;
    classic->setHandler(&handler);

    /* The system refuses the first, for want of a profile, and there is no radio for another way. */
    CHECK(classic->connect(20, headset) == kTKPStatusSuccess); WAIT(connections, 1);
    CHECK(last == kTKPStatusUnavailable && !last_connected);
    CHECK(classic->connect(20, headset) == kTKPStatusSuccess); WAIT(connections, 2);
    CHECK(last == kTKPStatusSuccess);
    for (unsigned i = 0; i < 100 && !last_connected; i++) pump();
    CHECK(last_connected && classic->disconnect(headset) == kTKPStatusSuccess);
    for (unsigned i = 0; i < 100 && last_connected; i++) pump();
    CHECK(!last_connected && classic->disconnect(floss ? "AA:BB" : "AA:BB:CC:DD:EE:99") == kTKPStatusInvalid);

    /* A record: the serial port's class, RFCOMM channel 3, and a name that XML would have to escape. The mock checks it. */
    static const uint8_t bytes[] = { 0x35, 0x25, 0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x01,
        0x09, 0x00, 0x04, 0x35, 0x0C, 0x35, 0x03, 0x19, 0x01, 0x00, 0x35, 0x05, 0x19, 0x00, 0x03, 0x08, 0x03,
        0x09, 0x01, 0x00, 0x25, 0x07, 'A', '<', '&', '"', '>', ' ', 'B' };
    TKPBluetoothServiceRecord record = { .bytes = bytes, .length = sizeof bytes };
    CHECK(classic->publishRecord(30, &record) == kTKPStatusSuccess); WAIT(published, 1);
    CHECK(last == kTKPStatusSuccess && last_record != 0);
    CHECK(classic->unpublishRecord(last_record) == kTKPStatusSuccess && classic->unpublishRecord(last_record) == kTKPStatusInvalid);
    record.length--;
    CHECK(classic->publishRecord(30, &record) == kTKPStatusSuccess); WAIT(published, 2);
    CHECK(last == kTKPStatusInvalid);

    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 31, NULL, true) == kTKPStatusInvalid);
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 0, NULL, true) == kTKPStatusInvalid);
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolL2CAP, 2, NULL, true) == kTKPStatusInvalid);
    CHECK(classic->openChannel(60, headset, (TKPBluetoothProtocol)9, 3, NULL, true) == kTKPStatusInvalid);
    CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 3, NULL, true) == kTKPStatusSuccess); expects_channel = floss; WAIT(channels, 1);
    if (floss) {
        CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 0, "1101", true) == kTKPStatusSuccess); WAIT(channels, 2);
        expects_channel = false;
        CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 0, "1101", false) == kTKPStatusSuccess); WAIT(channels, 3); /* refused */
        CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolRFCOMM, 4, NULL, true) == kTKPStatusSuccess); WAIT(channels, 4); /* no service has it */
        CHECK(classic->openChannel(60, headset, kTKPBluetoothProtocolL2CAP, 0x1001, NULL, true) == kTKPStatusSuccess); WAIT(channels, 5);
        CHECK(classic->listen(50, kTKPBluetoothProtocolL2CAP, 0, true) == kTKPStatusSuccess); WAIT(listens, 1);
        expects_channel = true;
        CHECK(classic->listen(50, kTKPBluetoothProtocolRFCOMM, 0, true) == kTKPStatusSuccess); WAIT(listens, 2); WAIT(channels, 6);
        CHECK(classic->stopListening(kTKPBluetoothProtocolRFCOMM, 6) == kTKPStatusSuccess && classic->stopListening(kTKPBluetoothProtocolRFCOMM, 6) == kTKPStatusInvalid);
    }
    CHECK(classic->findRecords(40, headset, NULL) == kTKPStatusSuccess); WAIT(lookups, 1);
    if (!floss) { CHECK(classic->listen(50, kTKPBluetoothProtocolRFCOMM, 0, true) == kTKPStatusSuccess); WAIT(listens, 1); }
    CHECK(classic->stopListening(kTKPBluetoothProtocolL2CAP, 0x1001) == kTKPStatusInvalid);

    CHECK(classic->unpair(headset) == kTKPStatusSuccess); WAIT(removed, 1);
    visits = 0;
    CHECK(classic->devices(visit_device, &visits) == kTKPStatusSuccess && visits == 0);
    if (floss) {
        CHECK(classic->setPowered(false) == kTKPStatusSuccess);
        visits = 0;
        CHECK(classic->controller(visit_unpowered, &visits) == kTKPStatusSuccess && visits == 1);
        CHECK(classic->startInquiry() == kTKPStatusUnavailable && classic->setPowered(true) == kTKPStatusSuccess);
        CHECK(classic->controller(visit_controller, &visits) == kTKPStatusSuccess && visits == 2);
    }
    classic->setHandler(NULL);
    core->shutdown(); TKPLibraryClose(library);
    puts("classic Bluetooth service mock passed");
    return 0;
}
