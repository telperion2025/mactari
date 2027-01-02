/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* keymap.h - SDL scancode -> Atari ST scancode mapping for the SDL2
 * frontend (gui/ only; not part of the headless build). */
#ifndef KEYMAP_H
#define KEYMAP_H
#include <SDL.h>
#include <stdint.h>

/* (Re)initialise the mapping table to the built-in defaults
 * (anchored against EmuTOS bios/ikbd.c and Hatari/libretro keymap.c). */
void keymap_init(void);

/* Override mappings from a text file: one per line,
 *   <SDL scancode name> <ST scancode>
 * e.g. "A 0x1E", "Keypad 7 0x67"; '#' starts a comment, names are
 * resolved with SDL_GetScancodeFromName, codes are hex (0x..) or
 * decimal, 0 unmaps the key.  Bad lines are skipped with a warning.
 * Returns the number of mappings applied, or -1 if the file could
 * not be opened (defaults stay active). */
int keymap_load(const char *path);

/* ST make code for an SDL scancode, 0 = unmapped (dropped). */
uint8_t keymap_lookup(SDL_Scancode sc);

#endif
