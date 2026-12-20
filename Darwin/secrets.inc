#include "TKPSecrets.h"
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <limits.h>

/* Use the system keychain's generic password records. Never fall back to
 * unencrypted files when the keychain service or access policy refuses us. */
static CFMutableDictionaryRef secrets_query(const char *service, const char *account) {
    if (!service || !account) return NULL;
    CFStringRef serviceString = CFStringCreateWithCString(NULL, service, kCFStringEncodingUTF8);
    CFStringRef accountString = CFStringCreateWithCString(NULL, account, kCFStringEncodingUTF8);
    CFMutableDictionaryRef query = NULL;
    if (serviceString && accountString) {
        query = CFDictionaryCreateMutable(NULL, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (query) {
            CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
            CFDictionarySetValue(query, kSecAttrService, serviceString);
            CFDictionarySetValue(query, kSecAttrAccount, accountString);
        }
    }
    if (serviceString) CFRelease(serviceString);
    if (accountString) CFRelease(accountString);
    return query;
}

static TKPStatus secrets_status(OSStatus status) {
    if (status == errSecSuccess) return kTKPStatusSuccess;
    if (status == errSecParam) return kTKPStatusInvalid;
    if (status == errSecAllocate) return kTKPStatusNoMemory;
    if (status == errSecUnimplemented) return kTKPStatusUnsupported;
    return kTKPStatusUnavailable;
}

static TKPStatus secrets_set(const char *service, const char *account, const void *bytes, size_t length) {
    if ((!bytes && length) || length > LONG_MAX) return kTKPStatusInvalid;
    CFMutableDictionaryRef query = secrets_query(service, account);
    if (!query) return kTKPStatusInvalid;
    CFDataRef data = CFDataCreate(NULL, bytes, (CFIndex)length);
    if (!data) { CFRelease(query); return kTKPStatusNoMemory; }
    const void *keys[] = { kSecValueData }, *values[] = { data };
    CFDictionaryRef update = CFDictionaryCreate(NULL, keys, values, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!update) { CFRelease(data); CFRelease(query); return kTKPStatusNoMemory; }
    OSStatus status = SecItemUpdate(query, update);
    if (status == errSecItemNotFound) {
        CFDictionarySetValue(query, kSecValueData, data);
        status = SecItemAdd(query, NULL);
        CFDictionaryRemoveValue(query, kSecValueData);
        if (status == errSecDuplicateItem) status = SecItemUpdate(query, update);
    }
    CFRelease(update);
    CFRelease(data);
    CFRelease(query);
    return secrets_status(status);
}

static TKPStatus secrets_copy(const char *service, const char *account, void **bytes, size_t *length, bool *found) {
    if (!bytes || !length || !found) return kTKPStatusInvalid;
    CFMutableDictionaryRef query = secrets_query(service, account);
    if (!query) return kTKPStatusInvalid;
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(query, kSecMatchLimit, kSecMatchLimitOne);
    CFTypeRef result = NULL;
    OSStatus status = SecItemCopyMatching(query, &result);
    CFRelease(query);
    if (status == errSecItemNotFound) {
        if (result) CFRelease(result);
        *found = false; *bytes = NULL; *length = 0;
        return kTKPStatusSuccess;
    }
    if (status != errSecSuccess) { if (result) CFRelease(result); return secrets_status(status); }
    if (!result || CFGetTypeID(result) != CFDataGetTypeID()) {
        if (result) CFRelease(result);
        return kTKPStatusUnavailable;
    }
    CFDataRef data = result;
    size_t size = (size_t)CFDataGetLength(data);
    void *copy = malloc(size ? size : 1);
    if (!copy) { CFRelease(data); return kTKPStatusNoMemory; }
    if (size) memcpy(copy, CFDataGetBytePtr(data), size);
    CFRelease(data);
    *bytes = copy;
    *length = size;
    *found = true;
    return kTKPStatusSuccess;
}

static TKPStatus secrets_remove(const char *service, const char *account) {
    CFMutableDictionaryRef query = secrets_query(service, account);
    if (!query) return kTKPStatusInvalid;
    OSStatus status = SecItemDelete(query);
    CFRelease(query);
    return status == errSecItemNotFound ? kTKPStatusSuccess : secrets_status(status);
}

static const TKPSecretsInterface darwin_secrets = {
    .size = sizeof(TKPSecretsInterface), .version = kTKPSecretsVersion,
    .set = secrets_set, .copy = secrets_copy, .remove = secrets_remove,
};
