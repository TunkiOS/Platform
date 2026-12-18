/*
 * Logging for a platform: a program writes messages to the system's own
 * log, each under a subsystem and a category so that they can be told apart
 * and filtered where they are read. An optional extension of the platform
 * layer, named "org.tunki.log". The core table's `log` stays for a program
 * that wants one line and no more; this extension is for one that wants the
 * levels and the grouping the system's log offers.
 *
 * The interface only emits. Reading messages back out of the system's log is
 * not part of it.
 *
 * A log is a handle made for a subsystem and a category, valid until its
 * destroy call, and may be used from any thread. A message is a finished
 * UTF-8 string; a caller that formats builds the string first. The levels
 * mean what they do in the system's own log: `kTKPLogTypeDefault` is for a
 * message worth keeping, `kTKPLogTypeInfo` for one that helps but may be
 * dropped, `kTKPLogTypeDebug` for one only a developer wants, and
 * `kTKPLogTypeError` and `kTKPLogTypeFault` for a failure of the program
 * and of the system or a broken assumption in it. A platform may keep
 * `kTKPLogTypeDebug` and `kTKPLogTypeInfo` messages off until asked, and
 * `isEnabled` says whether a message of a level would be kept.
 */
#ifndef TKP_LOG_H
#define TKP_LOG_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPLogExtension "org.tunki.log"
#define kTKPLogVersion 1

/** A log made for one subsystem and category. */
typedef struct __TKPLog *TKPLogRef;

/**
 * How serious a message is. The values are the ones the Darwin log uses for
 * its own types, so a message passes through to it unchanged.
 */
typedef TKP_ENUM(int32_t, TKPLogType) {
    kTKPLogTypeDefault = 0x00,
    kTKPLogTypeInfo = 0x01,
    kTKPLogTypeDebug = 0x02,
    kTKPLogTypeError = 0x10,
    kTKPLogTypeFault = 0x11,
};

typedef struct TKPLogInterface {
    uint32_t size;
    uint32_t version;

    /**
     * Makes a log for a subsystem, normally a reverse-DNS name such as
     * "org.tunki.audio", and a category inside it, such as "playback". Either
     * may be null, which leaves it out; with both null the log is the
     * platform's default one. The strings are copied. Fails with
     * `kTKPStatusInvalid` without a place for the result.
     */
    TKPStatus (*create)(const char *subsystem, const char *category, TKPLogRef *log);
    /** Releases a log. Releasing null is not an error. */
    void (*destroy)(TKPLogRef log);
    /** Whether a message of this type would be kept. A null log is the default one. */
    bool (*isEnabled)(TKPLogRef log, TKPLogType type);
    /**
     * Writes a finished message. It is dropped when the type is not enabled,
     * or when the message is null. A null log is the default one.
     */
    void (*write)(TKPLogRef log, TKPLogType type, const char *message);
} TKPLogInterface;

#ifdef __cplusplus
}
#endif

#endif
