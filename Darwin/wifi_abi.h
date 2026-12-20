#ifndef TKP_DARWIN_WIFI_ABI_H
#define TKP_DARWIN_WIFI_ABI_H

#include <stdint.h>
#include <sys/ioccom.h>

/* PureDarwin IO80211Family's userspace ioctl ABI (version 1).
 * Reference: https://github.com/PureDarwin/PureDarwin/blob/5a6063e44899297b280ae8909bf5971343e716db/src/Kernel/Extensions/IO80211Family/apple80211_ioctl.h
 * The layouts below are the wire records needed by this client. */
enum {
    PD_WIFI_SSID = 1, PD_WIFI_CHANNEL = 4, PD_WIFI_BSSID = 9,
    PD_WIFI_SCAN = 10, PD_WIFI_SCAN_RESULT = 11, PD_WIFI_STATE = 13,
    PD_WIFI_RSSI = 16, PD_WIFI_POWER = 19, PD_WIFI_ASSOCIATE = 20,
    PD_WIFI_DISASSOCIATE = 22, PD_WIFI_ADDRESS = 23,
    PD_WIFI_VERSION = 1, PD_WIFI_AUTHENTICATING = 2, PD_WIFI_ASSOCIATING = 3, PD_WIFI_RUNNING = 4,
    PD_WIFI_WPA = 0x0004, PD_WIFI_WPA2 = 0x0010, PD_WIFI_WEP = 0x0100,
    PD_WIFI_2GHZ = 0x02, PD_WIFI_5GHZ = 0x04,
};

typedef struct {
    char interface[16];
    int type;
    int index;
    uint32_t length;
    void *buffer;
} PDWiFiRequest;
#define PD_WIFI_SET _IOW('i', 200, PDWiFiRequest)
#define PD_WIFI_GET _IOWR('i', 201, PDWiFiRequest)

typedef struct { uint32_t version, value; } PDWiFiValue;
typedef struct { uint32_t version, length; uint8_t bytes[32]; } PDWiFiSSID;
typedef struct { uint32_t version; uint8_t bytes[6]; } PDWiFiAddress;
typedef struct { uint32_t version, number, flags; } PDWiFiChannel;
typedef struct { uint32_t version; int32_t rssi, noise; } PDWiFiSignal;
typedef struct {
    uint32_t version;
    PDWiFiChannel channel;
    int16_t noise, rssi;
    uint16_t beaconInterval, capability;
    uint8_t bssid[6], rateCount;
    uint32_t rates[15];
    uint8_t ssidLength, ssid[32];
    uint32_t authentication, age;
} PDWiFiScanResult;
typedef struct {
    uint32_t version, authentication, ssidLength;
    uint8_t ssid[32], bssid[6];
    uint32_t keyLength;
    uint8_t key[64];
} PDWiFiAssociation;

_Static_assert(sizeof(PDWiFiScanResult) == 136, "PureDarwin scan ABI");
_Static_assert(sizeof(PDWiFiAssociation) == 120, "PureDarwin association ABI");
#endif
