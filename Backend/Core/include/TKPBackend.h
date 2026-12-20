#ifndef TKP_BACKEND_H
#define TKP_BACKEND_H
#include "TKP.h"

/* The portable event loop with native SDL services when the SDL trait is
 * enabled. Platform-specific providers can copy this table and add services. */
const TKPInterface *TKPBackendGetInterface(uint32_t version);
#endif
