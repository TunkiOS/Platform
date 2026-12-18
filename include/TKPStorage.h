/*
 * Persistent key-value storage for a platform: small values that must
 * survive a restart, such as pairing keys and settings. An optional
 * extension of the platform layer, named "org.tunki.storage". Values are grouped in
 * domains; a domain and a key are short UTF-8 names with no slash or NUL.
 */
#ifndef TKP_STORAGE_H
#define TKP_STORAGE_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPStorageExtension "org.tunki.storage"
#define kTKPStorageVersion 1

typedef struct TKPStorageInterface {
    uint32_t size;
    uint32_t version;

    /**
     * Copies a value into `buffer` (up to `capacity` bytes) and stores its
     * full length in `length`. `found` tells whether the key exists; a
     * missing key is not an error. A null `buffer` only asks the length.
     */
    TKPStatus (*get)(const char *domain, const char *key, void *buffer, size_t capacity, size_t *length, bool *found);
    /** Stores a value, replacing any; once this returns the value survives a restart. */
    TKPStatus (*set)(const char *domain, const char *key, const void *bytes, size_t length);
    /** Removes a key; removing one that is absent succeeds. */
    TKPStatus (*remove)(const char *domain, const char *key);
    /** Calls `callback` for each key of a domain, in no fixed order, until it returns false. */
    TKPStatus (*enumerate)(const char *domain, bool (*callback)(void *context, const char *key), void *context);
    /** Removes every key of a domain. */
    TKPStatus (*purgeDomain)(const char *domain);
} TKPStorageInterface;

#ifdef __cplusplus
}
#endif

#endif
