/* Native service integration tests against a private D-Bus fixture. */
#include "TKPLoader.h"
#include "TKPBluetooth.h"
#include "TKPDesktop.h"
#include "TKPFiles.h"
#include "TKPMediaLibrary.h"
#include "TKPLocation.h"
#include "TKPPermissions.h"
#include "TKPSecrets.h"
#include "TKPWiFi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); } } while (0)
static bool pumping;
static unsigned scans, joins, links, discovered, connected, disconnected, services, characteristics, reads, writes, notifications;
static const char *address = "11:22:33:44:55:66";
static const char *service = "0000180d-0000-1000-8000-00805f9b34fb";
static const char *characteristic = "00002a37-0000-1000-8000-00805f9b34fb";
static const char *expected_name;
static unsigned authorized, fixes, server_reads, server_writes, server_subscriptions, publications;
static void permission(void *context, TKPPermission permission, TKPPermissionStatus status) { (void)context; CHECK(pumping && permission == kTKPPermissionLocation && status == kTKPPermissionStatusAllowed); authorized++; }
static void fix(void *context, const TKPLocationFix *fix) { (void)context; CHECK(pumping && fix->latitude == 37.25 && fix->longitude == -122.25 && fix->accuracy == 15); fixes++; }

static int32_t server_read(void *context, const char *central, const char *uuid, uint8_t *bytes, size_t capacity) {
    (void)context; CHECK(pumping && strcmp(central, address) == 0 && strcmp(uuid, characteristic) == 0 && capacity >= 2);
    bytes[0] = 7; bytes[1] = 8; server_reads++; return 2;
}
static bool server_write(void *context, const char *central, const char *uuid, const uint8_t *bytes, size_t length) {
    (void)context; CHECK(pumping && strcmp(central, address) == 0 && strcmp(uuid, characteristic) == 0 && length == 1 && bytes[0] == 9); server_writes++; return true;
}
static void published(void *context, uint64_t request, TKPStatus status) { (void)context; CHECK(pumping && request == 9 && status == kTKPStatusSuccess); publications++; }
static void subscribed(void *context, const char *central, const char *uuid, bool enabled) {
    (void)context; CHECK(pumping && strcmp(central, address) == 0 && strcmp(uuid, characteristic) == 0 && enabled); server_subscriptions++;
}

