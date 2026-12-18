/*
 * Secrets for a platform: small values the system keeps encrypted and
 * releases only to the application that stored them, such as a token or a
 * password. An optional extension named "org.tunki.secrets"; the system's own store
 * (a keychain, a secret service, a keystore) is behind it.
 */
#ifndef TKP_SECRETS_H
#define TKP_SECRETS_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPSecretsExtension "org.tunki.secrets"
#define kTKPSecretsVersion 1

typedef struct TKPSecretsInterface {
    uint32_t size;
    uint32_t version;

    /** Stores a value under the service and account, replacing any. */
    TKPStatus (*set)(const char *service, const char *account, const void *bytes, size_t length);
    /** The value, released with the core table's `free`; `found` is false, with success, when there is none. */
    TKPStatus (*copy)(const char *service, const char *account, void **bytes, size_t *length, bool *found);
    /** Removes the value; removing an absent one is not an error. */
    TKPStatus (*remove)(const char *service, const char *account);
} TKPSecretsInterface;

#ifdef __cplusplus
}
#endif

#endif
