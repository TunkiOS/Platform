/*
 * The device's position, for a platform that has a way to find it. An
 * optional extension named "org.tunki.location". The person's permission is
 * asked for through the "permissions" extension; until it is allowed,
 * `startUpdates` returns `kTKPStatusUnavailable`.
 * Handler callbacks run inside `pumpEvents`.
 */
#ifndef TKP_LOCATION_H
#define TKP_LOCATION_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPLocationExtension "org.tunki.location"
#define kTKPLocationVersion 1

typedef struct TKPLocationFix {
    uint32_t size;
    double latitude;
    double longitude;
    /** Meters, or negative when unknown. */
    double altitude;
    /** The error radius in meters, or negative when unknown. */
    double accuracy;
    /** Meters per second, or negative when unknown. */
    double speed;
    /** Degrees clockwise from north, or negative when unknown. */
    double course;
    /** Seconds since 1970. */
    double timestamp;
} TKPLocationFix;

typedef struct TKPLocationHandler {
    uint32_t size;
    void *context;
    void (*fixUpdated)(void *context, const TKPLocationFix *fix);
    void (*failed)(void *context, TKPStatus status);
} TKPLocationHandler;

typedef struct TKPLocationInterface {
    uint32_t size;
    uint32_t version;
    TKPStatus (*start)(const TKPLocationHandler *handler);
    void (*stop)(void);
    /** Begins and ends updates; `desiredAccuracy` is in meters. */
    TKPStatus (*startUpdates)(double desiredAccuracy);
    void (*stopUpdates)(void);
} TKPLocationInterface;

#ifdef __cplusplus
}
#endif

#endif
