/* Drive the real Darwin Wi-Fi provider against an emulated IO80211Family
 * interface. No actual radio, kernel ioctl or system markers are modified. */
#include "TKP.h"
#include "../Darwin/wifi_abi.h"
#include <net/if.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#if __has_include(<notify.h>)
#include <notify.h>
#endif
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static const char *const interface_name = "en9";
static const uint8_t address[] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06 };
static bool powered = true, join_marker, left_marker;
static uint32_t driver_state = 0;
static const char *linked_ssid;
static unsigned scans, joins, leaves, notifications;
static PDWiFiAssociation association;
static bool reject_scan;

static int mock_socket(int domain, int type, int protocol) {
    CHECK(domain == AF_INET && type == SOCK_DGRAM && protocol == 0);
    return 10;
}
static int mock_close(int fd) { CHECK(fd == 10 || fd == 20); return 0; }
static int mock_ioctl(int fd, unsigned long command, PDWiFiRequest *request) {
    CHECK(fd == 10);
    if (strcmp(request->interface, interface_name) != 0) return -1;
    if (command == PD_WIFI_SET) {
        switch (request->type) {
        case PD_WIFI_POWER:
            CHECK(request->length == sizeof(PDWiFiValue));
            powered = ((PDWiFiValue *)request->buffer)->value != 0;
            return 0;
        case PD_WIFI_SCAN:
            CHECK(request->length == sizeof(PDWiFiSSID));
            if (reject_scan) return -1;
            scans++;
            return 0;
        case PD_WIFI_ASSOCIATE:
            CHECK(request->length == sizeof association);
            association = *(PDWiFiAssociation *)request->buffer;
            joins++;
            driver_state = PD_WIFI_AUTHENTICATING;
            return 0;
        case PD_WIFI_DISASSOCIATE:
            CHECK(!request->length && !request->buffer);
            driver_state = 0;
            linked_ssid = NULL;
            leaves++;
            return 0;
        default: return -1;
        }
    }
    CHECK(command == PD_WIFI_GET);
    switch (request->type) {
    case PD_WIFI_POWER: ((PDWiFiValue *)request->buffer)->value = powered; return 0;
    case PD_WIFI_STATE: ((PDWiFiValue *)request->buffer)->value = driver_state; return 0;
    case PD_WIFI_ADDRESS:
    case PD_WIFI_BSSID:
        memcpy(((PDWiFiAddress *)request->buffer)->bytes, address, sizeof address);
        return 0;
    case PD_WIFI_CHANNEL:
        *(PDWiFiChannel *)request->buffer = (PDWiFiChannel){PD_WIFI_VERSION, 36, PD_WIFI_5GHZ};
        return 0;
    case PD_WIFI_RSSI: ((PDWiFiSignal *)request->buffer)->rssi = -42; return 0;
    case PD_WIFI_SSID: {
        if (!linked_ssid) return -1;
        PDWiFiSSID *ssid = request->buffer;
        ssid->length = (uint32_t)strlen(linked_ssid);
        memcpy(ssid->bytes, linked_ssid, ssid->length);
        return 0;
    }
    case PD_WIFI_SCAN_RESULT: {
        PDWiFiScanResult *entry = request->buffer;
        CHECK(request->length == sizeof *entry);
        if (request->index > 1) return -1;
        entry->channel = (PDWiFiChannel){PD_WIFI_VERSION, 36, PD_WIFI_5GHZ};
        entry->rssi = -42;
        memcpy(entry->bssid, address, sizeof address);
        entry->authentication = PD_WIFI_WPA2;
        if (request->index == 0) { entry->ssidLength = 4; memcpy(entry->ssid, "IEEE", 4); }
        else { entry->ssidLength = 1; entry->ssid[0] = 0xff; }
        return 0;
    }
    default: return -1;
    }
}
static struct if_nameindex *mock_interfaces(void) {
    static struct if_nameindex names[] = {{1, "lo0"}, {2, "en9"}, {0, NULL}};
    return names;
}
static void mock_free_interfaces(struct if_nameindex *names) { CHECK(names == mock_interfaces()); }
static bool *marker(const char *path) {
    if (strcmp(path, "/var/run/org.puredarwin.wifi/joining") == 0) return &join_marker;
    CHECK(strcmp(path, "/var/run/org.puredarwin.wifi/left") == 0);
    return &left_marker;
}
static int mock_stat(const char *path, struct stat *value) {
    if (!*marker(path)) return -1;
    value->st_mtime = time(NULL);
    return 0;
}
static int mock_open(const char *path, int flags, mode_t mode) {
    (void)flags; (void)mode;
    *marker(path) = true;
    return 20;
}
static int mock_unlink(const char *path) { *marker(path) = false; return 0; }
static int mock_futimens(int fd, const struct timespec *times) { CHECK(fd == 20 && !times); return 0; }
static uint32_t mock_notify(const char *name) {
    CHECK(strcmp(name, "org.puredarwin.wifi.changed") == 0);
    notifications++;
    return 0;
}

