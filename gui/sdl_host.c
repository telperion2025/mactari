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
#include <SDL.h>
#include <stdio.h>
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
} SdlHost;

static SdlHost *g_host;
static void (*g_prev_audio)(Machine *, const int16_t *, int);

/* ---- SDL scancode -> Atari ST scancode (IKBD make code; the IKBD
 * layer adds 0x80 for break).  Anchors verified against EmuTOS
 * bios/ikbd.c and Hatari src/keymap.c; the typing cluster matches the
 * repo's ikbd_key() convention (0x1E='A', 0x20='D', 0x30='B').
 * Unmapped keys return 0 and are dropped. */
static uint8_t st_scancode(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_1: return 0x02;
    case SDL_SCANCODE_2: return 0x03;
    case SDL_SCANCODE_3: return 0x04;
    case SDL_SCANCODE_4: return 0x05;
    case SDL_SCANCODE_5: return 0x06;
    case SDL_SCANCODE_6: return 0x07;
    case SDL_SCANCODE_7: return 0x08;
    case SDL_SCANCODE_8: return 0x09;
    case SDL_SCANCODE_9: return 0x0A;
    case SDL_SCANCODE_0: return 0x0B;
    case SDL_SCANCODE_MINUS: return 0x0C;
    case SDL_SCANCODE_EQUALS: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E;
    case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_Q: return 0x10;
    case SDL_SCANCODE_W: return 0x11;
    case SDL_SCANCODE_E: return 0x12;
    case SDL_SCANCODE_R: return 0x13;
    case SDL_SCANCODE_T: return 0x14;
    case SDL_SCANCODE_Y: return 0x15;
    case SDL_SCANCODE_U: return 0x16;
    case SDL_SCANCODE_I: return 0x17;
    case SDL_SCANCODE_O: return 0x18;
    case SDL_SCANCODE_P: return 0x19;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_RETURN: return 0x1C;
    case SDL_SCANCODE_LCTRL: return 0x1D;
    case SDL_SCANCODE_RCTRL: return 0x1D;
    case SDL_SCANCODE_A: return 0x1E;
    case SDL_SCANCODE_S: return 0x1F;
    case SDL_SCANCODE_D: return 0x20;
    case SDL_SCANCODE_F: return 0x21;
    case SDL_SCANCODE_G: return 0x22;
    case SDL_SCANCODE_H: return 0x23;
    case SDL_SCANCODE_J: return 0x24;
    case SDL_SCANCODE_K: return 0x25;
    case SDL_SCANCODE_L: return 0x26;
    case SDL_SCANCODE_SEMICOLON: return 0x27;
    case SDL_SCANCODE_APOSTROPHE: return 0x28;
    case SDL_SCANCODE_GRAVE: return 0x29;
    case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_BACKSLASH: return 0x2B;
    case SDL_SCANCODE_Z: return 0x2C;
    case SDL_SCANCODE_X: return 0x2D;
    case SDL_SCANCODE_C: return 0x2E;
    case SDL_SCANCODE_V: return 0x2F;
    case SDL_SCANCODE_B: return 0x30;
    case SDL_SCANCODE_N: return 0x31;
    case SDL_SCANCODE_M: return 0x32;
    case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34;
    case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_LALT: return 0x38;
    case SDL_SCANCODE_RALT: return 0x38;
    case SDL_SCANCODE_SPACE: return 0x39;
    case SDL_SCANCODE_CAPSLOCK: return 0x3A;
    case SDL_SCANCODE_F1: return 0x3B;
    case SDL_SCANCODE_F2: return 0x3C;
    case SDL_SCANCODE_F3: return 0x3D;
    case SDL_SCANCODE_F4: return 0x3E;
    case SDL_SCANCODE_F5: return 0x3F;
    case SDL_SCANCODE_F6: return 0x40;
    case SDL_SCANCODE_F7: return 0x41;
    case SDL_SCANCODE_F8: return 0x42;
    case SDL_SCANCODE_F9: return 0x43;
    case SDL_SCANCODE_F10: return 0x44;
    case SDL_SCANCODE_HOME: return 0x47;
    case SDL_SCANCODE_UP: return 0x48;
    case SDL_SCANCODE_LEFT: return 0x4B;
    case SDL_SCANCODE_RIGHT: return 0x4D;
    case SDL_SCANCODE_DOWN: return 0x50;
    case SDL_SCANCODE_INSERT: return 0x52;
    case SDL_SCANCODE_DELETE: return 0x53;
    case SDL_SCANCODE_END: return 0x61;
    default: return 0;
    }
}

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
            code = st_scancode(sc);
            if (code) ikbd_key(h->m, code, pressed);
            break;
        }
        case SDL_MOUSEMOTION:
            ikbd_mouse_move(h->m, e.motion.xrel, e.motion.yrel);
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

static void present(SdlHost *h) {
    /* fb bytes are R,G,B,A in memory -> ABGR8888 word on little-endian */
    SDL_UpdateTexture(h->tex, NULL, h->m->shifter.fb, FB_WIDTH * 4);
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

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS) != 0) {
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
    SDL_DestroyTexture(h.tex);
    SDL_DestroyRenderer(h.ren);
    SDL_DestroyWindow(h.win);
    SDL_Quit();
    g_host = NULL;
    fprintf(stderr, "gui: %ld frames, %llu cycles\n", frames,
            (unsigned long long)m->cycles);
    return 0;
}
