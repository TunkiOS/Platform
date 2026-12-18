/*
 * Local networking for a platform: a TCP listener and its streams, driven by
 * the platform's event loop, and advertisement of a service on the local
 * network (Bonjour, mDNS). An optional extension of the platform layer,
 * named "org.tunki.network". Stream callbacks run inside `pumpEvents`, and streams
 * are non-blocking: a read or write moves what it can and says how much.
 */
#ifndef TKP_NETWORK_H
#define TKP_NETWORK_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPNetworkExtension "org.tunki.network"
#define kTKPNetworkVersion 1

/** A listening socket, and one connection accepted from it. */
typedef struct __TKPTCPListener *TKPTCPListenerRef;
typedef struct __TKPTCPStream *TKPTCPStreamRef;

/** What a stream is ready for, as bits. */
typedef TKP_OPTIONS(uint32_t, TKPStreamEvents) {
    kTKPStreamReadable = 1 << 0,
    kTKPStreamWritable = 1 << 1,
    /** The peer closed its side; a read then returns zero bytes. */
    kTKPStreamPeerClosed = 1 << 2,
    kTKPStreamError = 1 << 3,
};

/** One TXT record of an advertised service: a key and bytes (null for a key with no value). */
typedef struct TKPServiceRecord {
    const char *key;
    const void *value;
    size_t length;
} TKPServiceRecord;

typedef struct TKPNetworkInterface {
    uint32_t size;
    uint32_t version;

    /**
     * Listens on a port (0 for any); `accepted` is called, inside `pumpEvents`,
     * for each connection waiting, which `accept` then returns.
     */
    TKPStatus (*listen)(uint16_t port, void (*accepted)(void *context), void *context, TKPTCPListenerRef *listener);
    uint16_t (*listenerPort)(TKPTCPListenerRef listener);
    TKPStatus (*accept)(TKPTCPListenerRef listener, TKPTCPStreamRef *stream);
    void (*listenerClose)(TKPTCPListenerRef listener);

    /**
     * Asks to hear when a stream is ready for what `interests` names; a new
     * call replaces the last, and an `interests` of zero stops the calls.
     */
    void (*streamWatch)(TKPTCPStreamRef stream, TKPStreamEvents interests, void (*ready)(void *context, TKPStreamEvents events), void *context);
    /** Reads up to `capacity` bytes; `count` is how many came, zero when none are ready. */
    TKPStatus (*streamRead)(TKPTCPStreamRef stream, void *buffer, size_t capacity, size_t *count);
    TKPStatus (*streamWrite)(TKPTCPStreamRef stream, const void *bytes, size_t length, size_t *count);
    void (*streamCloseOutput)(TKPTCPStreamRef stream);
    void (*streamClose)(TKPTCPStreamRef stream);

    /** Advertises a service, such as "_hap._tcp", under a name; replaces any this library advertises. */
    TKPStatus (*serviceRegister)(const char *name, const char *type, uint16_t port, const TKPServiceRecord *records, size_t count);
    TKPStatus (*serviceUpdate)(const TKPServiceRecord *records, size_t count);
    void (*serviceStop)(void);
} TKPNetworkInterface;

#ifdef __cplusplus
}
#endif

#endif
