#if defined(__ANDROID__) && defined(TKP_ANDROID_MEDIA)
#include "TKPAndroidCore.h"
#include "TKPAudio.h"
#include <aaudio/AAudio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <math.h>

struct __TKPAudioStream {
    AAudioStream *native;
    TKPAudioStreamConfig config;
    uint8_t *queue;
    size_t frameBytes, capacity;
    atomic_size_t readIndex, writeIndex;
    atomic_bool failed;
    bool running, paused;
    TKPTimerRef timer;
    struct __TKPAudioStream *next;
};
static TKPAudioStreamRef streams;
static size_t queued(TKPAudioStreamRef stream) {
    size_t write = atomic_load_explicit(&stream->writeIndex, memory_order_acquire);
    size_t read = atomic_load_explicit(&stream->readIndex, memory_order_acquire);
    return write - read;
}
static size_t ring_write(TKPAudioStreamRef stream, const void *buffer, size_t frames) {
    size_t write = atomic_load_explicit(&stream->writeIndex, memory_order_relaxed);
    size_t read = atomic_load_explicit(&stream->readIndex, memory_order_acquire);
    size_t freeFrames = stream->capacity - (write - read);
    if (frames > freeFrames) frames = freeFrames;
    if (!frames) return 0;
    size_t slot = write % stream->capacity;
    size_t first = stream->capacity - slot;
    if (first > frames) first = frames;
    memcpy(stream->queue + slot * stream->frameBytes, buffer, first * stream->frameBytes);
    memcpy(stream->queue, (const uint8_t *)buffer + first * stream->frameBytes, (frames - first) * stream->frameBytes);
    atomic_store_explicit(&stream->writeIndex, write + frames, memory_order_release);
    return frames;
}
static size_t ring_read(TKPAudioStreamRef stream, void *buffer, size_t frames) {
    size_t read = atomic_load_explicit(&stream->readIndex, memory_order_relaxed);
    size_t write = atomic_load_explicit(&stream->writeIndex, memory_order_acquire);
    if (frames > write - read) frames = write - read;
    if (!frames) return 0;
    size_t slot = read % stream->capacity;
    size_t first = stream->capacity - slot;
    if (first > frames) first = frames;
    memcpy(buffer, stream->queue + slot * stream->frameBytes, first * stream->frameBytes);
    memcpy((uint8_t *)buffer + first * stream->frameBytes, stream->queue, (frames - first) * stream->frameBytes);
    atomic_store_explicit(&stream->readIndex, read + frames, memory_order_release);
    return frames;
}
static aaudio_data_callback_result_t render(AAudioStream *native, void *context, void *buffer, int32_t frames) {
    (void)native;
    TKPAudioStreamRef stream = context;
    if (frames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;
    if (stream->config.mode == kTKPAudioModeCallback) {
        if (stream->config.direction == kTKPAudioOutput) memset(buffer, 0, (size_t)frames * stream->frameBytes);
        stream->config.render(stream->config.context, buffer, (uint32_t)frames);
    } else if (stream->config.direction == kTKPAudioOutput) {
        size_t read = ring_read(stream, buffer, (size_t)frames);
        memset((uint8_t *)buffer + read * stream->frameBytes, 0, ((size_t)frames - read) * stream->frameBytes);
    } else ring_write(stream, buffer, (size_t)frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
static void error_callback(AAudioStream *native, void *context, aaudio_result_t error) {
    (void)native; (void)error;
    TKPAudioStreamRef stream = context;
    atomic_store_explicit(&stream->failed, true, memory_order_release);
}
static bool permission(TKPAudioDirection direction) { return direction != kTKPAudioInput || TKPAndroidPermission(kTKPPermissionMicrophone) == kTKPPermissionStatusAllowed; }
static aaudio_direction_t direction(TKPAudioDirection value) { return value == kTKPAudioInput ? AAUDIO_DIRECTION_INPUT : AAUDIO_DIRECTION_OUTPUT; }
static aaudio_format_t format(TKPSampleFormat value) { return value == kTKPSampleFloat32 ? AAUDIO_FORMAT_PCM_FLOAT : AAUDIO_FORMAT_PCM_I16; }
static TKPStatus preferred(TKPAudioDirection value, TKPAudioFormat *out) {
    if (!out || out->size < sizeof *out || (value != kTKPAudioInput && value != kTKPAudioOutput)) return kTKPStatusInvalid;
    if (!permission(value)) return kTKPStatusUnavailable;
    AAudioStreamBuilder *builder = NULL; AAudioStream *native = NULL;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return kTKPStatusUnavailable;
    AAudioStreamBuilder_setDirection(builder, direction(value));
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    aaudio_result_t result = AAudioStreamBuilder_openStream(builder, &native);
    AAudioStreamBuilder_delete(builder);
    if (result != AAUDIO_OK || !native) return kTKPStatusUnavailable;
    aaudio_format_t nativeFormat = AAudioStream_getFormat(native);
    TKPAudioFormat actual = { .size = sizeof actual, .sampleRate = AAudioStream_getSampleRate(native),
        .channels = (uint32_t)AAudioStream_getChannelCount(native), .sampleFormat = nativeFormat == AAUDIO_FORMAT_PCM_FLOAT ? kTKPSampleFloat32 : kTKPSampleInt16 };
    AAudioStream_close(native);
    if (nativeFormat != AAUDIO_FORMAT_PCM_FLOAT && nativeFormat != AAUDIO_FORMAT_PCM_I16) return kTKPStatusUnsupported;
    *out = actual; return kTKPStatusSuccess;
}
static TKPStatus open_stream(TKPAudioStreamRef stream) {
    AAudioStreamBuilder *builder = NULL;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return kTKPStatusUnavailable;
    AAudioStreamBuilder_setDirection(builder, direction(stream->config.direction));
    AAudioStreamBuilder_setFormat(builder, format(stream->config.format.sampleFormat));
    AAudioStreamBuilder_setSampleRate(builder, (int32_t)stream->config.format.sampleRate);
    AAudioStreamBuilder_setChannelCount(builder, (int32_t)stream->config.format.channels);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(builder, render, stream);
    AAudioStreamBuilder_setErrorCallback(builder, error_callback, stream);
    aaudio_result_t result = AAudioStreamBuilder_openStream(builder, &stream->native);
    AAudioStreamBuilder_delete(builder);
    if (result != AAUDIO_OK || !stream->native) { stream->native = NULL; return kTKPStatusUnavailable; }
    if (AAudioStream_getSampleRate(stream->native) != (int32_t)stream->config.format.sampleRate ||
        AAudioStream_getChannelCount(stream->native) != (int32_t)stream->config.format.channels ||
        AAudioStream_getFormat(stream->native) != format(stream->config.format.sampleFormat)) {
        AAudioStream_close(stream->native); stream->native = NULL; return kTKPStatusUnsupported;
    }
    atomic_store(&stream->failed, false); return kTKPStatusSuccess;
}
static TKPStatus create(const TKPAudioStreamConfig *config, TKPAudioStreamRef *out) {
    if (!out || !config || config->size < sizeof *config || config->format.size < sizeof config->format ||
        (config->direction != kTKPAudioInput && config->direction != kTKPAudioOutput) ||
        (config->mode != kTKPAudioModeQueue && config->mode != kTKPAudioModeCallback) ||
        (config->mode == kTKPAudioModeCallback && !config->render) ||
        (config->format.sampleFormat != kTKPSampleFloat32 && config->format.sampleFormat != kTKPSampleInt16) ||
        !isfinite(config->format.sampleRate) || config->format.sampleRate < 1 || config->format.sampleRate > INT32_MAX ||
        config->format.sampleRate != (int32_t)config->format.sampleRate || !config->format.channels || config->format.channels > 32) return kTKPStatusInvalid;
    if (!permission(config->direction)) return kTKPStatusUnavailable;
    TKPAudioStreamRef stream = calloc(1, sizeof *stream); if (!stream) return kTKPStatusNoMemory;
    stream->config = *config;
    stream->frameBytes = config->format.channels * (config->format.sampleFormat == kTKPSampleFloat32 ? 4 : 2);
    stream->capacity = config->queueFrames ? config->queueFrames : 4096;
    if (stream->capacity > SIZE_MAX / stream->frameBytes || config->lowWater > stream->capacity) { free(stream); return kTKPStatusInvalid; }
    if (config->mode == kTKPAudioModeQueue) {
        stream->queue = calloc(stream->capacity, stream->frameBytes);
        if (!stream->queue) { free(stream); return kTKPStatusNoMemory; }
    }
    atomic_init(&stream->readIndex, 0); atomic_init(&stream->writeIndex, 0); atomic_init(&stream->failed, false);
    TKPStatus result = open_stream(stream);
    if (result != kTKPStatusSuccess) { free(stream->queue); free(stream); return result; }
    stream->next = streams; streams = stream; *out = stream; return kTKPStatusSuccess;
}
static void update(void *context) {
    TKPAudioStreamRef stream = context;
    if (!stream->running || stream->paused) return;
    if (atomic_load_explicit(&stream->failed, memory_order_acquire)) {
        if (stream->native) { AAudioStream_close(stream->native); stream->native = NULL; }
        if (permission(stream->config.direction) && open_stream(stream) == kTKPStatusSuccess) {
            if (AAudioStream_requestStart(stream->native) != AAUDIO_OK) atomic_store(&stream->failed, true);
        }
        return;
    }
    if (stream->config.mode == kTKPAudioModeQueue && stream->config.refill) {
        size_t count = queued(stream);
        if (stream->config.direction == kTKPAudioInput ? count > 0 : count < stream->config.lowWater)
            stream->config.refill(stream->config.context, stream);
    }
}
static TKPStatus start(TKPAudioStreamRef stream) {
    if (!stream || !permission(stream->config.direction)) return kTKPStatusUnavailable;
    if (stream->running) return kTKPStatusSuccess;
    if (atomic_load(&stream->failed) || !stream->native) {
        if (stream->native) { AAudioStream_close(stream->native); stream->native = NULL; }
        TKPStatus result = open_stream(stream); if (result != kTKPStatusSuccess) return result;
    }
    if (AAudioStream_requestStart(stream->native) != AAUDIO_OK) return kTKPStatusUnavailable;
    stream->running = true; stream->paused = false;
    TKPStatus result = TKPAndroidBackend()->timerCreate(0.02, true, update, stream, &stream->timer);
    if (result != kTKPStatusSuccess) { AAudioStream_requestStop(stream->native); stream->running = false; }
    return result;
}
static void stop(TKPAudioStreamRef stream) {
    if (!stream) return;
    if (stream->timer) { TKPAndroidBackend()->timerCancel(stream->timer); stream->timer = NULL; }
    if (stream->running && stream->native) AAudioStream_requestStop(stream->native);
    stream->running = false; stream->paused = false;
}
static void destroy(TKPAudioStreamRef stream) {
    if (!stream) return;
    stop(stream);
    if (stream->native) AAudioStream_close(stream->native);
    for (TKPAudioStreamRef *link = &streams; *link; link = &(*link)->next) if (*link == stream) { *link = stream->next; break; }
    free(stream->queue); free(stream);
}
static size_t write_frames(TKPAudioStreamRef stream, const void *data, size_t frames) {
    return stream && data && stream->config.mode == kTKPAudioModeQueue && stream->config.direction == kTKPAudioOutput ? ring_write(stream, data, frames) : 0;
}
static size_t read_frames(TKPAudioStreamRef stream, void *data, size_t frames) {
    return stream && data && stream->config.mode == kTKPAudioModeQueue && stream->config.direction == kTKPAudioInput ? ring_read(stream, data, frames) : 0;
}
static double latency(TKPAudioStreamRef stream) { return stream ? (queued(stream) + (stream->native ? AAudioStream_getFramesPerBurst(stream->native) : 0)) / stream->config.format.sampleRate : 0; }
const TKPAudioInterface TKPAndroidAudio = {
    .size = sizeof(TKPAudioInterface), .version = kTKPAudioVersion, .preferredFormat = preferred,
    .streamCreate = create, .streamStart = start, .streamStop = stop, .streamDestroy = destroy,
    .streamWrite = write_frames, .streamRead = read_frames, .queuedFrames = queued, .streamLatency = latency,
};
void TKPAndroidAudioShutdown(void) { while (streams) destroy(streams); }
void TKPAndroidAudioBackground(bool background) {
    for (TKPAudioStreamRef stream = streams; stream; stream = stream->next) {
        if (!stream->running || stream->paused == background) continue;
        stream->paused = background;
        if (!stream->native) continue;
        if (background) AAudioStream_requestStop(stream->native);
        else if (permission(stream->config.direction) && AAudioStream_requestStart(stream->native) != AAUDIO_OK) atomic_store(&stream->failed, true);
    }
}
#endif
