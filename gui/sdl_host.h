/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* sdl_host.h — optional SDL2 windowed frontend (build with `make gui`).
 * Kept outside src/ so the headless build and CI never see SDL. */
#ifndef SDL_HOST_H
#define SDL_HOST_H
#include "machine.h"
#include "host.h"

/* Run the windowed frontend until the window is closed, or until
 * --frames N frames when frames was given explicitly.  Paced to the
 * video rate unless --warp/--realtime was passed explicitly.
 * Returns 0 on clean exit, -1 on SDL initialization failure. */
int sdl_run(Machine *m, const HostConfig *cfg);

#endif
