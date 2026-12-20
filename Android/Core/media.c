#if defined(__ANDROID__) && defined(TKP_ANDROID_MEDIA)
#include "TKPMedia.h"
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaMuxer.h>
#include <android/native_window.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <unistd.h>
#include <math.h>

struct output { ssize_t index; struct output *next; };
struct __TKPCodec {
    AMediaCodec *native;
    AMediaFormat *format;
    ANativeWindow *inputSurface;
    struct output *outputs;
    bool started, encoder, surfaceOutput;
    struct __TKPCodec *next;
};
struct __TKPExtractor { AMediaExtractor *native; AMediaFormat *format; uint8_t *sample; size_t capacity; struct __TKPExtractor *next; };
struct __TKPMuxer { AMediaMuxer *native; bool started, finished; struct __TKPMuxer *next; };
static TKPCodecRef codecs;
static TKPExtractorRef extractors;
static TKPMuxerRef muxers;

static TKPStatus status(media_status_t result) { return result == AMEDIA_OK ? kTKPStatusSuccess : kTKPStatusUnavailable; }
static int32_t get_int(AMediaFormat *format, const char *key) {
    int32_t value = 0; AMediaFormat_getInt32(format, key, &value); return value;
}
static uint32_t positive(int32_t value) { return value > 0 ? (uint32_t)value : 0; }
static uint32_t from_flags(uint32_t flags) {
    return (flags & AMEDIACODEC_BUFFER_FLAG_KEY_FRAME ? kTKPMediaKeyFrame : 0) |
           (flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG ? kTKPMediaCodecConfiguration : 0) |
           (flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM ? kTKPMediaEndOfStream : 0);
}
static uint32_t to_flags(TKPMediaFlags flags) {
    return (flags & kTKPMediaKeyFrame ? AMEDIACODEC_BUFFER_FLAG_KEY_FRAME : 0) |
           (flags & kTKPMediaCodecConfiguration ? AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG : 0) |
           (flags & kTKPMediaEndOfStream ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
}
static const char *const csdKeys[] = { "csd-0", "csd-1", "csd-2" };
static AMediaFormat *make_format(const TKPMediaFormat *format) {
    if (!format || format->size < sizeof *format || !format->mime || !*format->mime ||
        format->width > INT_MAX || format->height > INT_MAX || format->sampleRate > INT_MAX ||
        format->channels > INT_MAX || format->bitRate > INT_MAX || !isfinite(format->frameRate) ||
        format->frameRate < 0 || format->frameRate > INT_MAX) return NULL;
    for (size_t i = 0; i < 3; i++) if (format->configuration[i].length && !format->configuration[i].data) return NULL;
    AMediaFormat *native = AMediaFormat_new();
    if (!native) return NULL;
    AMediaFormat_setString(native, AMEDIAFORMAT_KEY_MIME, format->mime);
    if (format->width) AMediaFormat_setInt32(native, AMEDIAFORMAT_KEY_WIDTH, format->width);
    if (format->height) AMediaFormat_setInt32(native, AMEDIAFORMAT_KEY_HEIGHT, format->height);
    if (format->sampleRate) AMediaFormat_setInt32(native, AMEDIAFORMAT_KEY_SAMPLE_RATE, format->sampleRate);
    if (format->channels) AMediaFormat_setInt32(native, AMEDIAFORMAT_KEY_CHANNEL_COUNT, format->channels);
    if (format->bitRate) AMediaFormat_setInt32(native, AMEDIAFORMAT_KEY_BIT_RATE, format->bitRate);
    if (format->frameRate) AMediaFormat_setFloat(native, AMEDIAFORMAT_KEY_FRAME_RATE, (float)format->frameRate);
    if (format->pixelFormat != kTKPMediaPixelUnknown) {
        int32_t color = format->pixelFormat == kTKPMediaPixelYUV420Planar ? 19 :
                        format->pixelFormat == kTKPMediaPixelYUV420SemiPlanar ? 21 : 0x7f000789;
        AMediaFormat_setInt32(native, AMEDIAFORMAT_KEY_COLOR_FORMAT, color);
    }
    if (format->colorStandard) AMediaFormat_setInt32(native, "color-standard", format->colorStandard);
    if (format->colorRange) AMediaFormat_setInt32(native, "color-range", format->colorRange);
    if (format->colorTransfer) AMediaFormat_setInt32(native, "color-transfer", format->colorTransfer);
    for (size_t i = 0; i < 3; i++) if (format->configuration[i].length)
        AMediaFormat_setBuffer(native, csdKeys[i], format->configuration[i].data, format->configuration[i].length);
    return native;
}
static void read_format(AMediaFormat *native, TKPMediaFormat *out) {
    TKPMediaFormat format = { .size = sizeof format, .durationMicroseconds = -1,
        .cropRight = -1, .cropBottom = -1 };
    AMediaFormat_getString(native, AMEDIAFORMAT_KEY_MIME, &format.mime);
    format.width = positive(get_int(native, AMEDIAFORMAT_KEY_WIDTH));
    format.height = positive(get_int(native, AMEDIAFORMAT_KEY_HEIGHT));
    format.sampleRate = positive(get_int(native, AMEDIAFORMAT_KEY_SAMPLE_RATE));
    format.channels = positive(get_int(native, AMEDIAFORMAT_KEY_CHANNEL_COUNT));
    format.bitRate = positive(get_int(native, AMEDIAFORMAT_KEY_BIT_RATE));
    format.stride = positive(get_int(native, "stride"));
    format.sliceHeight = positive(get_int(native, "slice-height"));
    format.nativeColorFormat = get_int(native, AMEDIAFORMAT_KEY_COLOR_FORMAT);
    switch (format.nativeColorFormat) { case 19: format.pixelFormat = kTKPMediaPixelYUV420Planar; break; case 21: format.pixelFormat = kTKPMediaPixelYUV420SemiPlanar; break; case 0x7f000789: format.pixelFormat = kTKPMediaPixelSurface; break; default: break; }
    format.colorStandard = get_int(native, "color-standard"); format.colorRange = get_int(native, "color-range"); format.colorTransfer = get_int(native, "color-transfer");
    AMediaFormat_getInt32(native, "crop-left", &format.cropLeft); AMediaFormat_getInt32(native, "crop-top", &format.cropTop);
    AMediaFormat_getInt32(native, "crop-right", &format.cropRight); AMediaFormat_getInt32(native, "crop-bottom", &format.cropBottom);
    AMediaFormat_getInt64(native, AMEDIAFORMAT_KEY_DURATION, &format.durationMicroseconds);
    float frameRate; if (AMediaFormat_getFloat(native, AMEDIAFORMAT_KEY_FRAME_RATE, &frameRate)) format.frameRate = frameRate;
    else format.frameRate = get_int(native, AMEDIAFORMAT_KEY_FRAME_RATE);
    for (size_t i = 0; i < 3; i++) {
        void *data = NULL; size_t length = 0;
        if (AMediaFormat_getBuffer(native, csdKeys[i], &data, &length)) format.configuration[i] = (TKPMediaBytes){data, length};
    }
    *out = format;
}
static TKPStatus codec_create(const TKPMediaFormat *format, bool encoder, void *surface, TKPSurfaceKind kind, TKPCodecRef *out) {
    if (!out || (surface && (encoder || kind != kTKPSurfaceAndroid))) return kTKPStatusInvalid;
    AMediaFormat *nativeFormat = make_format(format);
    if (!nativeFormat) return kTKPStatusInvalid;
    if (encoder && format->width) AMediaFormat_setInt32(nativeFormat, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 1);
    TKPCodecRef codec = calloc(1, sizeof *codec);
    if (!codec) { AMediaFormat_delete(nativeFormat); return kTKPStatusNoMemory; }
    codec->native = encoder ? AMediaCodec_createEncoderByType(format->mime) : AMediaCodec_createDecoderByType(format->mime);
    codec->encoder = encoder; codec->surfaceOutput = surface != NULL;
    media_status_t result = codec->native ? AMediaCodec_configure(codec->native, nativeFormat, surface, NULL, encoder ? AMEDIACODEC_CONFIGURE_FLAG_ENCODE : 0) : AMEDIA_ERROR_UNSUPPORTED;
    AMediaFormat_delete(nativeFormat);
    if (result != AMEDIA_OK) { if (codec->native) AMediaCodec_delete(codec->native); free(codec); return result == AMEDIA_ERROR_UNSUPPORTED ? kTKPStatusUnsupported : kTKPStatusUnavailable; }
    codec->next = codecs; codecs = codec; *out = codec; return kTKPStatusSuccess;
}
static TKPStatus codec_start(TKPCodecRef codec) {
    if (!codec || codec->started) return kTKPStatusInvalid;
    if (AMediaCodec_start(codec->native) != AMEDIA_OK) return kTKPStatusUnavailable;
    codec->started = true; return kTKPStatusSuccess;
}
static void clear_outputs(TKPCodecRef codec) { while (codec->outputs) { struct output *old = codec->outputs; codec->outputs = old->next; free(old); } }
static TKPStatus codec_flush(TKPCodecRef codec) {
    if (!codec || !codec->started) return kTKPStatusInvalid;
    media_status_t result = AMediaCodec_flush(codec->native);
    if (result == AMEDIA_OK) clear_outputs(codec);
    return status(result);
}
static TKPStatus codec_queue(TKPCodecRef codec, const TKPMediaPacket *packet) {
    if (!codec || !codec->started || !packet || packet->size < sizeof *packet || (packet->length && !packet->data) || packet->presentationTime < 0) return kTKPStatusInvalid;
    ssize_t index = AMediaCodec_dequeueInputBuffer(codec->native, 0);
    if (index < 0) return kTKPStatusUnavailable;
    size_t capacity = 0; uint8_t *data = AMediaCodec_getInputBuffer(codec->native, index, &capacity);
    if (packet->length > capacity || (packet->length && !data)) {
        AMediaCodec_queueInputBuffer(codec->native, index, 0, 0, packet->presentationTime, 0);
        return kTKPStatusInvalid;
    }
    if (packet->length) memcpy(data, packet->data, packet->length);
    return status(AMediaCodec_queueInputBuffer(codec->native, index, 0, packet->length, packet->presentationTime, to_flags(packet->flags)));
}
static TKPStatus codec_dequeue(TKPCodecRef codec, TKPMediaPacket *packet) {
    if (!codec || !codec->started || !packet || packet->size < sizeof *packet) return kTKPStatusInvalid;
    AMediaCodecBufferInfo info; ssize_t index = AMediaCodec_dequeueOutputBuffer(codec->native, &info, 0);
    if (index < 0) return kTKPStatusUnavailable;
    size_t capacity = 0; uint8_t *data = AMediaCodec_getOutputBuffer(codec->native, index, &capacity);
    if (!codec->surfaceOutput && (info.offset < 0 || info.size < 0 || (size_t)info.offset > capacity || (size_t)info.size > capacity - (size_t)info.offset || (info.size && !data))) {
        AMediaCodec_releaseOutputBuffer(codec->native, index, false); return kTKPStatusUnavailable;
    }
    struct output *lease = malloc(sizeof *lease);
    if (!lease) { AMediaCodec_releaseOutputBuffer(codec->native, index, false); return kTKPStatusNoMemory; }
    *lease = (struct output){index, codec->outputs}; codec->outputs = lease;
    *packet = (TKPMediaPacket){ .size = sizeof *packet, .data = data && !codec->surfaceOutput ? data + info.offset : NULL,
        .length = codec->surfaceOutput ? 0 : (size_t)info.size, .presentationTime = info.presentationTimeUs, .flags = from_flags(info.flags), .token = index };
    return kTKPStatusSuccess;
}
static TKPStatus codec_release(TKPCodecRef codec, int64_t token, bool render) {
    if (!codec || token < 0 || (render && !codec->surfaceOutput)) return kTKPStatusInvalid;
    for (struct output **link = &codec->outputs; *link; link = &(*link)->next) {
        if ((*link)->index == token) {
            struct output *lease = *link; *link = lease->next;
            media_status_t result = AMediaCodec_releaseOutputBuffer(codec->native, lease->index, render); free(lease); return status(result);
        }
    }
    return kTKPStatusInvalid;
}
static TKPStatus codec_format(TKPCodecRef codec, TKPMediaFormat *format) {
    if (!codec || !format || format->size < sizeof *format) return kTKPStatusInvalid;
    AMediaFormat *native = AMediaCodec_getOutputFormat(codec->native);
    if (!native) return kTKPStatusUnavailable;
    if (codec->format) AMediaFormat_delete(codec->format);
    codec->format = native; read_format(native, format); return kTKPStatusSuccess;
}
static TKPStatus codec_input_surface(TKPCodecRef codec, void **surface, TKPSurfaceKind *kind) {
    if (!codec || !codec->encoder || codec->started || !surface || !kind) return kTKPStatusInvalid;
    if (!codec->inputSurface && AMediaCodec_createInputSurface(codec->native, &codec->inputSurface) != AMEDIA_OK) return kTKPStatusUnavailable;
    *surface = codec->inputSurface; *kind = kTKPSurfaceAndroid; return kTKPStatusSuccess;
}
static TKPStatus codec_end(TKPCodecRef codec) { return codec && codec->started && codec->inputSurface ? status(AMediaCodec_signalEndOfInputStream(codec->native)) : kTKPStatusInvalid; }
static void codec_destroy(TKPCodecRef codec) {
    if (!codec) return;
    for (TKPCodecRef *link = &codecs; *link; link = &(*link)->next) if (*link == codec) { *link = codec->next; break; }
    if (codec->started) AMediaCodec_stop(codec->native);
    AMediaCodec_delete(codec->native);
    clear_outputs(codec);
    if (codec->format) AMediaFormat_delete(codec->format);
    if (codec->inputSurface) ANativeWindow_release(codec->inputSurface);
    free(codec);
}
static TKPStatus extractor_open(int descriptor, int64_t offset, int64_t length, TKPExtractorRef *out) {
    if (!out || descriptor < 0 || offset < 0 || length < 0) return kTKPStatusInvalid;
    TKPExtractorRef extractor = calloc(1, sizeof *extractor);
    if (!extractor) return kTKPStatusNoMemory;
    extractor->native = AMediaExtractor_new();
    if (!extractor->native || AMediaExtractor_setDataSourceFd(extractor->native, descriptor, offset, length) != AMEDIA_OK) {
        if (extractor->native) AMediaExtractor_delete(extractor->native); free(extractor); return kTKPStatusUnavailable;
    }
    extractor->next = extractors; extractors = extractor; *out = extractor; return kTKPStatusSuccess;
}
static size_t extractor_count(TKPExtractorRef extractor) { return extractor ? AMediaExtractor_getTrackCount(extractor->native) : 0; }
static TKPStatus extractor_format(TKPExtractorRef extractor, size_t track, TKPMediaFormat *format) {
    if (!extractor || !format || format->size < sizeof *format || track >= extractor_count(extractor)) return kTKPStatusInvalid;
    AMediaFormat *native = AMediaExtractor_getTrackFormat(extractor->native, track);
    if (!native) return kTKPStatusUnavailable;
    if (extractor->format) AMediaFormat_delete(extractor->format);
    extractor->format = native; read_format(native, format); return kTKPStatusSuccess;
}
static TKPStatus extractor_select(TKPExtractorRef extractor, size_t track, bool selected) {
    if (!extractor || track >= extractor_count(extractor)) return kTKPStatusInvalid;
    return status(selected ? AMediaExtractor_selectTrack(extractor->native, track) : AMediaExtractor_unselectTrack(extractor->native, track));
}
static TKPStatus extractor_read(TKPExtractorRef extractor, size_t *track, TKPMediaPacket *packet) {
    if (!extractor || !track || !packet || packet->size < sizeof *packet) return kTKPStatusInvalid;
    ssize_t index = AMediaExtractor_getSampleTrackIndex(extractor->native);
    if (index < 0) { *track = 0; *packet = (TKPMediaPacket){ .size = sizeof *packet, .flags = kTKPMediaEndOfStream }; return kTKPStatusSuccess; }
    ssize_t length = AMediaExtractor_getSampleSize(extractor->native);
    if (length < 0) return kTKPStatusUnavailable;
    if ((size_t)length > extractor->capacity) {
        uint8_t *buffer = realloc(extractor->sample, (size_t)length);
        if (!buffer) return kTKPStatusNoMemory;
        extractor->sample = buffer; extractor->capacity = (size_t)length;
    }
    uint32_t flags = AMediaExtractor_getSampleFlags(extractor->native);
    if (flags & AMEDIAEXTRACTOR_SAMPLE_FLAG_ENCRYPTED) return kTKPStatusUnsupported;
    ssize_t actual = AMediaExtractor_readSampleData(extractor->native, extractor->sample, extractor->capacity);
    if (actual < 0 || actual > length) return kTKPStatusUnavailable;
    *track = (size_t)index;
    *packet = (TKPMediaPacket){ .size = sizeof *packet, .data = extractor->sample, .length = (size_t)actual,
        .presentationTime = AMediaExtractor_getSampleTime(extractor->native), .flags = flags & AMEDIAEXTRACTOR_SAMPLE_FLAG_SYNC ? kTKPMediaKeyFrame : 0 };
    AMediaExtractor_advance(extractor->native); return kTKPStatusSuccess;
}
static TKPStatus extractor_seek(TKPExtractorRef extractor, int64_t time) { return extractor && time >= 0 ? status(AMediaExtractor_seekTo(extractor->native, time, AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC)) : kTKPStatusInvalid; }
static void extractor_destroy(TKPExtractorRef extractor) {
    if (!extractor) return;
    for (TKPExtractorRef *link = &extractors; *link; link = &(*link)->next) if (*link == extractor) { *link = extractor->next; break; }
    if (extractor->format) AMediaFormat_delete(extractor->format);
    AMediaExtractor_delete(extractor->native); free(extractor->sample); free(extractor);
}
static TKPStatus muxer_create(int descriptor, TKPMediaMuxFormat format, TKPMuxerRef *out) {
    if (!out || descriptor < 0 || (unsigned)format > kTKPMediaMux3GP) return kTKPStatusInvalid;
    TKPMuxerRef muxer = calloc(1, sizeof *muxer); if (!muxer) return kTKPStatusNoMemory;
    OutputFormat nativeFormat = format == kTKPMediaMuxMP4 ? AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4 : format == kTKPMediaMuxWebM ? AMEDIAMUXER_OUTPUT_FORMAT_WEBM : AMEDIAMUXER_OUTPUT_FORMAT_THREE_GPP;
    muxer->native = AMediaMuxer_new(descriptor, nativeFormat);
    if (!muxer->native) { free(muxer); return kTKPStatusUnavailable; }
    muxer->next = muxers; muxers = muxer; *out = muxer; return kTKPStatusSuccess;
}
static TKPStatus muxer_add(TKPMuxerRef muxer, const TKPMediaFormat *format, size_t *track) {
    if (!muxer || !track || muxer->started || muxer->finished) return kTKPStatusInvalid;
    AMediaFormat *native = make_format(format); if (!native) return kTKPStatusInvalid;
    ssize_t index = AMediaMuxer_addTrack(muxer->native, native); AMediaFormat_delete(native);
    if (index < 0) return kTKPStatusUnavailable;
    *track = (size_t)index; return kTKPStatusSuccess;
}
static TKPStatus muxer_start(TKPMuxerRef muxer) {
    if (!muxer || muxer->started || muxer->finished) return kTKPStatusInvalid;
    if (AMediaMuxer_start(muxer->native) != AMEDIA_OK) return kTKPStatusUnavailable;
    muxer->started = true; return kTKPStatusSuccess;
}
static TKPStatus muxer_write(TKPMuxerRef muxer, size_t track, const TKPMediaPacket *packet) {
    if (!muxer || !muxer->started || muxer->finished || !packet || packet->size < sizeof *packet || !packet->data || packet->length > INT32_MAX || packet->presentationTime < 0) return kTKPStatusInvalid;
    AMediaCodecBufferInfo info = { .offset = 0, .size = (int32_t)packet->length, .presentationTimeUs = packet->presentationTime, .flags = to_flags(packet->flags) };
    return status(AMediaMuxer_writeSampleData(muxer->native, track, packet->data, &info));
}
static TKPStatus muxer_finish(TKPMuxerRef muxer) {
    if (!muxer || !muxer->started || muxer->finished) return kTKPStatusInvalid;
    muxer->finished = true; return status(AMediaMuxer_stop(muxer->native));
}
static void muxer_destroy(TKPMuxerRef muxer) {
    if (!muxer) return;
    for (TKPMuxerRef *link = &muxers; *link; link = &(*link)->next) if (*link == muxer) { *link = muxer->next; break; }
    if (muxer->started && !muxer->finished) muxer_finish(muxer);
    AMediaMuxer_delete(muxer->native); free(muxer);
}
const TKPMediaInterface TKPAndroidMedia = {
    .size = sizeof(TKPMediaInterface), .version = kTKPMediaVersion,
    .codecCreate = codec_create, .codecStart = codec_start, .codecFlush = codec_flush, .codecQueue = codec_queue,
    .codecDequeue = codec_dequeue, .codecReleaseOutput = codec_release, .codecFormat = codec_format, .codecDestroy = codec_destroy,
    .extractorOpen = extractor_open, .extractorTrackCount = extractor_count, .extractorTrackFormat = extractor_format,
    .extractorSelectTrack = extractor_select, .extractorRead = extractor_read, .extractorSeek = extractor_seek, .extractorDestroy = extractor_destroy,
    .muxerCreate = muxer_create, .muxerAddTrack = muxer_add, .muxerStart = muxer_start, .muxerWrite = muxer_write,
    .muxerFinish = muxer_finish, .muxerDestroy = muxer_destroy, .codecInputSurface = codec_input_surface, .codecSignalEndOfInput = codec_end,
};
void TKPAndroidMediaShutdown(void) { while (codecs) codec_destroy(codecs); while (extractors) extractor_destroy(extractors); while (muxers) muxer_destroy(muxers); }
#endif
