/*
 * Wi-Fi for a platform: the interfaces, their power, scanning, joining and
 * leaving networks, and the network an interface is on. An optional
 * extension of the platform layer, named "org.tunki.wifi": a platform without a Wi-Fi
 * interface, or without a backend yet, returns null for it.
 * Handler callbacks run inside `pumpEvents`.
 */
#ifndef TKP_WIFI_H
#define TKP_WIFI_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPWiFiExtension "org.tunki.wifi"
#define kTKPWiFiVersion 1
#define kTKPWiFiJoinModesVersion 2

typedef TKP_ENUM(int32_t, TKPWiFiSecurity) {
    kTKPWiFiSecurityOpen = 0,
    kTKPWiFiSecurityWEP = 1,
    kTKPWiFiSecurityWPAPersonal = 2,
    kTKPWiFiSecurityWPA2Personal = 3,
    kTKPWiFiSecurityWPA3Personal = 4,
    kTKPWiFiSecurityEnterprise = 5,
};

typedef TKP_ENUM(int32_t, TKPWiFiBand) {
    kTKPWiFiBandUnknown = 0,
    kTKPWiFiBand2GHz = 1,
    kTKPWiFiBand5GHz = 2,
    kTKPWiFiBand6GHz = 3,
};

/** A network seen in a scan, or the one an interface is on. Strings are valid for the callback only. */
typedef struct TKPWiFiNetwork {
    uint32_t size;
    const char *ssid;
    /** The access point's address, as text. */
    const char *bssid;
    int32_t rssi;
    uint32_t channel;
    TKPWiFiBand band;
    TKPWiFiSecurity security;
} TKPWiFiNetwork;

typedef struct TKPWiFiHandler {
    uint32_t size;
    void *context;
    /** A scan finished, with the networks it found. */
    void (*scanFinished)(void *context, uint64_t request, const char *interface, const TKPWiFiNetwork *networks, size_t count, TKPStatus status);
    /** A join request finished. */
    void (*joinFinished)(void *context, uint64_t request, const char *interface, TKPStatus status);
    /** The power or the network of an interface changed. */
    void (*linkChanged)(void *context, const char *interface);
} TKPWiFiHandler;

typedef TKP_ENUM(int32_t, TKPWiFiJoinMode) {
    kTKPWiFiJoinSystem = 0,
    kTKPWiFiJoinLocal = 1,
};

typedef struct TKPWiFiInterface {
    uint32_t size;
    uint32_t version;

    void (*setHandler)(const TKPWiFiHandler *handler);

    /** The names of the Wi-Fi interfaces; the array and its strings are released with the core table's `free`. */
    size_t (*interfaceNames)(char ***names);
    /** An interface's hardware address, as text, released with `free`. */
    char *(*hardwareAddress)(const char *interface);

    bool (*power)(const char *interface);
    TKPStatus (*setPower)(const char *interface, bool on);

    TKPStatus (*scan)(uint64_t request, const char *interface);
    /** Joins a network; the passphrase is null for an open one. */
    TKPStatus (*join)(uint64_t request, const char *interface, const char *ssid, const char *passphrase);
    void (*leave)(const char *interface);
    /** The network the interface is on; false when it is on none. */
    bool (*currentNetwork)(const char *interface, TKPWiFiNetwork *network, char *ssidBuffer, size_t ssidCapacity, char *bssidBuffer, size_t bssidCapacity);
    /** Version 2: explicit join mode. Local joins are owned by their request token.
     * joinFinished reports when the selected network is actually available. */
    TKPStatus (*joinWithMode)(uint64_t request, const char *interface, const char *ssid, const char *passphrase, TKPWiFiJoinMode mode);
    /** Binds a socket to a successfully joined app-local network without changing other sockets. */
    TKPStatus (*bindSocket)(uint64_t request, int descriptor);
    void (*leaveRequest)(uint64_t request);
} TKPWiFiInterface;

#ifdef __cplusplus
}
#endif

#endif
