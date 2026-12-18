/*
 * Audio output and input as streams of sample frames. An optional extension
 * named "org.tunki.audio".
 *
 * A stream works one of two ways. In queue mode, the usual one, the platform
 * keeps a queue between the application and the device: the application
 * writes frames to an output queue (or reads them from an input queue) on the
 * loop's thread, and the platform asks for more through `refill`, inside
 * `pumpEvents`, whenever the queue holds fewer frames than its low-water
 * mark. No application code ever runs on the audio thread, so a guest that
 * must stay on one thread can use it; the queue's depth is the stream's
 * latency. In callback mode the platform runs `render` on its own audio
 * thread for the lowest latency; that function must not block and must not
 * touch the loop, and hands data over with `postCallback`.
 */
#ifndef TKP_AUDIO_H
#define TKP_AUDIO_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPAudioExtension "org.tunki.audio"
#define kTKPAudioVersion 1

/** A stream the platform is running. */
typedef struct __TKPAudioStream *TKPAudioStreamRef;

typedef TKP_ENUM(int32_t, TKPAudioDirection) {
    kTKPAudioOutput = 0,
    kTKPAudioInput = 1,
};

typedef TKP_ENUM(int32_t, TKPSampleFormat) {
    /** 32-bit floating point samples from -1 to 1, interleaved. */
    kTKPSampleFloat32 = 0,
    /** Signed 16-bit samples, interleaved. */
    kTKPSampleInt16 = 1,
};

typedef struct TKPAudioFormat {
    uint32_t size;
    TKPSampleFormat sampleFormat;
    double sampleRate;
    uint32_t channels;
} TKPAudioFormat;

typedef TKP_ENUM(int32_t, TKPAudioMode) {
    /** The application and the platform exchange frames through a queue on the loop's thread. */
    kTKPAudioModeQueue = 0,
    /** The platform calls the application on its audio thread. */
    kTKPAudioModeCallback = 1,
};

/**
 * Runs on the audio thread, in callback mode. An output stream fills
 * `frames` frames into `buffer`; an input stream finds `frames` frames in it.
 */
typedef void (*TKPAudioRender)(void *context, void *buffer, uint32_t frames);

typedef struct TKPAudioStreamConfig {
    uint32_t size;
    TKPAudioDirection direction;
    TKPAudioFormat format;
    TKPAudioMode mode;
    /** Queue mode: the queue's capacity in frames; zero for the platform's choice. */
    uint32_t queueFrames;
    /** Queue mode: `refill` runs when the queue holds fewer frames than this. */
    uint32_t lowWater;
    /** Queue mode, on the loop's thread: write more (output) or read some (input). Null to poll `queuedFrames` instead. */
    void (*refill)(void *context, TKPAudioStreamRef stream);
    /** Callback mode, on the audio thread. */
    TKPAudioRender render;
    void *context;
} TKPAudioStreamConfig;

typedef struct TKPAudioInterface {
    uint32_t size;
    uint32_t version;
    /** The format the platform would choose for a direction, which a stream may ask for as it is. */
    TKPStatus (*preferredFormat)(TKPAudioDirection direction, TKPAudioFormat *format);
    /** Opens a stream, stopped. The platform may convert between the format asked for and the device's. */
    TKPStatus (*streamCreate)(const TKPAudioStreamConfig *config, TKPAudioStreamRef *stream);
    TKPStatus (*streamStart)(TKPAudioStreamRef stream);
    void (*streamStop)(TKPAudioStreamRef stream);
    void (*streamDestroy)(TKPAudioStreamRef stream);
    /**
     * Queue mode. Appends up to `frames` frames to an output queue, and
     * returns how many fit; or takes up to `frames` from an input queue.
     */
    size_t (*streamWrite)(TKPAudioStreamRef stream, const void *buffer, size_t frames);
    size_t (*streamRead)(TKPAudioStreamRef stream, void *buffer, size_t frames);
    /** Queue mode: frames waiting in the queue. */
    size_t (*queuedFrames)(TKPAudioStreamRef stream);
    /** The delay between a frame being written and heard, or heard and read, in seconds. */
    double (*streamLatency)(TKPAudioStreamRef stream);
} TKPAudioInterface;

#ifdef __cplusplus
}
#endif

#endif
