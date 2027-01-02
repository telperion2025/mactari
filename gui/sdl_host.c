/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* sdl_host.c — SDL2 windowed frontend (optional host; build `make gui`).
 *
 * Presents the shifter RGBA framebuffer (640x400, R,G,B,A bytes —
 * SDL_PIXELFORMAT_ABGR8888 on little-endian) in a resizable window with
 * logical-size scaling, paces to the emulated video rate, feeds PSG
 * audio through SDL_QueueAudio (the PSG produces one sample per PSG
 * clock = CPU/4 ~ 2 MHz; a box decimator brings it to the device rate),
 * and maps keyboard/mouse to the IKBD.  F11 or Alt+Return toggles
 * fullscreen.  C host only — the Pascal host stays headless.
 *
 * Smoke-testable headless: SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
 *   ./build/st-emu-sdl --rom build/emutos.img --gui --frames 120 --ppm out.ppm
 */
#include "sdl_host.h"
#include "keymap.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SDL_AUDIO_RATE   48000
#define AUDIO_MAX_QUEUE  (SDL_AUDIO_RATE / 4)   /* ~250 ms of samples */

typedef struct SdlAudio {
    SDL_AudioDeviceID dev;
    double step;         /* input (PSG-clock) samples per output sample */
    double acc;
    int32_t sum;
    int n;
    int16_t out[4096];
    int out_n;
} SdlAudio;

typedef struct SdlHost {
    Machine *m;
    const HostConfig *cfg;
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex;
    SdlAudio audio;
    int fullscreen;
    SDL_GameController *pad;
    SDL_JoystickID pad_id;
    int joy_mask;      /* IKBD joystick 0: bit0 up, 1 down, 2 left, 3 right */
    int joy_buttons;   /* nonzero = fire (reported as bit 7) */
    uint8_t *crt_buf;  /* CRT-filtered framebuffer (--crt), else NULL */
    uint16_t crt_row[FB_HEIGHT];  /* vignette row factors, 8.8 fixed */
    uint16_t crt_col[FB_WIDTH];   /* vignette column factors, 8.8 fixed */
} SdlHost;

static SdlHost *g_host;
static void (*g_prev_audio)(Machine *, const int16_t *, int);

/* ---- audio: box-decimate PSG-clock samples to the device rate ---- */
static void audio_feed(SdlAudio *a, const int16_t *buf, int n) {
    int i;
    if (!a->dev) return;
    for (i = 0; i < n; i++) {
        a->sum += buf[i];
        a->n++;
        a->acc += 1.0;
        if (a->acc >= a->step) {
            a->acc -= a->step;
            if (a->out_n < (int)(sizeof a->out / sizeof a->out[0]))
                a->out[a->out_n++] = (int16_t)(a->sum / a->n);
            a->sum = 0;
            a->n = 0;
        }
    }
    if (a->out_n > 0) {
        /* drop instead of building latency when the device lags */
        if ((int)SDL_GetQueuedAudioSize(a->dev) < AUDIO_MAX_QUEUE * 2)
            SDL_QueueAudio(a->dev, a->out, (Uint32)(a->out_n * sizeof(int16_t)));
        a->out_n = 0;
    }
}

static void on_audio_samples(Machine *m, const int16_t *buf, int n) {
    if (g_host) audio_feed(&g_host->audio, buf, n);
    if (g_prev_audio) g_prev_audio(m, buf, n);   /* e.g. --audio FILE */
}

/* ---- gamepad: SDL GameController -> IKBD joystick 0 ----
 * Left stick and dpad drive the direction bits (ikbd.h: bit0 up,
 * bit1 down, bit2 left, bit3 right); the A button is fire. */
#define PAD_AXIS_THRESHOLD 8000   /* of 32767 */

static void pad_apply(SdlHost *h) {
    ikbd_joystick(h->m, 0, h->joy_mask, h->joy_buttons);
}

static void pad_open(SdlHost *h, int device_index) {
    if (h->pad || !SDL_IsGameController(device_index)) return;
    h->pad = SDL_GameControllerOpen(device_index);
    if (!h->pad) return;
    h->pad_id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(h->pad));
    fprintf(stderr, "gamepad: '%s' -> joystick 0 (left stick/dpad, A = fire)\n",
            SDL_GameControllerName(h->pad));
}

static void pad_open_first(SdlHost *h) {
    int i, n = SDL_NumJoysticks();
    for (i = 0; i < n; i++)
        if (SDL_IsGameController(i)) { pad_open(h, i); break; }
    if (!h->pad)
        fprintf(stderr, "gamepad: no controller found\n");
}

static void pad_axis(SdlHost *h, int axis, int value) {
    int mask = h->joy_mask;
    if (axis == 0) {         /* left stick X */
        mask &= ~0x0C;
        if (value < -PAD_AXIS_THRESHOLD) mask |= 0x04;
        else if (value > PAD_AXIS_THRESHOLD) mask |= 0x08;
    } else if (axis == 1) {  /* left stick Y */
        mask &= ~0x03;
        if (value < -PAD_AXIS_THRESHOLD) mask |= 0x01;
        else if (value > PAD_AXIS_THRESHOLD) mask |= 0x02;
    } else return;
    if (mask != h->joy_mask) { h->joy_mask = mask; pad_apply(h); }
}

