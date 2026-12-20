#include "TKPWiFi.h"
#include "wifi_abi.h"
#include <CommonCrypto/CommonKeyDerivation.h>
#include <net/if.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#if __has_include(<notify.h>)
#include <notify.h>
#else
extern uint32_t notify_post(const char *name);
#endif

/* No CoreWLAN dependency: PureDarwin exposes the radio through IO80211Family.
 * Polling and completion use PAL timers so callbacks are on the host's loop. */
static TKPWiFiHandler wifi_handler;
static TKPTimerRef wifi_watch_timer;

static bool wifi_valid_interface(const char *name) {
    return name && *name && strlen(name) < sizeof(((PDWiFiRequest *)0)->interface);
}

static bool wifi_request(const char *name, bool set, int type, int index, void *buffer, uint32_t length) {
    if (!wifi_valid_interface(name)) return false;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    PDWiFiRequest request = { .type = type, .index = index, .length = length, .buffer = buffer };
    memcpy(request.interface, name, strlen(name) + 1);
    bool result = ioctl(fd, set ? PD_WIFI_SET : PD_WIFI_GET, &request) == 0;
    close(fd);
    return result;
}

static int wifi_state(const char *name) {
    PDWiFiValue state = { .version = PD_WIFI_VERSION };
    return wifi_request(name, false, PD_WIFI_STATE, 0, &state, sizeof state) ? (int)state.value : -1;
}

static size_t wifi_interface_names(char ***out) {
    if (!out) return 0;
    *out = NULL;
    struct if_nameindex *interfaces = if_nameindex();
    if (!interfaces) return 0;
    size_t count = 0;
    char **names = NULL;
    for (struct if_nameindex *item = interfaces; item->if_index; item++) {
        if (wifi_state(item->if_name) < 0) continue;
        char *name = strdup(item->if_name);
        if (!name) break;
        char **next = realloc(names, (count + 1) * sizeof *names);
        if (!next) { free(name); break; }
        names = next;
        names[count++] = name;
    }
    if_freenameindex(interfaces);
    *out = names;
    return count;
}

static void wifi_mac(const uint8_t bytes[6], char output[18]) {
    snprintf(output, 18, "%02x:%02x:%02x:%02x:%02x:%02x",
             bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5]);
}

static char *wifi_hardware_address(const char *name) {
    PDWiFiAddress address = { .version = PD_WIFI_VERSION };
    if (!wifi_request(name, false, PD_WIFI_ADDRESS, 0, &address, sizeof address)) return NULL;
    char text[18];
    wifi_mac(address.bytes, text);
    return strdup(text);
}

static bool wifi_power(const char *name) {
    PDWiFiValue power = { .version = PD_WIFI_VERSION };
    return wifi_request(name, false, PD_WIFI_POWER, 0, &power, sizeof power) && power.value != 0;
}

static void wifi_changed(void) {
    notify_post("org.puredarwin.wifi.changed");
}

static TKPStatus wifi_set_power(const char *name, bool on) {
    if (!wifi_valid_interface(name)) return kTKPStatusInvalid;
    PDWiFiValue power = { .version = PD_WIFI_VERSION, .value = on };
    if (!wifi_request(name, true, PD_WIFI_POWER, 0, &power, sizeof power)) return kTKPStatusUnavailable;
    wifi_changed();
    return kTKPStatusSuccess;
}

static TKPWiFiSecurity wifi_security(uint32_t authentication) {
    if (authentication & PD_WIFI_WPA2) return kTKPWiFiSecurityWPA2Personal;
    if (authentication & PD_WIFI_WPA) return kTKPWiFiSecurityWPAPersonal;
    if (authentication & PD_WIFI_WEP) return kTKPWiFiSecurityWEP;
    return kTKPWiFiSecurityOpen;
}

static TKPWiFiBand wifi_band(PDWiFiChannel channel) {
    if (channel.flags & PD_WIFI_2GHZ) return kTKPWiFiBand2GHz;
    if (channel.flags & PD_WIFI_5GHZ) return kTKPWiFiBand5GHz;
    return kTKPWiFiBandUnknown;
}

