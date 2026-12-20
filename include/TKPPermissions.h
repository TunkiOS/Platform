/*
 * One place to ask for the person's permission to use a capability, and to
 * learn the answer, whatever the system's own way of asking is. An optional
 * extension named "org.tunki.permissions". Extensions that need a permission
 * (location, Bluetooth, notifications, a microphone) do not ask on their own;
 * the application asks here, and an extension reports `kTKPStatusUnavailable`
 * until the answer is Allowed. A platform with no permission system answers
 * Allowed for everything it has.
 * Handler callbacks run inside `pumpEvents`.
 */
#ifndef TKP_PERMISSIONS_H
#define TKP_PERMISSIONS_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPPermissionsExtension "org.tunki.permissions"
#define kTKPPermissionsVersion 1

/** What a permission is for. */
typedef TKP_ENUM(int32_t, TKPPermission) {
    kTKPPermissionLocation = 0,
    kTKPPermissionBluetooth = 1,
    kTKPPermissionNotifications = 2,
    kTKPPermissionCamera = 3,
    kTKPPermissionMicrophone = 4,
    kTKPPermissionContacts = 5,
    kTKPPermissionCalendars = 6,
    kTKPPermissionPhotos = 7,
    kTKPPermissionMotion = 8,
    kTKPPermissionLocalNetwork = 9,
    /** Nearby wireless device discovery and connection, where separately required. */
    kTKPPermissionNearbyWiFi = 10,
};

typedef TKP_ENUM(int32_t, TKPPermissionStatus) {
    /** The person has not been asked. */
    kTKPPermissionStatusNotDetermined = 0,
    /** The person said no, or a policy forbids it. */
    kTKPPermissionStatusDenied = 1,
    kTKPPermissionStatusAllowed = 2,
    /** The capability does not exist on this platform. */
    kTKPPermissionStatusUnsupported = 3,
};

typedef struct TKPPermissionsHandler {
    uint32_t size;
    void *context;
    /** A request finished, or the person changed the answer in the system's settings. */
    void (*statusChanged)(void *context, TKPPermission permission, TKPPermissionStatus status);
} TKPPermissionsHandler;

typedef struct TKPPermissionsInterface {
    uint32_t size;
    uint32_t version;
    TKPStatus (*start)(const TKPPermissionsHandler *handler);
    void (*stop)(void);
    TKPPermissionStatus (*status)(TKPPermission permission);
    /**
     * Asks the person, if the status is not determined; `statusChanged`
     * reports the answer, also when the status was already decided.
     */
    TKPStatus (*request)(TKPPermission permission);
} TKPPermissionsInterface;

#ifdef __cplusplus
}
#endif

#endif
