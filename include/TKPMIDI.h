/*
 * MIDI for a platform: the system's sources and destinations of MIDI data,
 * receiving from sources, sending to destinations, and endpoints a program
 * creates for others to see. An optional extension of the platform layer,
 * named "org.tunki.midi": a platform without MIDI, or without a backend
 * yet, returns null for it.
 *
 * Data crosses this interface as MIDI 1.0 byte streams: running status is
 * resolved, every message is complete, and a system exclusive message is
 * delivered whole. A framework that speaks Universal MIDI Packets converts
 * at its own edge. Times are seconds on the same clock as the core table's
 * `monotonicTime`; zero means now. Handler callbacks run inside `pumpEvents`.
 */
#ifndef TKP_MIDI_H
#define TKP_MIDI_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPMIDIExtension "org.tunki.midi"
#define kTKPMIDIVersion 1

/** Which way the data of an endpoint flows, from the application's side. */
typedef TKP_ENUM(int32_t, TKPMIDIDirection) {
    /** Data comes out of it: the application receives from it. */
    kTKPMIDISource = 0,
    /** Data goes into it: the application sends to it. */
    kTKPMIDIDestination = 1,
};

/** An endpoint as the system describes it. Strings are valid for the callback only. */
typedef struct TKPMIDIEndpointInfo {
    uint32_t size;
    /** Identifies the endpoint among all of them while it exists; never zero. */
    int32_t endpoint;
    TKPMIDIDirection direction;
    /** The endpoint's own name. */
    const char *name;
    /** The device it belongs to, such as a keyboard; null for an endpoint with no device. */
    const char *device;
    /** The device's maker, or null when unknown. */
    const char *manufacturer;
    /** The device's model, or null when unknown. */
    const char *model;
    /** True for an endpoint some program created, rather than hardware. */
    bool virtualEndpoint;
    /** True when the endpoint exists but cannot carry data now. */
    bool offline;
} TKPMIDIEndpointInfo;

typedef struct TKPMIDIHandler {
    uint32_t size;
    void *context;
    /**
     * Data arrived: from a source that was connected, or at a virtual
     * destination this program created. `timestamp` is when it arrived.
     */
    void (*received)(void *context, int32_t endpoint, double timestamp, const uint8_t *data, size_t length);
    /** Endpoints appeared, disappeared or changed; list them again. */
    void (*endpointsChanged)(void *context);
} TKPMIDIHandler;

typedef struct TKPMIDIInterface {
    uint32_t size;
    uint32_t version;

    void (*setHandler)(const TKPMIDIHandler *handler);

    /** Calls `visit` once for each endpoint, hardware and virtual, sources and destinations. */
    void (*enumerate)(void (*visit)(void *context, const TKPMIDIEndpointInfo *info), void *context);

    /** Starts delivering a source's data to the handler's `received`. */
    TKPStatus (*connect)(int32_t source);
    void (*disconnect)(int32_t source);

    /** Sends complete messages to a destination, to be played at `timestamp`. */
    TKPStatus (*send)(int32_t destination, double timestamp, const uint8_t *data, size_t length);

    /** Creates an endpoint other programs can see, and returns its identifier. */
    TKPStatus (*virtualCreate)(const char *name, TKPMIDIDirection direction, int32_t *endpoint);
    void (*virtualDestroy)(int32_t endpoint);
    /** Puts data out of a virtual source this program created. */
    TKPStatus (*emit)(int32_t source, double timestamp, const uint8_t *data, size_t length);
} TKPMIDIInterface;

#ifdef __cplusplus
}
#endif

#endif
