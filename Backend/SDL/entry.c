#include "TKPBackend.h"

__attribute__((visibility("default")))
const TKPInterface *TKPGetInterface(uint32_t version) {
#ifdef TKP_SDL
    return TKPBackendGetInterface(version);
#else
    (void)version;
    return NULL;
#endif
}
