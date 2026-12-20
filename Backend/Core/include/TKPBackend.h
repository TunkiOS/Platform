#ifndef TKP_BACKEND_H
#define TKP_BACKEND_H
#include "TKP.h"
#include "TKPMonitors.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The portable event loop with native SDL services when the SDL trait is
 * enabled. Platform-specific providers can copy this table and add services. */
const TKPInterface *TKPBackendGetInterface(uint32_t version);
/* A desktop service may provide native configuration independently of the
 * window system API. Its snapshot IDs and revision belong to the service;
 * the backend translates them to the PAL session's own identities. */
typedef struct TKPBackendMonitorProvider {
    TKPStatus (*read)(const TKPMonitorSnapshot **snapshot);
    void (*destroy)(const TKPMonitorSnapshot *snapshot);
    TKPMonitorResult (*configure)(const TKPMonitorRequest *request, uint64_t *transaction);
    void (*shutdown)(void);
} TKPBackendMonitorProvider;

/* Register a provider once; the active compositor selects the first available service. */
void TKPBackendSetMonitorProvider(const TKPBackendMonitorProvider *provider);
/* Invoke on the PAL event loop when a native service reports a topology change. */
void TKPBackendMonitorProviderChanged(void);
#ifdef __cplusplus
}
#endif
#endif
