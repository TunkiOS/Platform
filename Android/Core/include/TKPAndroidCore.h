#ifndef TKP_ANDROID_CORE_H
#define TKP_ANDROID_CORE_H
#include "TKP.h"
#include "TKPPermissions.h"
#include "TKPNetwork.h"

const TKPInterface *TKPAndroidGetInterface(uint32_t version);
const TKPInterface *TKPAndroidBackend(void);

/* The Java service adapter is installed before the host initializes the PAL.
 * It is accessed only on the PAL thread. JNI callbacks wake the thread and
 * publish their result to the adapter's queue. */
typedef struct TKPAndroidHooks {
    TKPStatus (*initialize)(void);
    void (*shutdown)(void);
    size_t (*drain)(void);
    const void *(*extension)(const char *, uint32_t);
    TKPPermissionStatus (*permission)(TKPPermission);
} TKPAndroidHooks;
void TKPAndroidInstallHooks(const TKPAndroidHooks *hooks);
void TKPAndroidWake(void);
void TKPAndroidSetBackground(bool background);
TKPPermissionStatus TKPAndroidPermission(TKPPermission permission);
uint64_t TKPAndroidWindowIdentifier(TKPWindowRef window);
TKPWindowRef TKPAndroidWindowForIdentifier(uint64_t id);
void TKPAndroidSetNetworkAdvertisement(const TKPNetworkInterface *table);
#endif
