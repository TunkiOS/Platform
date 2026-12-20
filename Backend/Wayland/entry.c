#include "TKPBackend.h"
__attribute__((visibility("default")))
const TKPInterface *TKPGetInterface(uint32_t version) {
    return TKPBackendGetInterface(version);
}
