/*
 * Input devices that are not the keyboard and pointer of a window:
 * game controllers, and motion and environment sensors. An optional
 * extension named "org.tunki.input". Handler callbacks run inside `pumpEvents`.
 */
#ifndef TKP_INPUT_H
#define TKP_INPUT_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

#define kTKPInputExtension "org.tunki.input"
#define kTKPInputVersion 1

/** Buttons of a controller laid out like a common gamepad, as bits. */
typedef TKP_OPTIONS(uint32_t, TKPGamepadButtons) {
    kTKPGamepadButtonSouth = 1 << 0,
    kTKPGamepadButtonEast = 1 << 1,
    kTKPGamepadButtonWest = 1 << 2,
    kTKPGamepadButtonNorth = 1 << 3,
    kTKPGamepadButtonLeftShoulder = 1 << 4,
    kTKPGamepadButtonRightShoulder = 1 << 5,
    kTKPGamepadButtonBack = 1 << 6,
    kTKPGamepadButtonStart = 1 << 7,
    kTKPGamepadButtonLeftStick = 1 << 8,
    kTKPGamepadButtonRightStick = 1 << 9,
    kTKPGamepadButtonDPadUp = 1 << 10,
    kTKPGamepadButtonDPadDown = 1 << 11,
    kTKPGamepadButtonDPadLeft = 1 << 12,
    kTKPGamepadButtonDPadRight = 1 << 13,
};

/** The state of a controller; sticks run from -1 to 1 and triggers from 0 to 1. */
typedef struct TKPGamepadState {
    uint32_t size;
    TKPGamepadButtons buttons;
    double leftX, leftY, rightX, rightY;
    double leftTrigger, rightTrigger;
} TKPGamepadState;

typedef TKP_ENUM(int32_t, TKPSensorKind) {
    /** Meters per second squared, three axes, gravity included. */
    kTKPSensorAccelerometer = 0,
    /** Radians per second, three axes. */
    kTKPSensorGyroscope = 1,
    /** Microtesla, three axes. */
    kTKPSensorMagnetometer = 2,
    /** Hectopascals in `x`. */
    kTKPSensorPressure = 3,
    /** Lux in `x`. */
    kTKPSensorAmbientLight = 4,
};

typedef struct TKPSensorReading {
    uint32_t size;
    TKPSensorKind kind;
    double timestamp;
    double x, y, z;
} TKPSensorReading;

typedef struct TKPInputHandler {
    uint32_t size;
    void *context;
    /** A controller was connected or removed; `identifier` stays the same while it is connected. */
    void (*gamepadConnected)(void *context, uint64_t identifier, const char *name, bool connected);
    void (*gamepadChanged)(void *context, uint64_t identifier, const TKPGamepadState *state);
    void (*sensorReading)(void *context, const TKPSensorReading *reading);
} TKPInputHandler;

typedef struct TKPInputInterface {
    uint32_t size;
    uint32_t version;
    TKPStatus (*start)(const TKPInputHandler *handler);
    void (*stop)(void);
    /** Makes a controller rumble for `duration` seconds, at strengths from 0 to 1. */
    TKPStatus (*rumble)(uint64_t identifier, double low, double high, double duration);
    bool (*hasSensor)(TKPSensorKind kind);
    /** Begins and ends readings, `interval` seconds apart at the most. */
    TKPStatus (*startSensor)(TKPSensorKind kind, double interval);
    void (*stopSensor)(TKPSensorKind kind);
} TKPInputInterface;

#ifdef __cplusplus
}
#endif

#endif
