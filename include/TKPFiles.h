/* File access for user-selected URLs, including sandboxed content providers. */
#ifndef TKP_FILES_H
#define TKP_FILES_H
#include "TKP.h"
#ifdef __cplusplus
extern "C" {
#endif
#define kTKPFilesExtension "org.tunki.files"
#define kTKPFilesVersion 1

typedef TKP_ENUM(int32_t, TKPFileMode) {
    kTKPFileRead = 0,
    kTKPFileWrite = 1,
    kTKPFileReadWrite = 2,
};
typedef struct TKPFileDescriptor {
    uint32_t size;
    /** A descriptor owned by the caller, closed with POSIX close(). */
    int descriptor;
    /** Byte range of the asset, zero offset and -1 length if unbounded. */
    int64_t offset, length;
    bool seekable;
} TKPFileDescriptor;

typedef struct TKPFilesInterface {
    uint32_t size;
    uint32_t version;
    /** Opens a user-granted file or content URI. Write mode truncates the document. */
    TKPStatus (*open)(const char *url, TKPFileMode mode, TKPFileDescriptor *file);
    /** Keeps the granted access across app restarts if the provider allows it. */
    TKPStatus (*retainAccess)(const char *url, TKPFileMode mode);
    void (*releaseAccess)(const char *url, TKPFileMode mode);
} TKPFilesInterface;
#ifdef __cplusplus
}
#endif
#endif
