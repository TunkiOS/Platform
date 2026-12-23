/* GATT by attribute instances over the D-Bus services of chromeos_mock.py. No radio is used. With BlueZ, LE channels are the kernel's, and can only fail here. */
#include "TKPLoader.h"
#include "TKPBluetooth.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); } } while (0)
static const TKPInterface *core;
static const char *address = "11:22:33:44:55:77", *central = "11:22:33:44:55:66";
static const char *service = "00001234-0000-1000-8000-00805f9b34fb", *battery = "0000180f-0000-1000-8000-00805f9b34fb";
static const char *characteristic = "00002a37-0000-1000-8000-00805f9b34fb", *description = "00002901-0000-1000-8000-00805f9b34fb";
static bool pumping, floss;

static void event(void *context, const TKPEvent *event) { (void)context; (void)event; }
static void wait_for(unsigned *counter, unsigned expected, int line) {
    for (unsigned i = 0; i < 200 && *counter < expected; i++) { pumping = true; core->pumpEvents(.05); pumping = false; }
    if (*counter < expected) { fprintf(stderr, "FAIL line %d: expected %u, got %u\n", line, expected, *counter); exit(1); }
}
#define WAIT(counter, expected) wait_for(&counter, expected, __LINE__)
static void pump_for(unsigned turns) { while (turns--) { pumping = true; core->pumpEvents(.05); pumping = false; } }

/* The client. */
static unsigned connections, disconnections, discoveries, values, notifications, writes, switches, invalidations, readings, mtus;
static TKPGATTAttributeID attributes[8];
static uint8_t properties[8];
static size_t attribute_count;
static char uuids[8][64];
static uint8_t last_value[8];
static size_t last_length;
static TKPStatus last_status;
static int64_t last_code;

static void connected(void *context, uint64_t request, const char *device, TKPStatus status) { (void)context; CHECK(pumping && request == 1 && strcmp(device, address) == 0 && status == kTKPStatusSuccess); connections++; }
static void disconnected(void *context, const char *device, TKPStatus status) { (void)context; (void)status; CHECK(pumping && strcmp(device, address) == 0); disconnections++; }
static void mtu_changed(void *context, const char *device, uint16_t mtu) {
    (void)context; CHECK(pumping);
    if (floss && strcmp(device, address) == 0) { CHECK(mtu == 128); return; }
    CHECK(strcmp(device, central) == 0 && mtu == 100); mtus++;
}
static void take(TKPGATTResult result) {
    CHECK((result.domain != NULL) == (result.code != 0) && (!result.domain || strcmp(result.domain, "att") == 0));
    last_status = result.status; last_code = result.code;
}
static void discovered(void *context, uint64_t request, const char *device, TKPGATTAttributeID parent, TKPGATTAttributeKind kind, const TKPGATTAttributeInstance *entries, size_t count, TKPGATTResult result) {
    (void)context; CHECK(pumping && request == 2 && strcmp(device, address) == 0 && count <= 8 && (parent == 0 || kind != kTKPGATTServiceInstance || count == 1));
    take(result);
    attribute_count = count;
    for (size_t i = 0; i < count; i++) {
        CHECK(entries[i].kind == kind);
        attributes[i] = entries[i].identifier; properties[i] = entries[i].properties;
        snprintf(uuids[i], sizeof uuids[i], "%s", entries[i].uuid);
    }
    discoveries++;
}
static void value_updated(void *context, uint64_t request, const char *device, TKPGATTAttributeID attribute, const uint8_t *value, size_t length, TKPGATTResult result) {
    (void)context; CHECK(pumping && strcmp(device, address) == 0 && attribute && length <= sizeof last_value);
    take(result);
    if (length) memcpy(last_value, value, length);
    last_length = length;
    if (request) { CHECK(request == 3); values++; } else notifications++;
}
static void write_finished(void *context, uint64_t request, const char *device, TKPGATTAttributeID attribute, TKPGATTResult result) { (void)context; CHECK(pumping && request == 4 && strcmp(device, address) == 0 && attribute); take(result); writes++; }
static void notifications_changed(void *context, uint64_t request, const char *device, TKPGATTAttributeID attribute, bool enabled, TKPGATTResult result) { (void)context; CHECK(pumping && request == 5 && strcmp(device, address) == 0 && attribute); (void)enabled; take(result); switches++; }
static void invalidated(void *context, const char *device) { (void)context; CHECK(pumping && strcmp(device, address) == 0); invalidations++; }
static void rssi_read(void *context, uint64_t request, const char *device, int32_t rssi, TKPGATTResult result) { (void)context; CHECK(pumping && request == 6 && strcmp(device, address) == 0 && rssi == (floss ? -47 : 127)); take(result); readings++; }