/* SSIDs are octet strings in 802.11; the PAL exposes only UTF-8 C strings. */
static bool wifi_valid_ssid(const uint8_t *bytes, size_t length) {
    if (!length || length > 32) return false;
    for (size_t i = 0; i < length; i++) {
        uint8_t first = bytes[i];
        if (!first) return false;
        if (first < 0x80) continue;
        unsigned continuation;
        uint8_t lower = 0x80, upper = 0xbf;
        if (first >= 0xc2 && first <= 0xdf) continuation = 1;
        else if (first >= 0xe0 && first <= 0xef) {
            continuation = 2;
            if (first == 0xe0) lower = 0xa0;
            if (first == 0xed) upper = 0x9f;
        } else if (first >= 0xf0 && first <= 0xf4) {
            continuation = 3;
            if (first == 0xf0) lower = 0x90;
            if (first == 0xf4) upper = 0x8f;
        } else return false;
        if (length - i <= continuation || bytes[i + 1] < lower || bytes[i + 1] > upper) return false;
        for (unsigned j = 0; j < continuation; j++) {
            uint8_t byte = bytes[++i];
            if (byte < 0x80 || byte > 0xbf) return false;
        }
    }
    return true;
}

static bool wifi_link(const char *name, PDWiFiSSID *ssid, PDWiFiAddress *bssid, PDWiFiSignal *signal) {
    if (wifi_state(name) != PD_WIFI_RUNNING) return false;
    if (!wifi_request(name, false, PD_WIFI_SSID, 0, ssid, sizeof *ssid) || !wifi_valid_ssid(ssid->bytes, ssid->length) ||
        !wifi_request(name, false, PD_WIFI_BSSID, 0, bssid, sizeof *bssid)) return false;
    wifi_request(name, false, PD_WIFI_RSSI, 0, signal, sizeof *signal);
    return true;
}

static bool wifi_current(const char *name, TKPWiFiNetwork *network, char *ssidBuffer, size_t ssidCapacity,
                         char *bssidBuffer, size_t bssidCapacity) {
    if (!network || network->size < sizeof *network || !ssidBuffer || !bssidBuffer || bssidCapacity < 18) return false;
    PDWiFiSSID ssid = { .version = PD_WIFI_VERSION };
    PDWiFiAddress bssid = { .version = PD_WIFI_VERSION };
    PDWiFiChannel channel = { .version = PD_WIFI_VERSION };
    PDWiFiSignal signal = { .version = PD_WIFI_VERSION };
    if (!wifi_link(name, &ssid, &bssid, &signal) || ssidCapacity <= ssid.length) return false;
    wifi_request(name, false, PD_WIFI_CHANNEL, 0, &channel, sizeof channel);
    memcpy(ssidBuffer, ssid.bytes, ssid.length);
    ssidBuffer[ssid.length] = 0;
    wifi_mac(bssid.bytes, bssidBuffer);
    /* The driver's current link does not expose its authentication mode. A
     * cached scan entry for the actual BSSID identifies it if available. */
    TKPWiFiSecurity security = kTKPWiFiSecurityOpen;
    for (int index = 0; index < 4096; index++) {
        PDWiFiScanResult entry = { .version = PD_WIFI_VERSION };
        if (!wifi_request(name, false, PD_WIFI_SCAN_RESULT, index, &entry, sizeof entry)) break;
        if (memcmp(entry.bssid, bssid.bytes, sizeof entry.bssid) == 0) {
            security = wifi_security(entry.authentication);
            break;
        }
    }
    *network = (TKPWiFiNetwork){ .size = sizeof *network, .ssid = ssidBuffer, .bssid = bssidBuffer,
        .rssi = signal.rssi, .channel = channel.number, .band = wifi_band(channel), .security = security };
    return true;
}

/* Match the native menu/autojoin daemon's coordination markers. A regular
 * application may not have access to the directory; the ioctl is authoritative. */
#define WIFI_JOIN_MARK "/var/run/org.puredarwin.wifi/joining"
#define WIFI_LEFT_MARK "/var/run/org.puredarwin.wifi/left"
static bool wifi_mark(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0660);
    if (fd < 0) return false;
    bool ok = futimens(fd, NULL) == 0;
    close(fd);
    return ok;
}