/* The provider uses the core timer API. Advance its clock deterministically. */
static double clock_now;
static double mock_time(void) { return clock_now; }
struct __TKPTimer { void (*callback)(void *); void *context; bool active; };
static struct __TKPTimer timer_slot;
static TKPStatus mock_timer_create(double interval, bool repeats, void (*callback)(void *), void *context, TKPTimerRef *timer) {
    CHECK((interval == 0.25 || interval == 1) && repeats && !timer_slot.active);
    timer_slot = (struct __TKPTimer){callback, context, true};
    *timer = &timer_slot;
    return kTKPStatusSuccess;
}
static void mock_timer_cancel(TKPTimerRef timer) { CHECK(timer == &timer_slot && timer->active); timer->active = false; }
static const TKPInterface fake_backend = {.monotonicTime = mock_time, .timerCreate = mock_timer_create, .timerCancel = mock_timer_cancel};
static const TKPInterface *backend = &fake_backend;
static bool darwin_started = true;
static void advance(double seconds) {
    clock_now += seconds;
    if (timer_slot.active) timer_slot.callback(timer_slot.context);
}

#define socket mock_socket
#define close mock_close
#define ioctl mock_ioctl
#define if_nameindex() mock_interfaces()
#define if_freenameindex mock_free_interfaces
#define stat(...) mock_stat(__VA_ARGS__)
#define open(...) mock_open(__VA_ARGS__)
#define unlink mock_unlink
#define futimens mock_futimens
#define notify_post mock_notify
#include "../Darwin/wifi.inc"

static unsigned scans_finished, joins_finished, links_changed;
static uint64_t last_request;
static TKPStatus last_status;
static void scan_finished(void *context, uint64_t request, const char *name, const TKPWiFiNetwork *networks, size_t count, TKPStatus status) {
    (void)context;
    CHECK(strcmp(name, interface_name) == 0);
    last_request = request;
    last_status = status;
    scans_finished++;
    if (status == kTKPStatusSuccess) {
        CHECK(count == 1 && strcmp(networks[0].ssid, "IEEE") == 0);
        CHECK(strcmp(networks[0].bssid, "01:02:03:04:05:06") == 0);
        CHECK(networks[0].security == kTKPWiFiSecurityWPA2Personal && networks[0].band == kTKPWiFiBand5GHz);
        CHECK(networks[0].channel == 36 && networks[0].rssi == -42);
    } else CHECK(!networks && count == 0);
}
static void join_finished(void *context, uint64_t request, const char *name, TKPStatus status) {
    (void)context;
    CHECK(strcmp(name, interface_name) == 0);
    last_request = request;
    last_status = status;
    joins_finished++;
}
static void link_changed(void *context, const char *name) {
    (void)context;
    CHECK(strcmp(name, interface_name) == 0);
    links_changed++;
}

