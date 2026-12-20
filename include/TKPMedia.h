/* Compressed media codecs and container operations, independent of framework types.
 * Timestamps are microseconds. Calls are made on the PAL thread and nonblocking
 * codec operations report Unavailable while waiting for a buffer. */
#ifndef TKP_MEDIA_H
#define TKP_MEDIA_H
#include "TKP.h"
#ifdef __cplusplus
extern "C" {
#endif
#define kTKPMediaExtension "org.tunki.media"
#define kTKPMediaVersion 1

typedef struct __TKPCodec *TKPCodecRef;
typedef struct __TKPExtractor *TKPExtractorRef;
typedef struct __TKPMuxer *TKPMuxerRef;
typedef TKP_ENUM(int32_t, TKPMediaPixelFormat) {
    kTKPMediaPixelUnknown = 0,
    kTKPMediaPixelYUV420Planar = 1,
    kTKPMediaPixelYUV420SemiPlanar = 2,
    kTKPMediaPixelSurface = 3,
};
typedef TKP_OPTIONS(uint32_t, TKPMediaFlags) {
    kTKPMediaKeyFrame = 1 << 0,
    kTKPMediaCodecConfiguration = 1 << 1,
    kTKPMediaEndOfStream = 1 << 2,
};
typedef struct TKPMediaBytes { const void *data; size_t length; } TKPMediaBytes;
typedef struct TKPMediaFormat {
    uint32_t size;
    /** MIME type, for example video/avc or audio/mp4a-latm. */
    const char *mime;
    uint32_t width, height, sampleRate, channels, bitRate;
    double frameRate;
    int64_t durationMicroseconds;
    TKPMediaPixelFormat pixelFormat;
    uint32_t stride, sliceHeight;
    int32_t cropLeft, cropTop, cropRight, cropBottom;
    /** Platform color metadata. Zero if unspecified. */
    int32_t colorStandard, colorRange, colorTransfer, nativeColorFormat;
    TKPMediaBytes configuration[3];
} TKPMediaFormat;
typedef struct TKPMediaPacket {
    uint32_t size;
    const void *data;
    size_t length;
    int64_t presentationTime;
    TKPMediaFlags flags;
    /** Codec output buffer index; release it using codecReleaseOutput. */
    int64_t token;
} TKPMediaPacket;

typedef TKP_ENUM(int32_t, TKPMediaMuxFormat) {
    kTKPMediaMuxMP4 = 0,
    kTKPMediaMuxWebM = 1,
    kTKPMediaMux3GP = 2,
};

typedef struct TKPMediaInterface {
    uint32_t size;
    uint32_t version;
    /** The optional surface must have kind kTKPSurfaceAndroid on Android. */
    TKPStatus (*codecCreate)(const TKPMediaFormat *format, bool encoder, void *surface, TKPSurfaceKind kind, TKPCodecRef *codec);
    TKPStatus (*codecStart)(TKPCodecRef codec);
    TKPStatus (*codecFlush)(TKPCodecRef codec);
    /** Queues one whole access unit, or returns Unavailable if no input slot is free. */
    TKPStatus (*codecQueue)(TKPCodecRef codec, const TKPMediaPacket *packet);
    /** Output remains valid until released. A format change returns Unavailable; query codecFormat. */
    TKPStatus (*codecDequeue)(TKPCodecRef codec, TKPMediaPacket *packet);
    TKPStatus (*codecReleaseOutput)(TKPCodecRef codec, int64_t token, bool render);
    /** Format strings/configuration remain valid until the next format query or destroy. */
    TKPStatus (*codecFormat)(TKPCodecRef codec, TKPMediaFormat *format);
    void (*codecDestroy)(TKPCodecRef codec);
    /** Opens a seekable descriptor range. The caller retains its descriptor. */
    TKPStatus (*extractorOpen)(int descriptor, int64_t offset, int64_t length, TKPExtractorRef *extractor);
    size_t (*extractorTrackCount)(TKPExtractorRef extractor);
    TKPStatus (*extractorTrackFormat)(TKPExtractorRef extractor, size_t track, TKPMediaFormat *format);
    TKPStatus (*extractorSelectTrack)(TKPExtractorRef extractor, size_t track, bool selected);
    /** Reads the current sample and advances. Sample data is owned until the next read or destroy. EOS has flag EndOfStream. */
    TKPStatus (*extractorRead)(TKPExtractorRef extractor, size_t *track, TKPMediaPacket *packet);
    TKPStatus (*extractorSeek)(TKPExtractorRef extractor, int64_t time);
    void (*extractorDestroy)(TKPExtractorRef extractor);
    TKPStatus (*muxerCreate)(int descriptor, TKPMediaMuxFormat format, TKPMuxerRef *muxer);
    TKPStatus (*muxerAddTrack)(TKPMuxerRef muxer, const TKPMediaFormat *format, size_t *track);
    TKPStatus (*muxerStart)(TKPMuxerRef muxer);
    TKPStatus (*muxerWrite)(TKPMuxerRef muxer, size_t track, const TKPMediaPacket *packet);
    TKPStatus (*muxerFinish)(TKPMuxerRef muxer);
    void (*muxerDestroy)(TKPMuxerRef muxer);
    /** Creates an encoder input surface. The returned surface is owned by the codec. */
    TKPStatus (*codecInputSurface)(TKPCodecRef codec, void **surface, TKPSurfaceKind *kind);
    TKPStatus (*codecSignalEndOfInput)(TKPCodecRef codec);
} TKPMediaInterface;
#ifdef __cplusplus
}
#endif
#endif