static void pad_button(SdlHost *h, int button, int pressed) {
    int mask = h->joy_mask, buttons = h->joy_buttons;
    switch (button) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
        if (pressed) mask |= 0x01; else mask &= ~0x01; break;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
        if (pressed) mask |= 0x02; else mask &= ~0x02; break;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
        if (pressed) mask |= 0x04; else mask &= ~0x04; break;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
        if (pressed) mask |= 0x08; else mask &= ~0x08; break;
    case SDL_CONTROLLER_BUTTON_A:
        buttons = pressed ? 1 : 0; break;
    default: return;
    }
    if (mask != h->joy_mask || buttons != h->joy_buttons) {
        h->joy_mask = mask;
        h->joy_buttons = buttons;
        pad_apply(h);
    }
}

/* ---- input ---- */
static void toggle_fullscreen(SdlHost *h) {
    h->fullscreen = !h->fullscreen;
    SDL_SetWindowFullscreen(h->win,
                            h->fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

static int poll_events(SdlHost *h) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT:
            return 1;
        case SDL_KEYDOWN:
        case SDL_KEYUP: {
            SDL_Scancode sc;
            uint8_t code;
            int pressed = e.type == SDL_KEYDOWN;
            if (e.key.repeat) break;
            sc = e.key.keysym.scancode;
            if (sc == SDL_SCANCODE_F11 ||
                (sc == SDL_SCANCODE_RETURN && (e.key.keysym.mod & KMOD_ALT))) {
                if (pressed) toggle_fullscreen(h);
                break;
            }
            code = keymap_lookup(sc);
            if (code) ikbd_key(h->m, code, pressed);
            break;
        }
        case SDL_MOUSEMOTION:
            ikbd_mouse_move(h->m, e.motion.xrel, e.motion.yrel);
            break;
        case SDL_CONTROLLERAXISMOTION:
            if (h->pad && e.caxis.which == h->pad_id)
                pad_axis(h, e.caxis.axis, e.caxis.value);
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP:
            if (h->pad && e.cbutton.which == h->pad_id)
                pad_button(h, e.cbutton.button,
                           e.type == SDL_CONTROLLERBUTTONDOWN);
            break;
        case SDL_CONTROLLERDEVICEADDED:
            pad_open(h, e.cdevice.which);
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            if (h->pad && e.cdevice.which == h->pad_id) {
                SDL_GameControllerClose(h->pad);
                h->pad = NULL;
                h->joy_mask = 0;
                h->joy_buttons = 0;
                pad_apply(h);
                fprintf(stderr, "gamepad: disconnected\n");
            }
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP: {
            int pressed = e.type == SDL_MOUSEBUTTONDOWN;
            /* ikbd button 0 = left, 1 = right (ikbd_report_mouse) */
            if (e.button.button == SDL_BUTTON_LEFT)
                ikbd_mouse_button(h->m, 0, pressed);
            else if (e.button.button == SDL_BUTTON_RIGHT)
                ikbd_mouse_button(h->m, 1, pressed);
            break;
        }
        default:
            break;
        }
    }
    return 0;
}

/* ---- CRT filter (--crt, default off) ----
 * Software post-process over the RGBA framebuffer: scanlines (odd
 * rows darkened), an aperture-grille triple (every 3rd column
 * darkened) and a separable quadratic vignette.  Integer 8.8 fixed
 * point factors, precomputed per row/column at init; the default
 * (filter off) presentation path is untouched. */
static void crt_init(SdlHost *h) {
    int x, y;
    h->crt_buf = malloc((size_t)FB_WIDTH * FB_HEIGHT * 4);
    if (!h->crt_buf) {
        fprintf(stderr, "crt: out of memory - filter disabled\n");
        return;
    }
    for (y = 0; y < FB_HEIGHT; y++) {
        int dy = y - FB_HEIGHT / 2;
        h->crt_row[y] = (uint16_t)(256 - (dy * dy >> 12));
    }
    for (x = 0; x < FB_WIDTH; x++) {
        int dx = x - FB_WIDTH / 2;
        h->crt_col[x] = (uint16_t)(256 - (dx * dx >> 11));
    }
    fprintf(stderr, "crt: scanlines + aperture grille + vignette enabled\n");
}

static void crt_apply(SdlHost *h) {
    const uint8_t *fb = h->m->shifter.fb;
    uint8_t *out = h->crt_buf;
    int x, y;
    for (y = 0; y < FB_HEIGHT; y++) {
        uint32_t rowf = h->crt_row[y];
        if (y & 1) rowf = (rowf * 158) >> 8;      /* scanline: x0.62 */
        for (x = 0; x < FB_WIDTH; x++) {
            uint32_t f = (rowf * h->crt_col[x]) >> 8;
            const uint8_t *px = fb + ((size_t)y * FB_WIDTH + x) * 4;
            uint8_t *o = out + ((size_t)y * FB_WIDTH + x) * 4;
            if (x % 3 == 2) f = (f * 217) >> 8;   /* grille: x0.85 */
            o[0] = (uint8_t)((px[0] * f) >> 8);
            o[1] = (uint8_t)((px[1] * f) >> 8);
            o[2] = (uint8_t)((px[2] * f) >> 8);
            o[3] = px[3];
        }
    }
}