static void event(void *context, const TKPEvent *event) { (void)context; (void)event; }
static void scan(void *context, uint64_t request, const char *interface, const TKPWiFiNetwork *networks, size_t count, TKPStatus status) {
    (void)context;
    CHECK(pumping && status == kTKPStatusSuccess && (request == 1 || request == 2) && strcmp(interface, "wlan0") == 0);
    CHECK(count == 1 && strcmp(networks[0].ssid, "TunkiTest") == 0 && networks[0].rssi == -42);
    CHECK(networks[0].channel == 1 && networks[0].band == kTKPWiFiBand6GHz && networks[0].security == kTKPWiFiSecurityWPA3Personal);
    scans++;
}
static void joined(void *context, uint64_t request, const char *interface, TKPStatus status) {
    (void)context; CHECK(pumping && request == 3 && strcmp(interface, "wlan0") == 0 && status == kTKPStatusSuccess); joins++;
}
static void link_changed(void *context, const char *interface) { (void)context; CHECK(pumping && strcmp(interface, "wlan0") == 0); links++; }
static void device(void *context, const char *device, const char *name, int32_t rssi, const uint8_t *ad, size_t length) {
    (void)context; CHECK(pumping && strcmp(device, address) == 0 && strcmp(name, expected_name) == 0 && rssi == -43 && length > 0 && ad); discovered++;
}
static void connection(void *context, uint64_t request, const char *device, TKPStatus status) { (void)context; CHECK(pumping && request == 4 && strcmp(device, address) == 0 && status == kTKPStatusSuccess); connected++; }
static void disconnection(void *context, const char *device, TKPStatus status) { (void)context; (void)status; CHECK(pumping && strcmp(device, address) == 0); disconnected++; }
static void found_services(void *context, uint64_t request, const char *device, const char *const *values, size_t count, TKPStatus status) {
    (void)context; CHECK(pumping && request == 5 && strcmp(device, address) == 0 && status == kTKPStatusSuccess && count == 1 && strcmp(values[0], service) == 0); services++;
}
static void found_characteristics(void *context, uint64_t request, const char *device, const char *uuid, const char *const *values, const uint8_t *properties, size_t count, TKPStatus status) {
    (void)context; CHECK(pumping && request == 6 && strcmp(device, address) == 0 && strcmp(uuid, service) == 0 && status == kTKPStatusSuccess && count == 1 && strcmp(values[0], characteristic) == 0 && (properties[0] & kTKPGATTRead)); characteristics++;
}
static void value(void *context, uint64_t request, const char *device, const char *uuid, const uint8_t *bytes, size_t length, TKPStatus status) {
    (void)context; CHECK(pumping && strcmp(device, address) == 0 && strcmp(uuid, characteristic) == 0 && status == kTKPStatusSuccess);
    if (request == 7) { CHECK(length == 3 && bytes[0] == 1); reads++; }
    else { CHECK(request == 0 && length == 2 && bytes[0] == 8); notifications++; }
}
static void written(void *context, uint64_t request, const char *device, const char *uuid, TKPStatus status) {
    (void)context; CHECK(pumping && request == 8 && strcmp(device, address) == 0 && strcmp(uuid, characteristic) == 0 && status == kTKPStatusSuccess); writes++;
}
static void wait_for_counter(const TKPInterface *core, unsigned *counter, unsigned expected, const char *label) {
    for (unsigned i = 0; i < 200 && *counter < expected; i++) { pumping = true; core->pumpEvents(.05); pumping = false; }
    if (*counter < expected) { fprintf(stderr, "%s: expected %u, got %u\n", label, expected, *counter); exit(1); }
}

#define wait_for(core, counter, expected) wait_for_counter(core, counter, expected, #counter)

