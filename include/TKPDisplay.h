/*
 * Frame timing and presentation for a platform: what a compositor needs to
 * draw in step with a display and put a finished frame on a window. An
 * optional extension of the platform layer, named "org.tunki.display".
 *
 * A display link calls back once per frame of its display, inside
 * `pumpEvents`. A frame is shown either as pixels the caller drew (`present`)
 * or by the renderer drawing to the window's native surface, then calling
 * `presentSurface` to say the frame is complete.
 */
#ifndef TKP_DISPLAY_H
#define TKP_DISPLAY_H

#include "TKPMonitors.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPDisplayExtension "org.tunki.display"
#define kTKPDisplayVersion 1

/** A display link a platform is running. */
typedef struct __TKPDisplayLink *TKPDisplayLinkRef;

typedef TKP_ENUM(int32_t, TKPPixelFormat) {
    /** 8 bits a channel, blue first in memory, alpha premultiplied. */
    kTKPPixelBgra8 = 0,
    /** 8 bits a channel, red first in memory, alpha premultiplied. */
    kTKPPixelRgba8 = 1,
};

typedef struct TKPPixelBuffer {
    uint32_t size;
    const void *pixels;
    uint32_t width;
    uint32_t height;
    /** Bytes from the start of one row to the next. */
    size_t stride;
    TKPPixelFormat format;
} TKPPixelBuffer;

typedef TKP_ENUM(int32_t, TKPDisplayTimingQuality) {
    kTKPDisplayTimingEstimated = 0,
    kTKPDisplayTimingNative = 1,
};

typedef struct TKPDisplayInterface {
    uint32_t size;
    uint32_t version;

    /**
     * Makes a display link for a display, stopped. `callback` receives the
     * time of the frame about to be shown and of the one after it, in
     * `monotonicTime` seconds.
     */
    TKPStatus (*linkCreate)(size_t display, void (*callback)(void *context, double timestamp, double targetTimestamp), void *context, TKPDisplayLinkRef *link);
    void (*linkStart)(TKPDisplayLinkRef link);
    void (*linkStop)(TKPDisplayLinkRef link);
    void (*linkDestroy)(TKPDisplayLinkRef link);
    /** The seconds one frame of the link lasts. */
    double (*linkFrameDuration)(TKPDisplayLinkRef link);

    /** Shows pixels the caller drew, in the window's content area. */
    TKPStatus (*present)(TKPWindowRef window, const TKPPixelBuffer *buffer);
    /** Tells the platform the renderer finished drawing to the window's native surface. */
    TKPStatus (*presentSurface)(TKPWindowRef window);

    /** Stable-monitor display link; a disconnected monitor invalidates the link. */
    TKPStatus (*linkCreateForMonitor)(TKPMonitorID monitor, void (*callback)(void *context, double timestamp, double targetTimestamp), void *context, TKPDisplayLinkRef *link);
    TKPDisplayTimingQuality (*linkTimingQuality)(TKPDisplayLinkRef link);
    bool (*linkIsValid)(TKPDisplayLinkRef link);

} TKPDisplayInterface;

#ifdef __cplusplus
}
#endif

#endif
