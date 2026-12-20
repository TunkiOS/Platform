#include "TKPAndroidCore.h"
#include "TKPBackend.h"
#include "TKPLog.h"
#include <string.h>
#if defined(__ANDROID__) && defined(TKP_ANDROID_CORE)
#include "windowing.h"
#include <android/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <jni.h>
#include <stdlib.h>
#include <stdio.h>

static const TKPInterface *backend;
static TKPInterface platform;
static TKPAndroidHooks services;
static TKPHost application_host;
void TKPAndroidDeliverNativeEvent(const TKPEvent *event) {
    if (application_host.deliverEvent) application_host.deliverEvent(application_host.context,event);
}
static pthread_once_t once = PTHREAD_ONCE_INIT;
static atomic_bool active, stopping;

#ifdef TKP_ANDROID_MEDIA
#include "TKPAudio.h"
#include "TKPMedia.h"
extern const TKPAudioInterface TKPAndroidAudio;
extern const TKPMediaInterface TKPAndroidMedia;
void TKPAndroidAudioShutdown(void);
void TKPAndroidAudioBackground(bool background);
void TKPAndroidMediaShutdown(void);
#endif
#ifdef TKP_ANDROID_SERVICES
extern TKPNetworkInterface TKPAndroidNetwork;
void TKPAndroidNetworkShutdown(void);
#endif

static void android_log(TKPLogLevel level, const char *subsystem, const char *message) {
    int priority = level == kTKPLogError ? ANDROID_LOG_ERROR : level == kTKPLogDebug ? ANDROID_LOG_DEBUG : ANDROID_LOG_INFO;
    if (message) __android_log_write(priority, subsystem ? subsystem : "TunkiPlatform", message);
}
struct __TKPLog { char *tag; };
static int log_priority(TKPLogType type) {
    switch (type) {
    case kTKPLogTypeDebug: return ANDROID_LOG_DEBUG;
    case kTKPLogTypeInfo: return ANDROID_LOG_INFO;
    case kTKPLogTypeError: return ANDROID_LOG_ERROR;
    case kTKPLogTypeFault: return ANDROID_LOG_FATAL;
    default: return ANDROID_LOG_INFO;
    }
}
static TKPStatus log_create(const char *subsystem, const char *category, TKPLogRef *out) {
    if (!out) return kTKPStatusInvalid;
    TKPLogRef log = calloc(1, sizeof *log);
    if (!log) return kTKPStatusNoMemory;
    if (asprintf(&log->tag, "%s%s%s", subsystem ? subsystem : "TunkiPlatform", category ? ":" : "", category ? category : "") < 0) { free(log); return kTKPStatusNoMemory; }
    *out = log; return kTKPStatusSuccess;
}
static void log_destroy(TKPLogRef log) { if (log) { free(log->tag); free(log); } }
static bool log_enabled(TKPLogRef log, TKPLogType type) { return __android_log_is_loggable(log_priority(type), log ? log->tag : "TunkiPlatform", ANDROID_LOG_INFO); }
static void log_write(TKPLogRef log, TKPLogType type, const char *message) { if (message && log_enabled(log, type)) __android_log_write(log_priority(type), log ? log->tag : "TunkiPlatform", message); }
static const TKPLogInterface android_log_interface = { .size = sizeof(TKPLogInterface), .version = kTKPLogVersion, .create = log_create, .destroy = log_destroy, .isEnabled = log_enabled, .write = log_write };

