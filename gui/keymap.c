/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* keymap.c - SDL scancode -> Atari ST scancode mapping (IKBD make
 * code; the IKBD layer adds 0x80 for break).  Built-in defaults
 * anchored against EmuTOS bios/ikbd.c (KEYPAD_START 0x67 = keypad
 * 7 8 9 4 5 6 1 2 3 0, KEY_ENTER 0x72) and Hatari's keymap tables
 * (libretro/hatari src/keymap.c: KP_DIVIDE 0x65, KP_MULTIPLY 0x66,
 * KP_MINUS 0x4A, KP_PLUS 0x4E, KP_PERIOD 0x71, HELP 0x62); the
 * typing cluster matches the repo's ikbd_key() convention
 * (0x1E='A', 0x20='D', 0x30='B'). */
#include "keymap.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t map[SDL_NUM_SCANCODES];

typedef struct KeyDefault {
    SDL_Scancode sc;
    uint8_t code;
} KeyDefault;

static const KeyDefault defaults[] = {
    { SDL_SCANCODE_ESCAPE, 0x01 },
    { SDL_SCANCODE_1, 0x02 }, { SDL_SCANCODE_2, 0x03 },
    { SDL_SCANCODE_3, 0x04 }, { SDL_SCANCODE_4, 0x05 },
    { SDL_SCANCODE_5, 0x06 }, { SDL_SCANCODE_6, 0x07 },
    { SDL_SCANCODE_7, 0x08 }, { SDL_SCANCODE_8, 0x09 },
    { SDL_SCANCODE_9, 0x0A }, { SDL_SCANCODE_0, 0x0B },
    { SDL_SCANCODE_MINUS, 0x0C }, { SDL_SCANCODE_EQUALS, 0x0D },
    { SDL_SCANCODE_BACKSPACE, 0x0E }, { SDL_SCANCODE_TAB, 0x0F },
    { SDL_SCANCODE_Q, 0x10 }, { SDL_SCANCODE_W, 0x11 },
    { SDL_SCANCODE_E, 0x12 }, { SDL_SCANCODE_R, 0x13 },
    { SDL_SCANCODE_T, 0x14 }, { SDL_SCANCODE_Y, 0x15 },
    { SDL_SCANCODE_U, 0x16 }, { SDL_SCANCODE_I, 0x17 },
    { SDL_SCANCODE_O, 0x18 }, { SDL_SCANCODE_P, 0x19 },
    { SDL_SCANCODE_LEFTBRACKET, 0x1A }, { SDL_SCANCODE_RIGHTBRACKET, 0x1B },
    { SDL_SCANCODE_RETURN, 0x1C },
    { SDL_SCANCODE_LCTRL, 0x1D }, { SDL_SCANCODE_RCTRL, 0x1D },
    { SDL_SCANCODE_A, 0x1E }, { SDL_SCANCODE_S, 0x1F },
    { SDL_SCANCODE_D, 0x20 }, { SDL_SCANCODE_F, 0x21 },
    { SDL_SCANCODE_G, 0x22 }, { SDL_SCANCODE_H, 0x23 },
    { SDL_SCANCODE_J, 0x24 }, { SDL_SCANCODE_K, 0x25 },
    { SDL_SCANCODE_L, 0x26 }, { SDL_SCANCODE_SEMICOLON, 0x27 },
    { SDL_SCANCODE_APOSTROPHE, 0x28 }, { SDL_SCANCODE_GRAVE, 0x29 },
    { SDL_SCANCODE_LSHIFT, 0x2A }, { SDL_SCANCODE_BACKSLASH, 0x2B },
    { SDL_SCANCODE_Z, 0x2C }, { SDL_SCANCODE_X, 0x2D },
    { SDL_SCANCODE_C, 0x2E }, { SDL_SCANCODE_V, 0x2F },
    { SDL_SCANCODE_B, 0x30 }, { SDL_SCANCODE_N, 0x31 },
    { SDL_SCANCODE_M, 0x32 }, { SDL_SCANCODE_COMMA, 0x33 },
    { SDL_SCANCODE_PERIOD, 0x34 }, { SDL_SCANCODE_SLASH, 0x35 },
    { SDL_SCANCODE_RSHIFT, 0x36 },
    { SDL_SCANCODE_LALT, 0x38 }, { SDL_SCANCODE_RALT, 0x38 },
    { SDL_SCANCODE_SPACE, 0x39 }, { SDL_SCANCODE_CAPSLOCK, 0x3A },
    { SDL_SCANCODE_F1, 0x3B }, { SDL_SCANCODE_F2, 0x3C },
    { SDL_SCANCODE_F3, 0x3D }, { SDL_SCANCODE_F4, 0x3E },
    { SDL_SCANCODE_F5, 0x3F }, { SDL_SCANCODE_F6, 0x40 },
    { SDL_SCANCODE_F7, 0x41 }, { SDL_SCANCODE_F8, 0x42 },
    { SDL_SCANCODE_F9, 0x43 }, { SDL_SCANCODE_F10, 0x44 },
    { SDL_SCANCODE_HOME, 0x47 }, { SDL_SCANCODE_UP, 0x48 },
    { SDL_SCANCODE_LEFT, 0x4B }, { SDL_SCANCODE_RIGHT, 0x4D },
    { SDL_SCANCODE_DOWN, 0x50 },
    { SDL_SCANCODE_INSERT, 0x52 }, { SDL_SCANCODE_DELETE, 0x53 },
    { SDL_SCANCODE_END, 0x61 },       /* ST Undo key position */
    { SDL_SCANCODE_HELP, 0x62 },      /* ST Help */
    /* numeric keypad (EmuTOS KEYPAD_START..END = 7 8 9 4 5 6 1 2 3 0) */
    { SDL_SCANCODE_KP_7, 0x67 }, { SDL_SCANCODE_KP_8, 0x68 },
    { SDL_SCANCODE_KP_9, 0x69 }, { SDL_SCANCODE_KP_4, 0x6A },
    { SDL_SCANCODE_KP_5, 0x6B }, { SDL_SCANCODE_KP_6, 0x6C },
    { SDL_SCANCODE_KP_1, 0x6D }, { SDL_SCANCODE_KP_2, 0x6E },
    { SDL_SCANCODE_KP_3, 0x6F }, { SDL_SCANCODE_KP_0, 0x70 },
    { SDL_SCANCODE_KP_PERIOD, 0x71 }, { SDL_SCANCODE_KP_ENTER, 0x72 },
    { SDL_SCANCODE_KP_DIVIDE, 0x65 }, { SDL_SCANCODE_KP_MULTIPLY, 0x66 },
    { SDL_SCANCODE_KP_MINUS, 0x4A }, { SDL_SCANCODE_KP_PLUS, 0x4E },
};

