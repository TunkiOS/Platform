#ifndef TKP_LINUX_CORE_H
#define TKP_LINUX_CORE_H
#include "TKP.h"
#include "TKPDesktop.h"
#include "TKPWiFi.h"

__attribute__((visibility("default")))
const TKPInterface *TKPLinuxGetInterface(uint32_t version);
__attribute__((visibility("default")))
void TKPLinuxSetDBusExtensions(const TKPDesktopInterface *desktop, const TKPWiFiInterface *wifi);
#endif