typedef struct WifiOperation {
    struct WifiOperation *next;
    TKPTimerRef timer;
    uint64_t request;
    double deadline;
    bool joining, marked, cancelled;
    char interface[16], ssid[33];
} WifiOperation;
static WifiOperation *wifi_operations;

static WifiOperation *wifi_operation(const char *name) {
    for (WifiOperation *op = wifi_operations; op; op = op->next)
        if (strcmp(op->interface, name) == 0) return op;
    return NULL;
}

static void wifi_remove_operation(WifiOperation *op) {
    WifiOperation **link = &wifi_operations;
    while (*link != op) link = &(*link)->next;
    *link = op->next;
    backend->timerCancel(op->timer);
    if (op->marked) unlink(WIFI_JOIN_MARK);
}

static void wifi_scan_result(WifiOperation *op, TKPStatus status) {
    TKPWiFiNetwork *networks = NULL;
    size_t count = 0;
    if (status == kTKPStatusSuccess) {
        for (int index = 0; index < 4096; index++) {
            PDWiFiScanResult entry = { .version = PD_WIFI_VERSION };
            if (!wifi_request(op->interface, false, PD_WIFI_SCAN_RESULT, index, &entry, sizeof entry)) break;
            if (!wifi_valid_ssid(entry.ssid, entry.ssidLength)) continue;
            char *ssid = strndup((const char *)entry.ssid, entry.ssidLength);
            char *bssid = malloc(18);
            if (!ssid || !bssid) { free(ssid); free(bssid); status = kTKPStatusNoMemory; break; }
            TKPWiFiNetwork *next = realloc(networks, (count + 1) * sizeof *networks);
            if (!next) { free(ssid); free(bssid); status = kTKPStatusNoMemory; break; }
            networks = next;
            wifi_mac(entry.bssid, bssid);
            networks[count++] = (TKPWiFiNetwork){ .size = sizeof(TKPWiFiNetwork), .ssid = ssid, .bssid = bssid,
                .rssi = entry.rssi, .channel = entry.channel.number, .band = wifi_band(entry.channel),
                .security = wifi_security(entry.authentication) };
        }
    }
    if (wifi_handler.scanFinished)
        wifi_handler.scanFinished(wifi_handler.context, op->request, op->interface,
            status == kTKPStatusSuccess ? networks : NULL, status == kTKPStatusSuccess ? count : 0, status);
    for (size_t i = 0; i < count; i++) { free((void *)networks[i].ssid); free((void *)networks[i].bssid); }
    free(networks);
}

static void wifi_complete(WifiOperation *op, TKPStatus status) {
    wifi_remove_operation(op);
    if (op->joining) {
        if (status == kTKPStatusSuccess) wifi_changed();
        if (wifi_handler.joinFinished) wifi_handler.joinFinished(wifi_handler.context, op->request, op->interface, status);
    } else {
        wifi_scan_result(op, status);
    }
    free(op);
}

static void wifi_operation_tick(void *context) {
    WifiOperation *op = context;
    if (op->cancelled || !wifi_power(op->interface)) { wifi_complete(op, kTKPStatusUnavailable); return; }
    if (!op->joining) {
        if (backend->monotonicTime() >= op->deadline) wifi_complete(op, kTKPStatusSuccess);
        return;
    }
    PDWiFiSSID ssid = { .version = PD_WIFI_VERSION };
    if (wifi_state(op->interface) == PD_WIFI_RUNNING &&
        wifi_request(op->interface, false, PD_WIFI_SSID, 0, &ssid, sizeof ssid) &&
        ssid.length == strlen(op->ssid) && memcmp(ssid.bytes, op->ssid, ssid.length) == 0) {
        wifi_complete(op, kTKPStatusSuccess);
    } else if (backend->monotonicTime() >= op->deadline) {
        wifi_request(op->interface, true, PD_WIFI_DISASSOCIATE, 0, NULL, 0);
        wifi_complete(op, kTKPStatusUnavailable);
    }
}

