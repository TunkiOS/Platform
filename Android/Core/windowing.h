#ifndef TKP_ANDROID_WINDOWING_H
#define TKP_ANDROID_WINDOWING_H
#include "TKPAndroidCore.h"
#if defined(__ANDROID__) && defined(TKP_ANDROID_CORE)
TKPStatus TKPAndroidWindowsInitialize(void);
void TKPAndroidWindowsShutdown(void);
size_t TKPAndroidWindowsDrain(void);
void TKPAndroidDeliverNativeEvent(const TKPEvent *event);
void TKPAndroidWindowsConfigure(TKPInterface *table);
const void *TKPAndroidWindowsExtension(const char *name, uint32_t version);
#endif
#endif
