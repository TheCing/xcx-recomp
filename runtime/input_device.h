// Select a host controller without assigning another device when an explicit one is absent.
#ifndef XCX_INPUT_DEVICE_H
#define XCX_INPUT_DEVICE_H

#include <SDL3/SDL_gamepad.h>

// Caller owns the returned gamepad and serializes SDL access. NULL, empty, or
// "auto" opens the first available gamepad; "none" opens nothing. Other values
// must match one SDL device path exactly. Missing or ambiguous paths fail closed.
SDL_Gamepad *input_device_open(const char *selection);

#endif