static void test_client(const TKPBluetoothInterface *bluetooth) {
    const TKPGATTClientInterface *gatt = bluetooth->gattClient;
    TKPBluetoothHandler handler = { .size = sizeof handler, .connected = connected, .disconnected = disconnected, .mtuChanged = mtu_changed };
    bluetooth->setHandler(&handler);
    TKPGATTClientHandler client = { .size = sizeof client, .discovered = discovered, .valueUpdated = value_updated, .writeFinished = write_finished,
        .notificationsChanged = notifications_changed, .databaseInvalidated = invalidated, .rssiRead = rssi_read };
    gatt->setHandler(&client);
    CHECK(bluetooth->startScan(&service, 1, false) == kTKPStatusSuccess);
    bluetooth->stopScan();
    CHECK(gatt->discoverServices(2, address, true) == kTKPStatusSuccess); WAIT(discoveries, 1);
    CHECK(last_status == kTKPStatusUnavailable && attribute_count == 0);
    CHECK(bluetooth->connect(1, address) == kTKPStatusSuccess); WAIT(connections, 1);
    CHECK(gatt->discoverServices(2, address, true) == kTKPStatusSuccess); WAIT(discoveries, 2);
    CHECK(last_status == kTKPStatusSuccess && attribute_count == 2 && strcmp(uuids[0], service) == 0 && strcmp(uuids[1], service) == 0 && attributes[0] != attributes[1]);
    TKPGATTAttributeID first = attributes[0], second = attributes[1];
    CHECK(gatt->discoverIncludedServices(2, address, first) == kTKPStatusSuccess); WAIT(discoveries, 3);
    CHECK(attribute_count == 1 && strcmp(uuids[0], battery) == 0);
    CHECK(gatt->discoverCharacteristics(2, address, second) == kTKPStatusSuccess); WAIT(discoveries, 4);
    CHECK(last_status == kTKPStatusSuccess && attribute_count == 0);
    CHECK(gatt->discoverCharacteristics(2, address, first) == kTKPStatusSuccess); WAIT(discoveries, 5);
    CHECK(attribute_count == 2 && strcmp(uuids[0], characteristic) == 0 && strcmp(uuids[1], characteristic) == 0);
    CHECK(properties[0] == (kTKPGATTRead | kTKPGATTNotify) && properties[1] == (kTKPGATTRead | kTKPGATTWrite | kTKPGATTWriteWithoutResponse));
    TKPGATTAttributeID notifying = attributes[0], writable = attributes[1];
    CHECK(gatt->discoverDescriptors(2, address, notifying) == kTKPStatusSuccess); WAIT(discoveries, 6);
    CHECK(attribute_count == 2 && strcmp(uuids[0], description) == 0);
    CHECK(gatt->read(3, address, attributes[0], 0) == kTKPStatusSuccess); WAIT(values, 1);
    CHECK(last_status == kTKPStatusSuccess && last_length == 4 && memcmp(last_value, "Name", 4) == 0);

    CHECK(gatt->setNotifications(5, address, writable, true) == kTKPStatusUnsupported);
    CHECK(gatt->setNotifications(5, address, notifying, true) == kTKPStatusSuccess); WAIT(switches, 1);
    CHECK(last_status == kTKPStatusSuccess);
    CHECK(gatt->read(3, address, notifying, 1) == kTKPStatusSuccess); WAIT(values, 2);
    CHECK(last_length == 2 && last_value[0] == 2 && last_value[1] == 3);
    pump_for(10);
    CHECK(notifications == 0);
    CHECK(gatt->read(3, address, writable, 0) == kTKPStatusSuccess); WAIT(values, 3);
    CHECK(last_status == kTKPStatusUnavailable && last_code == 8 && last_length == 0);
    CHECK(gatt->read(3, address, writable, 2) == kTKPStatusSuccess); WAIT(values, 4);
    CHECK(last_status == kTKPStatusUnavailable && last_code == 0x81);
    for (uint8_t i = 0; i < 3; i++) CHECK(gatt->write(4, address, writable, 0, &i, 1, false) == kTKPStatusSuccess);
    WAIT(writes, 3);
    uint8_t value = 7;
    CHECK(gatt->write(4, address, writable, 3, &value, 1, true) == kTKPStatusSuccess); WAIT(writes, 4);
    CHECK(last_status == (floss ? kTKPStatusUnsupported : kTKPStatusSuccess));
    value = 0xfe;
    CHECK(gatt->write(4, address, writable, 0, &value, 1, true) == kTKPStatusSuccess); WAIT(notifications, 1);
    CHECK(last_length == 2 && last_value[0] == 5 && last_value[1] == 6);
    CHECK(gatt->setNotifications(5, address, notifying, false) == kTKPStatusSuccess); WAIT(switches, 2);
    CHECK(last_status == kTKPStatusSuccess);
    CHECK(gatt->readRSSI(6, address) == kTKPStatusSuccess); WAIT(readings, 1);

    CHECK(invalidations == 0);
    value = 0xff;
    CHECK(gatt->write(4, address, writable, 0, &value, 1, true) == kTKPStatusSuccess); WAIT(invalidations, 1);
    CHECK(gatt->read(3, address, notifying, 0) == kTKPStatusStale);
    CHECK(gatt->discoverServices(2, address, true) == kTKPStatusSuccess); WAIT(discoveries, 7);
    CHECK(attribute_count == 2 && attributes[0] != first);
    bluetooth->disconnect(address); WAIT(disconnections, 1);
    pump_for(5);
    CHECK(invalidations == 1 && gatt->discoverCharacteristics(2, address, attributes[0]) == kTKPStatusStale);
}