static TKPStatus initialize(const TKPHost *host) {
    if (atomic_load(&active) || !services.initialize) return kTKPStatusUnavailable;
    if (!host || host->size < sizeof *host || !host->deliverEvent) return kTKPStatusInvalid;
    application_host = *host;
    TKPStatus status = backend->initialize(host);
    if (status != kTKPStatusSuccess) return status;
    status = TKPAndroidWindowsInitialize();
    if (status != kTKPStatusSuccess) { backend->shutdown(); return status; }
    status = services.initialize();
    if (status != kTKPStatusSuccess) { TKPAndroidWindowsShutdown(); backend->shutdown(); return status; }
    atomic_store(&stopping, false);
    atomic_store(&active, true);
    return kTKPStatusSuccess;
}
static void shutdown(void) {
    if (!atomic_exchange(&active, false)) return;
#ifdef TKP_ANDROID_MEDIA
    TKPAndroidAudioShutdown();
    TKPAndroidMediaShutdown();
#endif
#ifdef TKP_ANDROID_SERVICES
    TKPAndroidNetworkShutdown();
#endif
    TKPAndroidWindowsShutdown();
    if (services.shutdown) services.shutdown();
    backend->shutdown();
    application_host = (TKPHost){0};
}
static size_t pump(double timeout) {
    if (!atomic_load(&active)) return 0;
    size_t count = TKPAndroidWindowsDrain();
    if (services.drain) count += services.drain();
    count += backend->pumpEvents(count ? 0 : timeout);
    if (services.drain) count += services.drain();
    count += TKPAndroidWindowsDrain();
    return count;
}
static void run(void) {
    atomic_store(&stopping, false);
    while (atomic_load(&active) && !atomic_load(&stopping)) pump(-1);
}
static void stop(void) { atomic_store(&stopping, true); if (backend) backend->stop(); }
static const void *extension(const char *name, uint32_t version) {
    if (!name || version == 0) return NULL;
    if (!strcmp(name, kTKPLogExtension)) return &android_log_interface;
#ifdef TKP_ANDROID_MEDIA
    if (!strcmp(name, kTKPAudioExtension)) return &TKPAndroidAudio;
    if (!strcmp(name, kTKPMediaExtension)) return &TKPAndroidMedia;
#else
    if (!strcmp(name, "org.tunki.audio")) return NULL; /* no unchecked microphone opening */
#endif
#ifdef TKP_ANDROID_SERVICES
    if (!strcmp(name, kTKPNetworkExtension)) return &TKPAndroidNetwork;
#endif
    const void *result = services.extension ? services.extension(name, version) : NULL;
    if (result) return result;
    if (!strcmp(name, kTKPPermissionsExtension) || !strcmp(name, "org.tunki.midi")) return NULL;
    result = TKPAndroidWindowsExtension(name, version);
    return result ? result : backend->extension(name, version);
}
static void configure(void) {
    backend = TKPBackendGetInterface(kTKPVersion);
    platform = *backend;
    platform.name = "android";
    platform.initialize = initialize;
    platform.shutdown = shutdown;
    platform.pumpEvents = pump;
    platform.run = run;
    platform.stop = stop;
    TKPAndroidWindowsConfigure(&platform);
    platform.log = android_log;
    platform.extension = extension;
}
const TKPInterface *TKPAndroidGetInterface(uint32_t version) {
    if (version < kTKPVersion) return NULL;
    pthread_once(&once, configure);
    return &platform;
}
const TKPInterface *TKPAndroidBackend(void) { pthread_once(&once, configure); return backend; }
void TKPAndroidInstallHooks(const TKPAndroidHooks *hooks) { if (hooks && !atomic_load(&active)) services = *hooks; }
void TKPAndroidWake(void) { if (atomic_load(&active)) backend->wake(); }
void TKPAndroidSetBackground(bool background) {
#ifdef TKP_ANDROID_MEDIA
    TKPAndroidAudioBackground(background);
#else
    (void)background;
#endif
}
TKPPermissionStatus TKPAndroidPermission(TKPPermission permission) { return services.permission ? services.permission(permission) : kTKPPermissionStatusUnsupported; }
JNIEXPORT void JNICALL Java_org_tunki_platform_PALHost_signal(JNIEnv *env, jclass type) { (void)env; (void)type; TKPAndroidWake(); }
#ifndef TKP_ANDROID_SERVICES
void TKPAndroidSetNetworkAdvertisement(const TKPNetworkInterface *table) { (void)table; }
#endif
#else
const TKPInterface *TKPAndroidGetInterface(uint32_t version) { (void)version; return NULL; }
const TKPInterface *TKPAndroidBackend(void) { return NULL; }
void TKPAndroidInstallHooks(const TKPAndroidHooks *hooks) { (void)hooks; }
void TKPAndroidWake(void) {}
void TKPAndroidSetBackground(bool background) { (void)background; }
TKPPermissionStatus TKPAndroidPermission(TKPPermission permission) { (void)permission; return kTKPPermissionStatusUnsupported; }
void TKPAndroidSetNetworkAdvertisement(const TKPNetworkInterface *table) { (void)table; }
#endif