int main(void) {
    const TKPWiFiInterface *wifi = &darwin_wifi;
    TKPWiFiHandler handler = {.size = sizeof handler, .scanFinished = scan_finished, .joinFinished = join_finished};
    wifi->setHandler(&handler);
    char **names = NULL;
    CHECK(wifi->interfaceNames(&names) == 1 && strcmp(names[0], interface_name) == 0);
    free(names[0]); free(names);
    char *mac = wifi->hardwareAddress(interface_name);
    CHECK(mac && strcmp(mac, "01:02:03:04:05:06") == 0);
    free(mac);
    CHECK(wifi->setPower(interface_name, false) == kTKPStatusSuccess && !wifi->power(interface_name));
    CHECK(wifi->scan(1, interface_name) == kTKPStatusUnavailable);
    CHECK(wifi->setPower(interface_name, true) == kTKPStatusSuccess && notifications == 2);
    driver_state = PD_WIFI_AUTHENTICATING;
    CHECK(wifi->scan(1, interface_name) == kTKPStatusUnavailable);
    driver_state = 0;
    join_marker = true;
    CHECK(wifi->scan(1, interface_name) == kTKPStatusUnavailable);
    join_marker = false;
    reject_scan = true;
    CHECK(wifi->scan(1, interface_name) == kTKPStatusUnavailable && !timer_slot.active);
    reject_scan = false;
    CHECK(wifi->scan(1, interface_name) == kTKPStatusSuccess && scans == 1);
    CHECK(wifi->join(2, interface_name, "IEEE", "password") == kTKPStatusUnavailable);
    advance(3.9);
    CHECK(scans_finished == 0);
    advance(0.2);
    CHECK(scans_finished == 1 && last_request == 1 && last_status == kTKPStatusSuccess && !timer_slot.active);

    /* Published WPA2 PBKDF2 example, with no real network or credentials. */
    const uint8_t expected_key[] = {0xf4,0x2c,0x6f,0xc5,0x2d,0xf0,0xeb,0xef,0x9e,0xbb,0x4b,0x90,0xb3,0x8a,0x5f,0x90,
                                    0x2e,0x83,0xfe,0x1b,0x13,0x5a,0x70,0xe2,0x3a,0xed,0x76,0x2e,0x97,0x10,0xa1,0x2e};
    CHECK(wifi->join(2, interface_name, "IEEE", "short") == kTKPStatusInvalid);
    CHECK(wifi->join(2, interface_name, "IEEE", "password") == kTKPStatusSuccess && joins == 1 && join_marker);
    CHECK(association.ssidLength == 4 && memcmp(association.ssid, "IEEE", 4) == 0);
    CHECK(association.authentication == PD_WIFI_WPA2 && association.keyLength == 32);
    CHECK(memcmp(association.key, expected_key, sizeof expected_key) == 0);
    advance(0.25);
    CHECK(joins_finished == 0);
    driver_state = PD_WIFI_RUNNING;
    linked_ssid = "IEEE";
    advance(0.25);
    CHECK(joins_finished == 1 && last_request == 2 && last_status == kTKPStatusSuccess && !join_marker);
    TKPWiFiNetwork network = {.size = sizeof network};
    char ssid[33], bssid[18];
    CHECK(wifi->currentNetwork(interface_name, &network, ssid, sizeof ssid, bssid, sizeof bssid));
    CHECK(strcmp(network.ssid, "IEEE") == 0 && network.security == kTKPWiFiSecurityWPA2Personal);

    wifi->leave(interface_name);
    CHECK(left_marker && leaves == 1 && !wifi->currentNetwork(interface_name, &network, ssid, sizeof ssid, bssid, sizeof bssid));
    CHECK(wifi->join(3, interface_name, "Open", NULL) == kTKPStatusSuccess && joins == 2 && !left_marker && join_marker);
    CHECK(association.authentication == 0 && association.keyLength == 0);
    advance(46);
    CHECK(joins_finished == 2 && last_request == 3 && last_status == kTKPStatusUnavailable && !join_marker && leaves == 2);

    handler.linkChanged = link_changed;
    wifi->setHandler(&handler);
    advance(1);
    CHECK(links_changed == 1);
    advance(1);
    CHECK(links_changed == 1);
    CHECK(wifi->setPower(interface_name, false) == kTKPStatusSuccess);
    advance(1);
    CHECK(links_changed == 2);
    wifi->setHandler(NULL);
    CHECK(!timer_slot.active);
    puts("Darwin Wi-Fi wire and asynchronous operation tests passed");
    return 0;
}