/* The server. */
static const TKPGATTServerInterface *server;
static unsigned publications, unpublications, reads, prepared_writes, plain_writes, subscriptions, departures, finished, room;
static TKPGATTAttributeID wanted;
static uint16_t wanted_how;

static void published(void *context, uint64_t request, TKPGATTAttributeID id, TKPGATTResult result) { (void)context; CHECK(pumping && request == id && result.status == kTKPStatusSuccess); publications++; }
static void unpublished(void *context, uint64_t request, TKPGATTAttributeID id, TKPGATTResult result) { (void)context; CHECK(pumping && request == 7 && id == 20 && result.status == kTKPStatusSuccess); unpublications++; }
static void server_read(void *context, const char *transaction, const char *who, TKPGATTAttributeID attribute, uint16_t offset, size_t maximum) {
    static const uint8_t value[] = { 1, 2, 3 };
    (void)context; CHECK(pumping && strcmp(who, central) == 0 && attribute == 21 && offset == 1 && maximum == 99);
    CHECK(server->respond(transaction, 0, value, sizeof value) == kTKPStatusSuccess && server->respond(transaction, 0, NULL, 0) == kTKPStatusStale);
    reads++;
}
static void server_write(void *context, const char *transaction, const char *who, const TKPGATTLocalWrite *entries, size_t count, bool prepared) {
    (void)context; CHECK(pumping && strcmp(who, central) == 0 && count == 1 && entries->attribute == 21 && entries->length == 1 && entries->value[0] == (prepared ? 4 : 5));
    CHECK(server->respond(transaction, prepared ? 0 : 0x82, NULL, 0) == kTKPStatusSuccess);
    if (prepared) prepared_writes++; else plain_writes++;
}
static void subscription_changed(void *context, const char *who, TKPGATTAttributeID attribute, uint16_t configuration) { (void)context; CHECK(pumping && strcmp(who, central) == 0); wanted = attribute; wanted_how = configuration; subscriptions++; }
static void central_disconnected(void *context, const char *who) { (void)context; CHECK(pumping && strcmp(who, central) == 0); departures++; }
static void notification_finished(void *context, uint64_t request, const char *who, TKPGATTAttributeID attribute, TKPGATTResult result) { (void)context; CHECK(pumping && request == 8 && strcmp(who, central) == 0 && attribute == wanted && result.status == kTKPStatusSuccess); finished++; }
static void capacity_changed(void *context) { (void)context; CHECK(pumping); room++; }

