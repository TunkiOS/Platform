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

/** An asynchronous file or media library request's terminal outcome. */
typedef TKP_ENUM(int32_t, TKPAccessResult) {
    kTKPAccessSuccess = 0,
    kTKPAccessUnsupported = 1,
    kTKPAccessInvalid = 2,
    kTKPAccessNoMemory = 3,
    kTKPAccessUnavailable = 4,
    kTKPAccessDenied = 5,
    kTKPAccessCanceled = 6,
    kTKPAccessNotFound = 7,
    kTKPAccessConflict = 8,
    kTKPAccessConsentRequired = 9,
    kTKPAccessStale = 10,
    kTKPAccessIOError = 11,
};

typedef TKP_OPTIONS(uint32_t, TKPFileAccess) {
    kTKPFileAccessRead = 1 << 0,
    kTKPFileAccessWrite = 1 << 1,
    kTKPFileAccessPersistable = 1 << 2,
    kTKPFileAccessPersistent = 1 << 3,
    kTKPFileAccessDescendants = 1 << 4,
};

typedef TKP_OPTIONS(uint32_t, TKPFileCapabilities) {
    kTKPFileCapabilityOpen = 1 << 0,
    kTKPFileCapabilityList = 1 << 1,
    kTKPFileCapabilityCreate = 1 << 2,
    kTKPFileCapabilityRename = 1 << 3,
    kTKPFileCapabilityCopy = 1 << 4,
    kTKPFileCapabilityMove = 1 << 5,
    kTKPFileCapabilityDelete = 1 << 6,
    kTKPFileCapabilityPersist = 1 << 7,
    kTKPFileCapabilityPick = 1 << 8,
    kTKPFileCapabilityMaterialize = 1 << 9,
};

typedef TKP_ENUM(int32_t, TKPFileKind) {
    kTKPFileKindUnknown = 0,
    kTKPFileKindRegular = 1,
    kTKPFileKindDirectory = 2,
};

/** The grant identifies the authorization; the URL identifies an item within it. */
typedef struct TKPFileReference {
    uint32_t size;
    const char *grant;
    const char *url;
} TKPFileReference;

/** A provider-owned item. Strings and the reference are borrowed for the reply. */
typedef struct TKPFileInfo {
    uint32_t size;
    TKPFileReference reference;
    const char *identifier;
    const char *name;
    const char *mimeType;
    TKPFileKind kind;
    TKPFileAccess access;
    TKPFileCapabilities capabilities;
    /** -1 for unknown size; NaN for unknown time (seconds since the Unix epoch). */
    int64_t byteCount;
    double modifiedTime;
} TKPFileInfo;

typedef TKP_ENUM(int32_t, TKPFilePickerKind) {
    kTKPFilePickerOpen = 0,
    kTKPFilePickerSave = 1,
    kTKPFilePickerDirectory = 2,
    kTKPFilePickerPhoto = 3,
    kTKPFilePickerVideo = 4,
    kTKPFilePickerAudio = 5,
    kTKPFilePickerVisualMedia = 6,
};

typedef struct TKPFilePickerRequest {
    uint32_t size;
    TKPFilePickerKind kind;
    TKPWindowRef parent;
    const char *title;
    const char *suggestedName;
    const char *const *mimeTypes;
    size_t mimeTypeCount;
    TKPFileAccess access;
    bool multiple;
} TKPFilePickerRequest;

typedef TKP_ENUM(int32_t, TKPFileOperation) {
    kTKPFileOperationStat = 0,
    kTKPFileOperationList = 1,
    kTKPFileOperationCreateFile = 2,
    kTKPFileOperationCreateDirectory = 3,
    kTKPFileOperationRename = 4,
    kTKPFileOperationCopy = 5,
    kTKPFileOperationMove = 6,
    kTKPFileOperationDelete = 7,
    kTKPFileOperationMaterialize = 8,
    kTKPFileOperationRetain = 9,
    kTKPFileOperationRelease = 10,
    kTKPFileOperationGrants = 11,
};

typedef struct TKPFileRequest {
    uint32_t size;
    TKPFileOperation operation;
    /** Source or parent for creation. Null only for Grants. */
    const TKPFileReference *source;
    /** Destination directory for copy, move or materialize. */
    const TKPFileReference *destination;
    /** New child name for creation, rename, copy or move. */
    const char *name;
    const char *mimeType;
    TKPFileAccess access;
    /** List/Grants pagination. Null starts a query; zero limit requests provider default. */
    const char *cursor;
    uint32_t limit;
    /** Delete a directory tree when true. Otherwise deletion requires an empty directory. */
    bool recursive;
} TKPFileRequest;

typedef struct TKPFileReply {
    uint32_t size;
    TKPAccessResult result;
    const TKPFileInfo *items;
    size_t itemCount;
    /** Null when there is no next page. */
    const char *nextCursor;
} TKPFileReply;

/** All accepted requests complete once inside pumpEvents; results are borrowed. */
typedef void (*TKPFileCompletion)(void *context, uint64_t request, const TKPFileReply *reply);

typedef struct TKPFilesInterface {
    uint32_t size;
    uint32_t version;
    /** Opens a user-granted file or content URI. Write mode truncates the document. */
    TKPStatus (*open)(const char *url, TKPFileMode mode, TKPFileDescriptor *file);
    /** Keeps the granted access across app restarts if the provider allows it. */
    TKPStatus (*retainAccess)(const char *url, TKPFileMode mode);
    void (*releaseAccess)(const char *url, TKPFileMode mode);

    /** The application identity and private directory are copied. */
    TKPStatus (*start)(const char *applicationIdentifier, const char *privateDirectory);
    /** Cancels pending requests and releases the session after their callbacks. */
    void (*stop)(void);
    TKPFileCapabilities (*capabilities)(void);
    /** Copies the request, strings and arrays before returning. */
    TKPStatus (*pick)(uint64_t request, const TKPFilePickerRequest *configuration, TKPFileCompletion callback, void *context);
    /** Source and destination references are revalidated against their current grants. */
    TKPStatus (*perform)(uint64_t request, const TKPFileRequest *operation, TKPFileCompletion callback, void *context);
    /** Opens a reference only while its grant authorizes the requested item and mode. */
    TKPStatus (*openReference)(const TKPFileReference *reference, TKPFileMode mode, TKPFileDescriptor *file);
    /** Best effort; the original callback reports the final outcome. */
    void (*cancel)(uint64_t request);
} TKPFilesInterface;
#ifdef __cplusplus
}
#endif
#endif