void keymap_init(void) {
    size_t i;
    memset(map, 0, sizeof map);
    for (i = 0; i < sizeof defaults / sizeof defaults[0]; i++)
        map[defaults[i].sc] = defaults[i].code;
}

uint8_t keymap_lookup(SDL_Scancode sc) {
    if (sc < 0 || sc >= SDL_NUM_SCANCODES) return 0;
    return map[sc];
}

int keymap_load(const char *path) {
    FILE *f = fopen(path, "r");
    char line[256];
    int applied = 0, lineno = 0;
    if (!f) {
        fprintf(stderr, "keymap: cannot open %s - using built-in defaults\n", path);
        return -1;
    }
    while (fgets(line, sizeof line, f)) {
        char *hash = strchr(line, '#');
        char name[128], code_str[32], *end, *sp, *p;
        long code;
        SDL_Scancode sc;
        size_t len;
        lineno++;
        if (hash) *hash = 0;
        /* the last whitespace-separated token is the ST code; everything
           before it is the SDL scancode name (names may contain spaces,
           e.g. "Keypad 7") */
        len = strlen(line);
        while (len && (line[len-1] == '\n' || line[len-1] == '\r' ||
                       line[len-1] == ' ' || line[len-1] == '\t'))
            line[--len] = 0;
        sp = NULL;
        for (p = line; *p; p++)
            if (*p == ' ' || *p == '\t') sp = p;
        if (!sp || sp == line) continue;    /* blank / comment / no code */
        *sp = 0;
        p = sp + 1;
        while (*p == ' ' || *p == '\t') p++;
        if (strlen(line) >= sizeof name || strlen(p) >= sizeof code_str) {
            fprintf(stderr, "keymap: %s:%d: line too long - skipped\n",
                    path, lineno);
            continue;
        }
        strcpy(name, line);
        strcpy(code_str, p);
        /* trim trailing space from the name */
        len = strlen(name);
        while (len && (name[len-1] == ' ' || name[len-1] == '\t'))
            name[--len] = 0;
        if (!name[0] || !code_str[0]) continue;
        sc = SDL_GetScancodeFromName(name);
        if (sc == SDL_SCANCODE_UNKNOWN) {
            fprintf(stderr, "keymap: %s:%d: unknown scancode name '%s' - skipped\n",
                    path, lineno, name);
            continue;
        }
        code = strtol(code_str, &end, 0);
        if (*end != 0 || code < 0 || code > 0x7F) {
            fprintf(stderr, "keymap: %s:%d: bad ST scancode '%s' - skipped\n",
                    path, lineno, code_str);
            continue;
        }
        map[sc] = (uint8_t)code;
        applied++;
    }
    fclose(f);
    fprintf(stderr, "keymap: %d mappings loaded from %s\n", applied, path);
    return applied;
}