static void test_server(const TKPBluetoothInterface *bluetooth) {
    server = bluetooth->gattServer;
    TKPGATTServerHandler handler = { .size = sizeof handler, .published = published, .unpublished = unpublished, .read = server_read, .write = server_write,
        .subscriptionChanged = subscription_changed, .centralDisconnected = central_disconnected, .notificationFinished = notification_finished, .notificationCapacityChanged = capacity_changed };
    server->setHandler(&handler);
    TKPGATTLocalService included = { .identifier = 10, .uuid = battery };
    CHECK(server->publish(10, &included) == kTKPStatusSuccess); WAIT(publications, 1);
    TKPGATTLocalAttribute name = { .identifier = 22, .uuid = description, .permissions = kTKPGATTAttributeRead, .value = (const uint8_t *)"Rate", .length = 4 };
    /* No bytes are no fixed value, whatever the pointer is. */
    const uint8_t nothing = 0;
    TKPGATTLocalCharacteristic characteristics[] = {
        { .attribute = { .identifier = 21, .uuid = characteristic, .permissions = kTKPGATTAttributeRead | kTKPGATTAttributeWrite, .value = &nothing },
          .properties = kTKPGATTRead | kTKPGATTWrite | kTKPGATTNotify, .descriptors = &name, .descriptorCount = 1 },
        { .attribute = { .identifier = 23, .uuid = characteristic }, .properties = kTKPGATTIndicate },
        { .attribute = { .identifier = 24, .uuid = characteristic, .permissions = kTKPGATTAttributeReadEncrypted | kTKPGATTAttributeWriteAuthenticated | kTKPGATTAttributeAuthorized },
          .properties = kTKPGATTRead | kTKPGATTWrite },
    };
    TKPGATTAttributeID includes[] = { 10 };
    TKPGATTLocalService local = { .identifier = 20, .uuid = service, .primary = true, .characteristics = characteristics, .characteristicCount = 3, .includedServices = includes, .includedServiceCount = 1 };
    CHECK(server->publish(20, &local) == kTKPStatusSuccess); WAIT(publications, 2);
    WAIT(reads, 1); WAIT(prepared_writes, 1); WAIT(plain_writes, 1); WAIT(mtus, 1);

    uint8_t value[98];
    for (size_t i = 0; i < sizeof value; i++) value[i] = (uint8_t)i;
    WAIT(subscriptions, 1);
    CHECK(wanted == 21 && wanted_how == 1);
    CHECK(server->canNotify(&central, 1, 21, 97) == kTKPStatusSuccess && server->canNotify(&central, 1, 21, 98) == kTKPStatusInvalid);
    CHECK(server->canNotify(&address, 1, 21, 1) == kTKPStatusInvalid && server->canNotify(&central, 1, 23, 1) == kTKPStatusInvalid && server->canNotify(&central, 1, 99, 1) == kTKPStatusStale);
    CHECK(server->notify(8, central, 21, value, 97) == kTKPStatusSuccess); WAIT(finished, 1); WAIT(room, 1);
    WAIT(subscriptions, 2);
    CHECK(wanted == 21 && wanted_how == 0);
    WAIT(subscriptions, 3);
    CHECK(wanted == 23 && wanted_how == 2);
    CHECK(server->notify(8, central, 23, value + 1, 1) == kTKPStatusSuccess); WAIT(finished, 2);
    WAIT(departures, 1);
    CHECK(server->notify(8, central, 23, value, 1) == kTKPStatusInvalid);
    CHECK(server->unpublish(7, 20) == kTKPStatusSuccess); WAIT(unpublications, 1);
    CHECK(server->unpublish(7, 20) == kTKPStatusStale);
    server->setHandler(NULL);
}