static TKPStatus wifi_begin_operation(const char *name, uint64_t request, bool joining, WifiOperation **out) {
    if (!wifi_valid_interface(name)) return kTKPStatusInvalid;
    if (!darwin_started || !wifi_power(name) || wifi_operation(name)) return kTKPStatusUnavailable;
    int state = wifi_state(name);
    if (state < 0 || state == PD_WIFI_AUTHENTICATING || state == PD_WIFI_ASSOCIATING) return kTKPStatusUnavailable;
    /* PureDarwin coordinates scans and associations across its Wi-Fi clients
     * with a single join marker. Avoid retuning while another client joins. */
    struct stat marker;
    if (stat(WIFI_JOIN_MARK, &marker) == 0 && time(NULL) - marker.st_mtime < 60) return kTKPStatusUnavailable;
    for (WifiOperation *pending = wifi_operations; pending; pending = pending->next)
        if (pending->joining || joining) return kTKPStatusUnavailable;
    WifiOperation *op = calloc(1, sizeof *op);
    if (!op) return kTKPStatusNoMemory;
    op->request = request;
    op->joining = joining;
    memcpy(op->interface, name, strlen(name) + 1);
    op->deadline = backend->monotonicTime() + (joining ? 45 : 4);
    TKPStatus status = backend->timerCreate(0.25, true, wifi_operation_tick, op, &op->timer);
    if (status != kTKPStatusSuccess) { free(op); return status; }
    op->next = wifi_operations;
    wifi_operations = op;
    *out = op;
    return kTKPStatusSuccess;
}

static TKPStatus wifi_scan(uint64_t request, const char *name) {
    WifiOperation *op;
    TKPStatus status = wifi_begin_operation(name, request, false, &op);
    if (status != kTKPStatusSuccess) return status;
    PDWiFiSSID scan = { .version = PD_WIFI_VERSION };
    if (wifi_request(name, true, PD_WIFI_SCAN, 0, &scan, sizeof scan)) return kTKPStatusSuccess;
    wifi_remove_operation(op);
    free(op);
    return kTKPStatusUnavailable;
}

static TKPStatus wifi_join(uint64_t request, const char *name, const char *ssid, const char *passphrase) {
    if (!ssid || !wifi_valid_ssid((const uint8_t *)ssid, strlen(ssid))) return kTKPStatusInvalid;
    PDWiFiAssociation association = { .version = PD_WIFI_VERSION, .ssidLength = (uint32_t)strlen(ssid) };
    memcpy(association.ssid, ssid, association.ssidLength);
    if (passphrase) {
        size_t length = strlen(passphrase);
        if (length < 8 || length > 63) return kTKPStatusInvalid;
        if (CCKeyDerivationPBKDF(kCCPBKDF2, passphrase, length, association.ssid, association.ssidLength,
                               kCCPRFHmacAlgSHA1, 4096, association.key, 32) != 0) {
            volatile uint8_t *key = association.key;
            for (size_t index = 0; index < sizeof association.key; index++) key[index] = 0;
            return kTKPStatusUnavailable;
        }
        association.keyLength = 32;
        association.authentication = PD_WIFI_WPA2;
    }
    WifiOperation *op;
    TKPStatus status = wifi_begin_operation(name, request, true, &op);
    if (status == kTKPStatusSuccess) {
        memcpy(op->ssid, ssid, association.ssidLength + 1);
        op->marked = wifi_mark(WIFI_JOIN_MARK);
        if (wifi_request(name, true, PD_WIFI_ASSOCIATE, 0, &association, sizeof association)) {
            unlink(WIFI_LEFT_MARK);
        } else {
            wifi_remove_operation(op);
            free(op);
            status = kTKPStatusUnavailable;
        }
    }
    /* Erase derived credentials even when starting the request failed. */
    volatile uint8_t *key = association.key;
    for (size_t index = 0; index < sizeof association.key; index++) key[index] = 0;
    return status;
}

static void wifi_leave(const char *name) {
    if (!wifi_valid_interface(name)) return;
    if (wifi_request(name, true, PD_WIFI_DISASSOCIATE, 0, NULL, 0)) {
        wifi_mark(WIFI_LEFT_MARK);
        WifiOperation *op = wifi_operation(name);
        if (op && op->joining) op->cancelled = true;
        wifi_changed();
    }
}

