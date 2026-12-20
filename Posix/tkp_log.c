/*
 * The "org.tunki.log" extension for the POSIX platform library.
 *
 * Where the system has one, messages go to its own log:
 *  - On Apple systems, to the unified log, through `os_log_create` and
 *    `os_log_with_type`, which are public interface.
 *  - On Linux with systemd, to the journal. libsystemd is opened at run time
 *    and `sd_journal_sendv` is looked up by name, so the library builds
 *    without systemd headers and loads on a system without systemd. Each
 *    entry has MESSAGE, PRIORITY and, when the log has them,
 *    SYSLOG_IDENTIFIER (the subsystem), TKP_SUBSYSTEM and TKP_CATEGORY.
 *  - Anywhere else, or when the journal cannot be reached, to `syslog(3)`,
 *    with the subsystem and category in front of the message. The program's
 *    own `openlog` identity is left alone.
 *
 * Only the Apple log decides for itself which levels are kept. Elsewhere
 * every type is kept but debug, which waits for TKP_LOG_DEBUG to be set in
 * the environment to anything but empty or "0".
 *
 * For tests, `TKPPosixSetLogCapture` sends every record to a function
 * instead of the system, and makes every type enabled.
 */
#include "TKP.h"
#include "TKPLog.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__) && defined(__has_include)
#if __has_include(<os/log.h>)
#include <os/log.h>
#define TKP_LOG_OS 1
#if !defined(os_log_info_enabled)
#include <dlfcn.h>
#endif
#endif
#endif

#ifndef TKP_LOG_OS
#include <syslog.h>
#endif
#if !defined(TKP_LOG_OS) && defined(__linux__)
#include <dlfcn.h>
#include <sys/uio.h>
#define TKP_LOG_JOURNAL 1
#endif

struct __TKPLog {
    char *subsystem;
    char *category;
#ifdef TKP_LOG_OS
    os_log_t native;
#endif
};

/* ---- Capture, for tests ---- */

typedef void (*TKPPosixLogCapture)(void *context, const char *subsystem, const char *category, TKPLogType type, const char *message);

static pthread_mutex_t capture_lock = PTHREAD_MUTEX_INITIALIZER;
static TKPPosixLogCapture capture_function;
static void *capture_context;

/**
 * Sends each record this library would write to `capture` instead, with the
 * subsystem and category of its log (null when it has none), until it is
 * called again with a null function. For tests of code that logs.
 */
__attribute__((visibility("default")))
void TKPPosixSetLogCapture(TKPPosixLogCapture capture, void *context) {
    pthread_mutex_lock(&capture_lock);
    capture_function = capture;
    capture_context = context;
    pthread_mutex_unlock(&capture_lock);
}

static bool capture_get(TKPPosixLogCapture *capture, void **context) {
    pthread_mutex_lock(&capture_lock);
    *capture = capture_function;
    *context = capture_context;
    pthread_mutex_unlock(&capture_lock);
    return *capture != NULL;
}

/* ---- Backends ---- */

static bool type_valid(TKPLogType type) {
    return type == kTKPLogTypeDefault || type == kTKPLogTypeInfo || type == kTKPLogTypeDebug
        || type == kTKPLogTypeError || type == kTKPLogTypeFault;
}

#ifdef TKP_LOG_OS

static os_log_type_t os_type(TKPLogType type) {
    switch (type) {
    case kTKPLogTypeInfo: return OS_LOG_TYPE_INFO;
    case kTKPLogTypeDebug: return OS_LOG_TYPE_DEBUG;
    case kTKPLogTypeError: return OS_LOG_TYPE_ERROR;
    case kTKPLogTypeFault: return OS_LOG_TYPE_FAULT;
    default: return OS_LOG_TYPE_DEFAULT;
    }
}

#if !defined(os_log_info_enabled)
static pthread_once_t os_enabled_once = PTHREAD_ONCE_INIT;
static bool (*os_enabled_type)(os_log_t, os_log_type_t);
static bool (*os_enabled_info)(os_log_t);
static bool (*os_enabled_debug)(os_log_t);

static void os_enabled_open(void) {
    /* Some Darwin SDKs have headers from an older release than libSystem. */
    os_enabled_type = (bool (*)(os_log_t, os_log_type_t))dlsym(RTLD_DEFAULT, "os_log_type_enabled");
    os_enabled_info = (bool (*)(os_log_t))dlsym(RTLD_DEFAULT, "os_log_info_enabled");
    os_enabled_debug = (bool (*)(os_log_t))dlsym(RTLD_DEFAULT, "os_log_debug_enabled");
}
#endif

static bool backend_enabled(TKPLogRef log, TKPLogType type) {
    os_log_t native = log && log->native ? log->native : OS_LOG_DEFAULT;
#if defined(os_log_info_enabled)
    /* Modern SDKs implement the legacy level helpers using this API. */
    return os_log_type_enabled(native, os_type(type));
#else
    pthread_once(&os_enabled_once, os_enabled_open);
    if (os_enabled_type) return os_enabled_type(native, os_type(type));
    if (type == kTKPLogTypeInfo && os_enabled_info) return os_enabled_info(native);
    if (type == kTKPLogTypeDebug && os_enabled_debug) return os_enabled_debug(native);
    /* The underlying log still controls which messages are emitted. */
    return true;
#endif
}

static void backend_write(TKPLogRef log, TKPLogType type, const char *message) {
    os_log_t native = log && log->native ? log->native : OS_LOG_DEFAULT;
    os_log_with_type(native, os_type(type), "%{public}s", message);
}

static os_log_t backend_open(const char *subsystem, const char *category) {
    if (!subsystem && !category) return NULL;
    return os_log_create(subsystem ? subsystem : "", category ? category : "");
}

