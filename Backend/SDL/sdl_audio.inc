#include "TKPAudio.h"

struct __TKPAudioStream {
    SDL_AudioStream *native;
    TKPAudioStreamConfig config;
    size_t frame_bytes;
    size_t capacity;
    TKPTimerRef timer;
    struct __TKPAudioStream *next;
};
static TKPAudioStreamRef audio_streams;

static SDL_AudioDeviceID audio_device(TKPAudioDirection direction) {
    return direction == kTKPAudioOutput ? SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK : SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
}
static TKPStatus audio_preferred(TKPAudioDirection direction, TKPAudioFormat *format) {
    if (!format || format->size < sizeof *format || (direction != kTKPAudioInput && direction != kTKPAudioOutput)) return kTKPStatusInvalid;
    SDL_AudioSpec spec;
    if (!SDL_GetAudioDeviceFormat(audio_device(direction), &spec, NULL)) return kTKPStatusUnavailable;
    *format = (TKPAudioFormat){ .size = sizeof *format, .sampleFormat = kTKPSampleFloat32, .sampleRate = spec.freq, .channels = (uint32_t)spec.channels };
    return kTKPStatusSuccess;
}
static size_t audio_queued(TKPAudioStreamRef stream) {
    int bytes = stream->config.direction == kTKPAudioOutput ? SDL_GetAudioStreamQueued(stream->native) : SDL_GetAudioStreamAvailable(stream->native);
    return bytes > 0 ? (size_t)bytes / stream->frame_bytes : 0;
}
static void audio_refill(void *context) {
    TKPAudioStreamRef stream = context;
    size_t queued = audio_queued(stream);
    if (stream->config.direction == kTKPAudioInput ? queued > 0 : queued < stream->config.lowWater)
        stream->config.refill(stream->config.context, stream);
}
/* SDL owns the device callback thread. A fixed-size scratch buffer bounds
 * stack use even when a device requests many samples in one callback. */