int main(int argc, char **argv) {
    CHECK(argc == 3);
    expected_name = strcmp(argv[2], "floss") == 0 ? "Floss fixture" : "BlueZ fixture";
    TKPLibraryRef library = NULL;
    const TKPInterface *core = NULL;
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &core, &library) == kTKPStatusSuccess);
    CHECK(strcmp(core->name, "chromeos") == 0);
    TKPHost host = { .size = sizeof host, .deliverEvent = event };
    CHECK(core->initialize(&host) == kTKPStatusSuccess);
    const TKPDesktopInterface *desktop = core->extension(kTKPDesktopExtension, 1);
    CHECK(desktop && desktop->onBattery() && desktop->batteryLevel() > .669 && desktop->batteryLevel() < .671);
    const TKPWiFiInterface *wifi = core->extension(kTKPWiFiExtension, 1);
    CHECK(wifi && wifi->version == 1 && wifi->size == offsetof(TKPWiFiInterface, joinWithMode));
    const TKPWiFiInterface *wifi2 = core->extension(kTKPWiFiExtension, kTKPWiFiJoinModesVersion);
    CHECK(wifi2 && wifi2->version == 2 && wifi2->joinWithMode(99, "wlan0", "TunkiTest", NULL, kTKPWiFiJoinLocal) == kTKPStatusUnsupported);
    char **interfaces = NULL;
    CHECK(wifi->interfaceNames(&interfaces) == 1 && strcmp(interfaces[0], "wlan0") == 0);
    core->free(interfaces[0]); core->free(interfaces);
    char *mac = wifi->hardwareAddress("wlan0"); CHECK(mac && strcmp(mac, "00:11:22:33:44:55") == 0); core->free(mac);
    CHECK(wifi->power("wlan0")); CHECK(wifi->setPower("wlan0", false) == kTKPStatusSuccess); CHECK(!wifi->power("wlan0"));
    CHECK(wifi->setPower("wlan0", true) == kTKPStatusSuccess);
    TKPWiFiHandler wh = { .size = sizeof wh, .scanFinished = scan, .joinFinished = joined, .linkChanged = link_changed };
    wifi->setHandler(&wh);
    CHECK(wifi->scan(1, "wlan0") == kTKPStatusSuccess); CHECK(wifi->scan(2, "wlan0") == kTKPStatusSuccess);
    wait_for(core, &scans, 2);
    CHECK(wifi2->joinWithMode(3, "wlan0", "TunkiTest", "test-password", kTKPWiFiJoinSystem) == kTKPStatusSuccess); wait_for(core, &joins, 1);
    TKPWiFiNetwork current = { .size = sizeof current }; char ssid[64], bssid[64];
    CHECK(wifi->currentNetwork("wlan0", &current, ssid, sizeof ssid, bssid, sizeof bssid));
    CHECK(strcmp(ssid, "TunkiTest") == 0 && strcmp(bssid, address) == 0);
    wait_for(core, &links, 1);
    wifi->leave("wlan0");
    for (unsigned i = 0; i < 20 && wifi->currentNetwork("wlan0", &current, ssid, sizeof ssid, bssid, sizeof bssid); i++) { pumping = true; core->pumpEvents(.05); pumping = false; }
    wifi->setHandler(NULL);

    const TKPBluetoothInterface *bt = core->extension(kTKPBluetoothExtension, 1);
    CHECK(bt && bt->state() == kTKPBluetoothStatePoweredOn && bt->version == 1 && bt->size == offsetof(TKPBluetoothInterface, publishServicesAsync));
    const TKPBluetoothInterface *bt2 = core->extension(kTKPBluetoothExtension, kTKPBluetoothPublishVersion);
    CHECK(bt2 && bt2->version == 2 && bt2->publishServicesAsync);
    TKPBluetoothHandler bh = { .size = sizeof bh, .deviceDiscovered = device, .connected = connection, .disconnected = disconnection,
        .servicesDiscovered = found_services, .characteristicsDiscovered = found_characteristics, .valueUpdated = value, .writeFinished = written };
    bt->setHandler(&bh);
    CHECK(bt->startScan(&service, 1, false) == kTKPStatusSuccess); wait_for(core, &discovered, 1); bt->stopScan();
    CHECK(bt->connect(4, address) == kTKPStatusSuccess); wait_for(core, &connected, 1);
    CHECK(bt->discoverServices(5, address) == kTKPStatusSuccess); wait_for(core, &services, 1);
    CHECK(bt->discoverCharacteristics(6, address, service) == kTKPStatusSuccess); wait_for(core, &characteristics, 1);
    CHECK(bt->maximumWriteLength(address) >= 20);
    CHECK(bt->read(7, address, characteristic) == kTKPStatusSuccess); wait_for(core, &reads, 1);
    uint8_t data[] = { 8, 9 };
    CHECK(bt->write(8, address, characteristic, data, sizeof data, true) == kTKPStatusSuccess); wait_for(core, &writes, 1);
    CHECK(bt->setNotifications(address, characteristic, true) == kTKPStatusSuccess); wait_for(core, &notifications, 1);
    CHECK(bt->setNotifications(address, characteristic, false) == kTKPStatusSuccess);
    bt->disconnect(address); wait_for(core, &disconnected, 1);
    TKPBluetoothServerHandler sh = { .size = sizeof sh, .read = server_read, .write = server_write, .subscriptionChanged = subscribed, .servicesPublished = published };
    bt->setServerHandler(&sh);
    TKPGATTCharacteristic gatt = { .uuid = characteristic, .properties = kTKPGATTRead | kTKPGATTWrite | kTKPGATTNotify };
    TKPGATTService gatt_service = { .uuid = service, .primary = true, .characteristics = &gatt, .count = 1 };
    CHECK(bt2->publishServicesAsync(9, &gatt_service, 1) == kTKPStatusSuccess); wait_for(core, &publications, 1);
    wait_for(core, &server_reads, 1); wait_for(core, &server_writes, 1);
    if (strcmp(argv[2], "floss") == 0) wait_for(core, &server_subscriptions, 1);
    CHECK(bt->startAdvertising(NULL, &service, 1) == kTKPStatusSuccess);
    CHECK(bt->notify(characteristic, data, sizeof data) == kTKPStatusSuccess);
    bt->stopAdvertising(); bt->unpublishServices(); bt->setServerHandler(NULL); bt->setHandler(NULL);
    const TKPSecretsInterface *secrets = core->extension(kTKPSecretsExtension, 1);
    CHECK(secrets);
    void *secret = NULL; size_t length = 0; bool found = false;
    CHECK(secrets->copy("test", "account", &secret, &length, &found) == kTKPStatusSuccess && !found);
    CHECK(secrets->set("test", "account", data, sizeof data) == kTKPStatusSuccess);
    CHECK(secrets->copy("test", "account", &secret, &length, &found) == kTKPStatusSuccess && found && length == sizeof data && memcmp(secret, data, length) == 0);
    core->free(secret);
    CHECK(secrets->remove("test", "account") == kTKPStatusSuccess);
    CHECK(secrets->copy("test", "account", &secret, &length, &found) == kTKPStatusSuccess && !found);
    const TKPPermissionsInterface *permissions = core->extension(kTKPPermissionsExtension, 1);
    const TKPLocationInterface *location = core->extension(kTKPLocationExtension, 1);
    CHECK(permissions && location && permissions->status(kTKPPermissionLocation) == kTKPPermissionStatusNotDetermined);
    TKPLocationHandler lh = { .size = sizeof lh, .fixUpdated = fix };
    CHECK(location->start(&lh) == kTKPStatusSuccess);
    CHECK(location->startUpdates(10) == kTKPStatusUnavailable);
    TKPPermissionsHandler ph = { .size = sizeof ph, .statusChanged = permission };
    CHECK(permissions->start(&ph) == kTKPStatusSuccess);
    CHECK(permissions->request(kTKPPermissionLocation) == kTKPStatusSuccess); wait_for(core, &authorized, 1);
    CHECK(location->startUpdates(10) == kTKPStatusSuccess); wait_for(core, &fixes, 1);
    location->stop(); permissions->stop();
    const TKPFilesInterface *files = core->extension(kTKPFilesExtension, 1);
    CHECK(files && files->version == 1 && files->start && files->perform && files->openReference);
    const TKPMediaLibraryInterface *catalog = core->extension(kTKPMediaLibraryExtension, kTKPMediaLibraryVersion);
    CHECK(catalog && catalog->version == 1 && catalog->perform);
    CHECK(desktop->openURL && desktop->openURL("https://example.invalid/tunki-smoke") == kTKPStatusSuccess);
    char temp[] = "/tmp/tkp-chromeos-file-XXXXXX";
    int descriptor = mkstemp(temp); CHECK(descriptor >= 0); CHECK(write(descriptor, data, sizeof data) == sizeof data); close(descriptor);
    TKPFileDescriptor file = { .size = sizeof file };
    CHECK(files->open(temp, kTKPFileRead, &file) == kTKPStatusSuccess && file.seekable && file.length == sizeof data);
    uint8_t readback[sizeof data]; CHECK(read(file.descriptor, readback, sizeof readback) == sizeof readback && memcmp(readback, data, sizeof data) == 0);
    close(file.descriptor); unlink(temp);
    core->shutdown(); TKPLibraryClose(library);
    printf("ChromeOS %s service mock passed\n", argv[2]);
    return 0;
}