static void backend_close(TKPLogRef log) {
    if (log->native) os_release(log->native);
}

#else

static int syslog_priority(TKPLogType type) {
    switch (type) {
    case kTKPLogTypeInfo: return LOG_INFO;
    case kTKPLogTypeDebug: return LOG_DEBUG;
    case kTKPLogTypeError: return LOG_ERR;
    case kTKPLogTypeFault: return LOG_CRIT;
    default: return LOG_NOTICE;
    }
}

static bool backend_enabled(TKPLogRef log, TKPLogType type) {
    (void)log;
    if (type != kTKPLogTypeDebug) return true;
    const char *value = getenv("TKP_LOG_DEBUG");
    return value && value[0] && strcmp(value, "0") != 0;
}

#ifdef TKP_LOG_JOURNAL

typedef int (*journal_sendv_function)(const struct iovec *iov, int count);
static pthread_once_t journal_once = PTHREAD_ONCE_INIT;
static journal_sendv_function journal_sendv;

static void journal_open(void) {
    void *library = dlopen("libsystemd.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!library) return;
    void *symbol = dlsym(library, "sd_journal_sendv");
    if (!symbol) { dlclose(library); return; }
    /* The library stays loaded for the life of the process. */
    journal_sendv = (journal_sendv_function)symbol;
}

/* One "NAME=value" field, in memory the caller frees; the iovec points into it. */
static bool journal_field(struct iovec *field, const char *name, const char *value) {
    size_t name_length = strlen(name), value_length = strlen(value);
    char *text = malloc(name_length + 1 + value_length);
    if (!text) return false;
    memcpy(text, name, name_length);
    text[name_length] = '=';
    memcpy(text + name_length + 1, value, value_length);
    field->iov_base = text;
    field->iov_len = name_length + 1 + value_length;
    return true;
}

/* True when the journal took the entry. */
static bool journal_write(TKPLogRef log, TKPLogType type, const char *message) {
    pthread_once(&journal_once, journal_open);
    if (!journal_sendv) return false;
    struct iovec fields[5];
    int count = 0;
    char priority[16];
    snprintf(priority, sizeof priority, "%d", syslog_priority(type));
    bool ok = journal_field(&fields[count], "MESSAGE", message);
    if (ok) count++;
    if (ok) { ok = journal_field(&fields[count], "PRIORITY", priority); if (ok) count++; }
    if (ok && log && log->subsystem) {
        ok = journal_field(&fields[count], "SYSLOG_IDENTIFIER", log->subsystem); if (ok) count++;
        if (ok) { ok = journal_field(&fields[count], "TKP_SUBSYSTEM", log->subsystem); if (ok) count++; }
    }
    if (ok && log && log->category) { ok = journal_field(&fields[count], "TKP_CATEGORY", log->category); if (ok) count++; }
    bool sent = ok && journal_sendv(fields, count) == 0;
    for (int index = 0; index < count; index++) free(fields[index].iov_base);
    return sent;
}

#endif

static void backend_write(TKPLogRef log, TKPLogType type, const char *message) {
#ifdef TKP_LOG_JOURNAL
    if (journal_write(log, type, message)) return;
#endif
    const char *subsystem = log ? log->subsystem : NULL, *category = log ? log->category : NULL;
    if (subsystem && category) syslog(syslog_priority(type), "[%s:%s] %s", subsystem, category, message);
    else if (subsystem || category) syslog(syslog_priority(type), "[%s] %s", subsystem ? subsystem : category, message);
    else syslog(syslog_priority(type), "%s", message);
}

#endif

/* ---- The table ---- */

static char *copy_string(const char *text) {
    return text ? strdup(text) : NULL;
}

static TKPStatus log_create(const char *subsystem, const char *category, TKPLogRef *out) {
    if (!out) return kTKPStatusInvalid;
    struct __TKPLog *log = calloc(1, sizeof *log);
    if (!log) return kTKPStatusNoMemory;
    log->subsystem = copy_string(subsystem);
    log->category = copy_string(category);
    if ((subsystem && !log->subsystem) || (category && !log->category)) {
        free(log->subsystem);
        free(log->category);
        free(log);
        return kTKPStatusNoMemory;
    }
#ifdef TKP_LOG_OS
    log->native = backend_open(subsystem, category);
#endif
    *out = log;
    return kTKPStatusSuccess;
}

static void log_destroy(TKPLogRef log) {
    if (!log) return;
#ifdef TKP_LOG_OS
    backend_close(log);
#endif
    free(log->subsystem);
    free(log->category);
    free(log);
}

static bool log_is_enabled(TKPLogRef log, TKPLogType type) {
    if (!type_valid(type)) return false;
    TKPPosixLogCapture capture;
    void *context;
    if (capture_get(&capture, &context)) return true;
    return backend_enabled(log, type);
}

static void log_write(TKPLogRef log, TKPLogType type, const char *message) {
    if (!message || !type_valid(type)) return;
    TKPPosixLogCapture capture;
    void *context;
    if (capture_get(&capture, &context)) {
        capture(context, log ? log->subsystem : NULL, log ? log->category : NULL, type, message);
        return;
    }
    if (!backend_enabled(log, type)) return;
    backend_write(log, type, message);
}

static const TKPLogInterface log_interface = {
    .size = sizeof(TKPLogInterface),
    .version = kTKPLogVersion,
    .create = log_create,
    .destroy = log_destroy,
    .isEnabled = log_is_enabled,
    .write = log_write,
};

/* The log table; logging has no backend to be missing, so it is never null. */
const TKPLogInterface *tkp_posix_log(void) {
    return &log_interface;
}