typedef struct WifiSnapshot {
    struct WifiSnapshot *next;
    char interface[16], ssid[33], bssid[18];
    bool power;
    int32_t rssi;
} WifiSnapshot;
static WifiSnapshot *wifi_snapshots;

static void wifi_free_snapshots(WifiSnapshot *snapshot) {
    while (snapshot) { WifiSnapshot *next = snapshot->next; free(snapshot); snapshot = next; }
}

static WifiSnapshot *wifi_snapshot(const char *name, WifiSnapshot *list) {
    while (list && strcmp(list->interface, name) != 0) list = list->next;
    return list;
}

static void wifi_poll_links(void *context) {
    (void)context;
    char **names;
    size_t count = wifi_interface_names(&names);
    WifiSnapshot *current = NULL;
    for (size_t i = 0; i < count; i++) {
        WifiSnapshot *item = calloc(1, sizeof *item);
        if (item) {
            strlcpy(item->interface, names[i], sizeof item->interface);
            item->power = wifi_power(names[i]);
            PDWiFiSSID ssid = { .version = PD_WIFI_VERSION };
            PDWiFiAddress bssid = { .version = PD_WIFI_VERSION };
            PDWiFiSignal signal = { .version = PD_WIFI_VERSION };
            if (wifi_link(names[i], &ssid, &bssid, &signal)) {
                memcpy(item->ssid, ssid.bytes, ssid.length);
                wifi_mac(bssid.bytes, item->bssid);
                item->rssi = signal.rssi;
            }
            item->next = current;
            current = item;
        }
        free(names[i]);
    }
    free(names);
    WifiSnapshot *previous = wifi_snapshots;
    wifi_snapshots = current;
    /* The handler may stop monitoring in a callback, so notification uses
     * names copied independently of the live snapshot list. */
    char (*changed)[16] = NULL;
    size_t changes = 0;
    for (WifiSnapshot *item = current; item; item = item->next) {
        WifiSnapshot *old = wifi_snapshot(item->interface, previous);
        if (old && old->power == item->power && old->rssi == item->rssi &&
            strcmp(old->ssid, item->ssid) == 0 && strcmp(old->bssid, item->bssid) == 0) continue;
        char (*next)[16] = realloc(changed, (changes + 1) * sizeof *changed);
        if (!next) break;
        changed = next;
        memcpy(changed[changes++], item->interface, 16);
    }
    for (WifiSnapshot *item = previous; item; item = item->next) {
        if (wifi_snapshot(item->interface, current)) continue;
        char (*next)[16] = realloc(changed, (changes + 1) * sizeof *changed);
        if (!next) break;
        changed = next;
        memcpy(changed[changes++], item->interface, 16);
    }
    wifi_free_snapshots(previous);
    for (size_t i = 0; i < changes && wifi_handler.linkChanged; i++)
        wifi_handler.linkChanged(wifi_handler.context, changed[i]);
    free(changed);
}

static void wifi_reset(void) {
    if (wifi_watch_timer) { backend->timerCancel(wifi_watch_timer); wifi_watch_timer = NULL; }
    while (wifi_operations) {
        WifiOperation *op = wifi_operations;
        wifi_remove_operation(op);
        free(op);
    }
    wifi_free_snapshots(wifi_snapshots);
    wifi_snapshots = NULL;
    memset(&wifi_handler, 0, sizeof wifi_handler);
}

static void wifi_set_handler(const TKPWiFiHandler *handler) {
    wifi_reset();
    if (!darwin_started || !handler || handler->size < offsetof(TKPWiFiHandler, scanFinished)) return;
    memcpy(&wifi_handler, handler, handler->size < sizeof wifi_handler ? handler->size : sizeof wifi_handler);
    if (wifi_handler.linkChanged) backend->timerCreate(1, true, wifi_poll_links, NULL, &wifi_watch_timer);
}

static const TKPWiFiInterface darwin_wifi = {
    .size = sizeof(TKPWiFiInterface), .version = kTKPWiFiVersion,
    .setHandler = wifi_set_handler, .interfaceNames = wifi_interface_names, .hardwareAddress = wifi_hardware_address,
    .power = wifi_power, .setPower = wifi_set_power, .scan = wifi_scan, .join = wifi_join,
    .leave = wifi_leave, .currentNetwork = wifi_current,
};
