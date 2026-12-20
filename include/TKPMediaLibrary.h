/* Authorized media discovery and collections, independent of media codecs. */
#ifndef TKP_MEDIA_LIBRARY_H
#define TKP_MEDIA_LIBRARY_H
#include "TKPFiles.h"
#ifdef __cplusplus
extern "C" {
#endif
#define kTKPMediaLibraryExtension "org.tunki.media-library"
#define kTKPMediaLibraryVersion 1

typedef TKP_OPTIONS(uint32_t, TKPMediaKinds) {
    kTKPMediaKindPhoto = 1 << 0,
    kTKPMediaKindVideo = 1 << 1,
    kTKPMediaKindAudio = 1 << 2,
};

typedef TKP_OPTIONS(uint32_t, TKPMediaLibraryCapabilities) {
    kTKPMediaLibraryCapabilityQuery = 1 << 0,
    kTKPMediaLibraryCapabilityRoots = 1 << 1,
    kTKPMediaLibraryCapabilityThumbnail = 1 << 2,
    kTKPMediaLibraryCapabilityImport = 1 << 3,
    kTKPMediaLibraryCapabilityDelete = 1 << 4,
    kTKPMediaLibraryCapabilityEditMetadata = 1 << 5,
    kTKPMediaLibraryCapabilityCollections = 1 << 6,
    kTKPMediaLibraryCapabilityChanges = 1 << 7,
};

typedef TKP_ENUM(int32_t, TKPMediaAccess) {
    kTKPMediaAccessNotDetermined = 0,
    kTKPMediaAccessDenied = 1,
    kTKPMediaAccessLimited = 2,
    kTKPMediaAccessAllowed = 3,
    kTKPMediaAccessUnavailable = 4,
};

typedef TKP_ENUM(int32_t, TKPMediaAvailability) {
    kTKPMediaAvailabilityAvailable = 0,
    kTKPMediaAvailabilityOffline = 1,
    kTKPMediaAvailabilityPending = 2,
};

typedef TKP_OPTIONS(uint32_t, TKPMediaMetadataFields) {
    kTKPMediaMetadataTitle = 1 << 0,
    kTKPMediaMetadataArtist = 1 << 1,
    kTKPMediaMetadataAlbum = 1 << 2,
    kTKPMediaMetadataAlbumArtist = 1 << 3,
    kTKPMediaMetadataGenre = 1 << 4,
    kTKPMediaMetadataDuration = 1 << 5,
    kTKPMediaMetadataDimensions = 1 << 6,
    kTKPMediaMetadataTrack = 1 << 7,
    kTKPMediaMetadataDisc = 1 << 8,
    kTKPMediaMetadataCreated = 1 << 9,
    kTKPMediaMetadataModified = 1 << 10,
    kTKPMediaMetadataArtwork = 1 << 11,
};

typedef struct TKPMediaMetadata {
    uint32_t size;
    TKPMediaMetadataFields fields;
    const char *title;
    const char *artist;
    const char *album;
    const char *albumArtist;
    const char *genre;
    double duration;
    uint32_t width, height;
    uint32_t track, disc;
    double createdTime, modifiedTime;
} TKPMediaMetadata;

typedef struct TKPMediaAsset {
    uint32_t size;
    /** Catalog-scoped stable ID. Identity does not imply authorization. */
    const char *identifier;
    TKPMediaKinds kind;
    TKPMediaAvailability availability;
    TKPMediaLibraryCapabilities capabilities;
    TKPFileInfo file;
    TKPMediaMetadata metadata;
} TKPMediaAsset;

typedef TKP_ENUM(int32_t, TKPMediaCollectionKind) {
    kTKPMediaCollectionAlbum = 0,
    kTKPMediaCollectionPlaylist = 1,
    kTKPMediaCollectionFolder = 2,
};

typedef struct TKPMediaCollection {
    uint32_t size;
    const char *identifier;
    const char *name;
    TKPMediaCollectionKind kind;
    TKPMediaLibraryCapabilities capabilities;
    bool applicationOwned;
} TKPMediaCollection;

typedef TKP_ENUM(int32_t, TKPMediaSort) {
    kTKPMediaSortIdentifier = 0,
    kTKPMediaSortName = 1,
    kTKPMediaSortCreated = 2,
    kTKPMediaSortModified = 3,
    kTKPMediaSortCollectionOrder = 4,
};

/** A cursor belongs to the current catalog revision and query; a stale cursor must be restarted. */
typedef struct TKPMediaQuery {
    uint32_t size;
    TKPMediaKinds kinds;
    const char *collection;
    const char *search;
    const char *cursor;
    uint32_t limit;
    TKPMediaSort sort;
    bool descending;
} TKPMediaQuery;

typedef TKP_ENUM(int32_t, TKPMediaLibraryOperation) {
    kTKPMediaLibraryOperationAssets = 0,
    kTKPMediaLibraryOperationCollections = 1,
    kTKPMediaLibraryOperationRoots = 2,
    kTKPMediaLibraryOperationAddRoot = 3,
    kTKPMediaLibraryOperationRemoveRoot = 4,
    kTKPMediaLibraryOperationRefresh = 5,
    kTKPMediaLibraryOperationThumbnail = 6,
    kTKPMediaLibraryOperationImport = 7,
    kTKPMediaLibraryOperationDelete = 8,
    kTKPMediaLibraryOperationEditMetadata = 9,
    kTKPMediaLibraryOperationCreateCollection = 10,
    kTKPMediaLibraryOperationRenameCollection = 11,
    kTKPMediaLibraryOperationDeleteCollection = 12,
    kTKPMediaLibraryOperationAddToCollection = 13,
    kTKPMediaLibraryOperationRemoveFromCollection = 14,
    kTKPMediaLibraryOperationMoveInCollection = 15,
    kTKPMediaLibraryOperationRequestAccess = 16,
};

typedef struct TKPMediaLibraryRequest {
    uint32_t size;
    TKPMediaLibraryOperation operation;
    /** Assets and collections may use a query with a kind, search, sort and cursor. */
    const TKPMediaQuery *query;
    /** A selected directory for AddRoot/RemoveRoot; a readable source for Import. */
    const TKPFileReference *file;
    /** Destination directory for filesystem imports. Native libraries may choose their own location. */
    const TKPFileReference *destination;
    /** The catalog-scoped asset identifier for thumbnail, open, mutation or membership. */
    const char *asset;
    /** A collection identifier for collection mutation and membership. */
    const char *collection;
    const char *name;
    /** Fields to update on EditMetadata. Unsupported fields return Unsupported. */
    const TKPMediaMetadata *metadata;
    TKPMediaCollectionKind collectionKind;
    TKPMediaKinds kinds;
    /** Thumbnail bound, or destination index in a playlist. */
    uint32_t width, height;
    uint32_t index;
} TKPMediaLibraryRequest;

typedef struct TKPMediaLibraryReply {
    uint32_t size;
    TKPAccessResult result;
    const TKPMediaAsset *assets;
    size_t assetCount;
    const TKPMediaCollection *collections;
    size_t collectionCount;
    const TKPFileInfo *roots;
    size_t rootCount;
    /** Opaque cursor for the next page; null when the result is complete. */
    const char *nextCursor;
    uint64_t revision;
    /** Thumbnail encoded bytes and MIME type, borrowed during the reply. */
    const void *thumbnail;
    size_t thumbnailLength;
    const char *thumbnailMimeType;
} TKPMediaLibraryReply;

typedef void (*TKPMediaLibraryCompletion)(void *context, uint64_t request, const TKPMediaLibraryReply *reply);

typedef struct TKPMediaLibraryHandler {
    uint32_t size;
    void *context;
    /** A new revision invalidates earlier pagination cursors. Query again. */
    void (*changed)(void *context, uint64_t revision);
    void (*accessChanged)(void *context, TKPMediaKinds kinds, TKPMediaAccess access);
} TKPMediaLibraryHandler;

typedef struct TKPMediaLibraryInterface {
    uint32_t size;
    uint32_t version;
    /** The application identity, private directory and handler are copied. */
    TKPStatus (*start)(const char *applicationIdentifier, const char *privateDirectory, const TKPMediaLibraryHandler *handler);
    /** Cancels work; accepted requests finish on the pump thread before shutdown. */
    void (*stop)(void);
    TKPMediaLibraryCapabilities (*capabilities)(void);
    TKPMediaAccess (*access)(TKPMediaKinds kinds);
    /** Accepted requests finish once inside pumpEvents. Reply memory is borrowed. */
    TKPStatus (*perform)(uint64_t request, const TKPMediaLibraryRequest *operation, TKPMediaLibraryCompletion callback, void *context);
    void (*cancel)(uint64_t request);
    /** Opens an asset only if the current authorization permits it. */
    TKPStatus (*open)(const char *identifier, TKPFileMode mode, TKPFileDescriptor *file);
} TKPMediaLibraryInterface;
#ifdef __cplusplus
}
#endif
#endif