/* Channels. */
static unsigned listens, opened, accepted;
static uint16_t number, expected = 0x80;
static void channel_published(void *context, uint64_t request, uint16_t psm, TKPStatus status) {
    (void)context; CHECK(pumping && request == 9 && (status == kTKPStatusSuccess ? psm >= 0x80 && psm <= 0xff : status == kTKPStatusUnavailable && psm == 0));
    number = psm; listens++;
}
static void channel_unpublished(void *context, uint64_t request, uint16_t psm, TKPStatus status) { (void)context; CHECK(pumping && request == 10 && psm == number && status == kTKPStatusSuccess); listens++; }
static void greeted(int fd) {
    char text[8];
    size_t length = 0;
    ssize_t count;
    CHECK(fd >= 0);
    while (length < sizeof text && (count = read(fd, text + length, sizeof text - length)) > 0) length += (size_t)count;
    CHECK(length == 3 && memcmp(text, "low", 3) == 0);
    close(fd);
}
static void channel_opened(void *context, uint64_t request, const char *device, uint16_t psm, int fd, TKPStatus status) {
    (void)context; CHECK(pumping);
    if (request == 0) {
        CHECK(floss && strcmp(device, address) == 0 && psm == 0x85 && status == kTKPStatusSuccess);
        greeted(fd); accepted++;
        return;
    }
    CHECK(request == 11 && psm == expected);
    if (floss && strcmp(device, address) == 0 && psm == 0x80) { CHECK(status == kTKPStatusSuccess); greeted(fd); }
    else CHECK(fd == -1 && status == kTKPStatusUnavailable);
    opened++;
}

static void test_channels(const TKPBluetoothInterface *bluetooth) {
    const TKPL2CAPInterface *l2cap = bluetooth->l2cap;
    TKPL2CAPHandler handler = { .size = sizeof handler, .published = channel_published, .unpublished = channel_unpublished, .opened = channel_opened };
    l2cap->setHandler(&handler);
    CHECK(l2cap->publish(9, false) == kTKPStatusSuccess); WAIT(listens, 1);
    if (floss) { CHECK(number == 0x85); WAIT(accepted, 1); }
    if (number) { CHECK(l2cap->unpublish(10, number) == kTKPStatusSuccess); WAIT(listens, 2); }
    CHECK(l2cap->unpublish(10, 0x80) == kTKPStatusInvalid && l2cap->open(11, central, 0) == kTKPStatusInvalid);
    /* The device isn't connected. */
    CHECK(l2cap->open(11, central, 0x80) == kTKPStatusSuccess); WAIT(opened, 1);
    if (floss) {
        unsigned before = connections;
        CHECK(bluetooth->connect(1, address) == kTKPStatusSuccess); WAIT(connections, before + 1);
        CHECK(l2cap->open(11, address, 0x80) == kTKPStatusSuccess); WAIT(opened, 2);
        expected = 0x81;
        CHECK(l2cap->open(11, address, 0x81) == kTKPStatusSuccess); WAIT(opened, 3);
        number = 0; listens = 0;
        CHECK(l2cap->publish(9, true) == kTKPStatusSuccess); WAIT(listens, 1);
        CHECK(number == 0);
        before = disconnections;
        bluetooth->disconnect(address); WAIT(disconnections, before + 1);
    }
    l2cap->setHandler(NULL);
}

int main(int argc, char **argv) {
    CHECK(argc == 3);
    TKPLibraryRef library = NULL;
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &core, &library) == kTKPStatusSuccess);
    TKPHost host = { .size = sizeof host, .deliverEvent = event };
    CHECK(core->initialize(&host) == kTKPStatusSuccess);
    const TKPBluetoothInterface *bluetooth = core->extension(kTKPBluetoothExtension, 1);
    CHECK(bluetooth && bluetooth->size == sizeof *bluetooth);
    floss = strcmp(argv[2], "floss") == 0;
    CHECK(bluetooth->gattClient && bluetooth->gattServer && bluetooth->l2cap);
    test_client(bluetooth);
    test_server(bluetooth);
    test_channels(bluetooth);
    bluetooth->gattClient->setHandler(NULL);
    bluetooth->setHandler(NULL);
    core->shutdown();
    TKPLibraryClose(library);
    printf("Bluetooth GATT %s mock passed\n", argv[2]);
    return 0;
}