static void SDLCALL audio_render(void *context, SDL_AudioStream *native, int additional, int total) {
    (void)total;
    TKPAudioStreamRef stream = context;
    union { float align; unsigned char bytes[4096]; } scratch;
    size_t frames = additional > 0 ? (size_t)additional / stream->frame_bytes : 0;
    if (stream->config.direction == kTKPAudioInput) frames = audio_queued(stream);
    while (frames) {
        size_t chunk = sizeof scratch.bytes / stream->frame_bytes;
        if (chunk > frames) chunk = frames;
        int length = (int)(chunk * stream->frame_bytes);
        if (stream->config.direction == kTKPAudioOutput) {
            memset(scratch.bytes, 0, (size_t)length);
            stream->config.render(stream->config.context, scratch.bytes, (uint32_t)chunk);
            if (!SDL_PutAudioStreamData(native, scratch.bytes, length)) break;
        } else {
            int bytes = SDL_GetAudioStreamData(native, scratch.bytes, length);
            if (bytes <= 0) break;
            chunk = (size_t)bytes / stream->frame_bytes;
            if (!chunk) break;
            stream->config.render(stream->config.context, scratch.bytes, (uint32_t)chunk);
        }
        frames -= chunk;
    }
}
static void SDLCALL audio_limit_input(void *context, SDL_AudioStream *native, int additional, int total) {
    (void)additional; (void)total;
    TKPAudioStreamRef stream = context;
    unsigned char scratch[4096];
    size_t frames = audio_queued(stream);
    while (frames > stream->capacity) {
        size_t chunk = sizeof scratch / stream->frame_bytes;
        if (chunk > frames - stream->capacity) chunk = frames - stream->capacity;
        int bytes = SDL_GetAudioStreamData(native, scratch, (int)(chunk * stream->frame_bytes));
        if (bytes <= 0) break;
        frames = audio_queued(stream);
    }
}
static TKPStatus audio_create(const TKPAudioStreamConfig *config, TKPAudioStreamRef *out) {
    if (!config || !out || config->size < sizeof *config || config->format.size < sizeof config->format ||
        (config->direction != kTKPAudioOutput && config->direction != kTKPAudioInput) ||
        (config->mode != kTKPAudioModeQueue && config->mode != kTKPAudioModeCallback) ||
        (config->mode == kTKPAudioModeCallback && !config->render) ||
        (config->format.sampleFormat != kTKPSampleFloat32 && config->format.sampleFormat != kTKPSampleInt16) ||
        !(config->format.sampleRate >= 1 && config->format.sampleRate <= INT_MAX) ||
        config->format.channels == 0 || config->format.channels > 32) return kTKPStatusInvalid;
    TKPAudioStreamRef stream = calloc(1, sizeof *stream);
    if (!stream) return kTKPStatusNoMemory;
    stream->config = *config;
    stream->frame_bytes = config->format.channels * (config->format.sampleFormat == kTKPSampleFloat32 ? 4 : 2);
    stream->capacity = config->queueFrames ? config->queueFrames : 4096;
    if (stream->capacity > INT_MAX / stream->frame_bytes || config->lowWater > stream->capacity) { free(stream); return kTKPStatusInvalid; }
    SDL_AudioSpec spec = { .format = config->format.sampleFormat == kTKPSampleFloat32 ? SDL_AUDIO_F32 : SDL_AUDIO_S16,
                            .channels = (int)config->format.channels, .freq = (int)config->format.sampleRate };
    SDL_AudioStreamCallback callback = config->mode == kTKPAudioModeCallback ? audio_render :
                                       config->direction == kTKPAudioInput ? audio_limit_input : NULL;
    stream->native = SDL_OpenAudioDeviceStream(audio_device(config->direction), &spec, callback, stream);
    if (!stream->native) { free(stream); return kTKPStatusUnavailable; }
    stream->next = audio_streams;
    audio_streams = stream;
    *out = stream;
    return kTKPStatusSuccess;
}
static TKPStatus audio_start(TKPAudioStreamRef stream) {
    if (!stream) return kTKPStatusInvalid;
    if (stream->config.mode == kTKPAudioModeQueue && stream->config.refill && !stream->timer) {
        TKPStatus status = posix_timer_create(0.01, true, audio_refill, stream, &stream->timer);
        if (status != kTKPStatusSuccess) return status;
    }
    if (SDL_ResumeAudioStreamDevice(stream->native)) return kTKPStatusSuccess;
    if (stream->timer) { posix_timer_cancel(stream->timer); stream->timer = NULL; }
    return kTKPStatusUnavailable;
}
static void audio_stop(TKPAudioStreamRef stream) {
    if (stream->timer) { posix_timer_cancel(stream->timer); stream->timer = NULL; }
    SDL_PauseAudioStreamDevice(stream->native);
}
static void audio_destroy(TKPAudioStreamRef stream) {
    if (!stream) return;
    audio_stop(stream);
    SDL_DestroyAudioStream(stream->native);
    for (TKPAudioStreamRef *link = &audio_streams; *link; link = &(*link)->next) {
        if (*link == stream) { *link = stream->next; break; }
    }
    free(stream);
}
static size_t audio_write(TKPAudioStreamRef stream, const void *data, size_t frames) {
    if (!stream || !data || stream->config.direction != kTKPAudioOutput || stream->config.mode != kTKPAudioModeQueue) return 0;
    size_t queued = audio_queued(stream);
    size_t available = stream->capacity > queued ? stream->capacity - queued : 0;
    if (frames > available) frames = available;
    return frames && SDL_PutAudioStreamData(stream->native, data, (int)(frames * stream->frame_bytes)) ? frames : 0;
}
static size_t audio_read(TKPAudioStreamRef stream, void *data, size_t frames) {
    if (!stream || !data || stream->config.direction != kTKPAudioInput || stream->config.mode != kTKPAudioModeQueue) return 0;
    if (frames > stream->capacity) frames = stream->capacity;
    int bytes = SDL_GetAudioStreamData(stream->native, data, (int)(frames * stream->frame_bytes));
    return bytes > 0 ? (size_t)bytes / stream->frame_bytes : 0;
}
static double audio_latency(TKPAudioStreamRef stream) { return audio_queued(stream) / stream->config.format.sampleRate; }
static const TKPAudioInterface sdl_audio = {
    .size = sizeof(TKPAudioInterface), .version = kTKPAudioVersion,
    .preferredFormat = audio_preferred, .streamCreate = audio_create, .streamStart = audio_start,
    .streamStop = audio_stop, .streamDestroy = audio_destroy, .streamWrite = audio_write,
    .streamRead = audio_read, .queuedFrames = audio_queued, .streamLatency = audio_latency,
};
