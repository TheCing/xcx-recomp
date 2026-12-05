#include <string.h>

#include "input_device.h"

SDL_Gamepad *input_device_open(const char *selection) {
    if (selection && !strcmp(selection, "none")) return NULL;
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    SDL_Gamepad *pad = NULL;
    if (!selection || !*selection || !strcmp(selection, "auto")) {
        // Preserve the normal single-player policy, including an open failure.
        for (int i = 0; ids && i < count && !pad; i++) pad = SDL_OpenGamepad(ids[i]);
    } else {
        SDL_JoystickID selected = 0;
        int matches = 0;
        for (int i = 0; ids && i < count; i++) {
            const char *path = SDL_GetGamepadPathForID(ids[i]);
            if (path && !strcmp(path, selection)) selected = ids[i], matches++;
        }
        // Never open a substitute, even if the selected device cannot be opened.
        if (matches == 1) pad = SDL_OpenGamepad(selected);
    }
    SDL_free(ids);
    return pad;
}