static void present(SdlHost *h) {
    /* fb bytes are R,G,B,A in memory -> ABGR8888 word on little-endian */
    if (h->crt_buf) {
        crt_apply(h);
        SDL_UpdateTexture(h->tex, NULL, h->crt_buf, FB_WIDTH * 4);
    } else {
        SDL_UpdateTexture(h->tex, NULL, h->m->shifter.fb, FB_WIDTH * 4);
    }
    SDL_RenderClear(h->ren);
    SDL_RenderCopy(h->ren, h->tex, NULL, NULL);
    SDL_RenderPresent(h->ren);
}

int sdl_run(Machine *m, const HostConfig *cfg) {
    SdlHost h;
    SDL_AudioSpec want, have;
    HostPacer pacer;
    double cpu_hz, frame_seconds;
    long limit, frames;
    int scale, paced, quit;

    memset(&h, 0, sizeof h);
    h.m = m;
    h.cfg = cfg;
    g_host = &h;

    keymap_init();
    if (cfg->keymap[0])
        keymap_load(cfg->keymap);   /* failure keeps the built-in defaults */
    pad_open_first(&h);
    if (cfg->crt) crt_init(&h);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS |
                 SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        g_host = NULL;
        return -1;
    }
    scale = cfg->scale < 1 ? 1 : cfg->scale;
    h.win = SDL_CreateWindow("mactari — Atari ST emulator",
                             SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             FB_WIDTH * scale, FB_HEIGHT * scale,
                             SDL_WINDOW_RESIZABLE);
    if (!h.win) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        SDL_Quit();
        g_host = NULL;
        return -1;
    }
    h.ren = SDL_CreateRenderer(h.win, -1, SDL_RENDERER_ACCELERATED);
    if (!h.ren)
        h.ren = SDL_CreateRenderer(h.win, -1, SDL_RENDERER_SOFTWARE);
    if (!h.ren) {
        fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
        SDL_DestroyWindow(h.win);
        SDL_Quit();
        g_host = NULL;
        return -1;
    }
    SDL_RenderSetLogicalSize(h.ren, FB_WIDTH, FB_HEIGHT);
    h.tex = SDL_CreateTexture(h.ren, SDL_PIXELFORMAT_ABGR8888,
                              SDL_TEXTUREACCESS_STREAMING, FB_WIDTH, FB_HEIGHT);
    if (!h.tex) {
        fprintf(stderr, "SDL_CreateTexture: %s\n", SDL_GetError());
        SDL_DestroyRenderer(h.ren);
        SDL_DestroyWindow(h.win);
        SDL_Quit();
        g_host = NULL;
        return -1;
    }

    /* audio: queue mode (no callback); decimate PSG clock -> device */
    memset(&want, 0, sizeof want);
    want.freq = SDL_AUDIO_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 1024;
    h.audio.dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    cpu_hz = m->machine_pal ? CPU_HZ_PAL : CPU_HZ_NTSC;
    if (h.audio.dev) {
        h.audio.step = (cpu_hz / 4.0) / (double)have.freq;
        SDL_PauseAudioDevice(h.audio.dev, 0);
        g_prev_audio = m->audio_samples;
        m->audio_samples = on_audio_samples;
        fprintf(stderr, "audio: %d Hz mono (PSG clock %.0f Hz decimated)\n",
                have.freq, cpu_hz / 4.0);
    } else {
        fprintf(stderr, "audio: no device (%s) — continuing silent\n",
                SDL_GetError());
    }

    /* GUI defaults to paced realtime; --warp/--realtime overrides */
    paced = cfg->realtime_set ? cfg->realtime : 1;
    frame_seconds = (double)machine_frame_cycles(m) / cpu_hz;
    host_pacer_init(&pacer, paced, frame_seconds);
    limit = cfg->frames_set ? cfg->frames : 0;
    frames = 0;
    quit = 0;
    while (!quit) {
        quit = poll_events(&h);
        if (quit) break;
        machine_run_frame(m);
        present(&h);
        host_pacer_frame(&pacer);
        frames++;
        if (limit > 0 && frames >= limit) break;
    }

    if (h.audio.dev) {
        SDL_CloseAudioDevice(h.audio.dev);
        m->audio_samples = g_prev_audio;
        g_prev_audio = NULL;
    }
    if (h.pad) SDL_GameControllerClose(h.pad);
    free(h.crt_buf);
    SDL_DestroyTexture(h.tex);
    SDL_DestroyRenderer(h.ren);
    SDL_DestroyWindow(h.win);
    SDL_Quit();
    g_host = NULL;
    fprintf(stderr, "gui: %ld frames, %llu cycles\n", frames,
            (unsigned long long)m->cycles);
    return 0;
}
