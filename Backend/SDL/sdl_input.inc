#include "TKPInput.h"

static TKPInputHandler input_handler;
static bool gamepads_started;
static bool enumerate_gamepads;

typedef struct gamepad_record {
    SDL_Gamepad *native;
    SDL_JoystickID id;
    struct gamepad_record *next;
} gamepad_record;
static gamepad_record *gamepads;

static gamepad_record *find_gamepad(SDL_JoystickID id) {
    for (gamepad_record *gamepad = gamepads; gamepad; gamepad = gamepad->next)
        if (gamepad->id == id) return gamepad;
    return NULL;
}
static void gamepad_add(SDL_JoystickID id) {
    if (find_gamepad(id)) return;
    gamepad_record *gamepad = calloc(1, sizeof *gamepad);
    if (!gamepad) return;
    gamepad->native = SDL_OpenGamepad(id);
    if (!gamepad->native) { free(gamepad); return; }
    gamepad->id = id;
    gamepad->next = gamepads;
    gamepads = gamepad;
    if (input_handler.gamepadConnected) input_handler.gamepadConnected(input_handler.context, id, SDL_GetGamepadName(gamepad->native), true);
}
static void gamepad_remove(SDL_JoystickID id) {
    for (gamepad_record **link = &gamepads; *link; link = &(*link)->next) {
        gamepad_record *gamepad = *link;
        if (gamepad->id != id) continue;
        *link = gamepad->next;
        if (input_handler.gamepadConnected) input_handler.gamepadConnected(input_handler.context, id, SDL_GetGamepadName(gamepad->native), false);
        SDL_CloseGamepad(gamepad->native);
        free(gamepad);
        return;
    }
}
static double gamepad_axis(SDL_Gamepad *gamepad, SDL_GamepadAxis axis) {
    Sint16 value = SDL_GetGamepadAxis(gamepad, axis);
    return value < 0 ? value / 32768.0 : value / 32767.0;
}
static void gamepad_changed(SDL_JoystickID id) {
    gamepad_record *record = find_gamepad(id);
    if (!record || !input_handler.gamepadChanged) return;
    SDL_Gamepad *gamepad = record->native;
    const SDL_GamepadButton buttons[] = { SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
        SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
        SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
        SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT };
    TKPGamepadState state = { .size = sizeof state };
    for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; i++)
        if (SDL_GetGamepadButton(gamepad, buttons[i])) state.buttons |= 1u << i;
    state.leftX = gamepad_axis(gamepad, SDL_GAMEPAD_AXIS_LEFTX);
    state.leftY = gamepad_axis(gamepad, SDL_GAMEPAD_AXIS_LEFTY);
    state.rightX = gamepad_axis(gamepad, SDL_GAMEPAD_AXIS_RIGHTX);
    state.rightY = gamepad_axis(gamepad, SDL_GAMEPAD_AXIS_RIGHTY);
    state.leftTrigger = fmax(0, gamepad_axis(gamepad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    state.rightTrigger = fmax(0, gamepad_axis(gamepad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    input_handler.gamepadChanged(input_handler.context, id, &state);
}
static size_t input_enumerate(void) {
    if (!gamepads_started || !enumerate_gamepads) return 0;
    enumerate_gamepads = false;
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    for (int i = 0; i < count && gamepads_started; i++) gamepad_add(ids[i]);
    SDL_free(ids);
    return count > 0 ? (size_t)count : 0;
}
static TKPStatus input_start(const TKPInputHandler *handler) {
    if (!handler || handler->size < sizeof *handler) return kTKPStatusInvalid;
    if (!gamepads_started && !SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return kTKPStatusUnavailable;
    input_handler = *handler;
    gamepads_started = true;
    enumerate_gamepads = true;
    return kTKPStatusSuccess;
}
static void input_stop(void) {
    memset(&input_handler, 0, sizeof input_handler);
    while (gamepads) {
        gamepad_record *next = gamepads->next;
        SDL_CloseGamepad(gamepads->native);
        free(gamepads);
        gamepads = next;
    }
    if (gamepads_started) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    gamepads_started = false;
}
static TKPStatus input_rumble(uint64_t id, double low, double high, double duration) {
    if (id > UINT32_MAX || !(low >= 0 && low <= 1 && high >= 0 && high <= 1 && duration >= 0 && duration <= UINT32_MAX / 1000.0)) return kTKPStatusInvalid;
    gamepad_record *gamepad = find_gamepad((SDL_JoystickID)id);
    if (!gamepad) return kTKPStatusUnavailable;
    return SDL_RumbleGamepad(gamepad->native, (Uint16)(low * UINT16_MAX), (Uint16)(high * UINT16_MAX), (Uint32)(duration * 1000)) ? kTKPStatusSuccess : kTKPStatusUnavailable;
}
static const TKPInputInterface sdl_input = {
    .size = sizeof(TKPInputInterface), .version = kTKPInputVersion,
    .start = input_start, .stop = input_stop, .rumble = input_rumble,
};
