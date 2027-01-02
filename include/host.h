/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* host.h — headless host services: configuration (file + CLI), frame
 * pacing (realtime / warp), and integer-scaled framebuffer dump.
 * Kept separate from main.c so tests can link them without a main(). */
#ifndef HOST_H
#define HOST_H
#include "machine.h"
#include <stdint.h>
#include <time.h>

#define HOST_PATH_MAX 256
#define HOST_MAX_SCALE 8

typedef struct HostConfig {
    int      pal;                   /* 1 = PAL 50 Hz, 0 = NTSC 60 Hz */
    int      mono;                  /* 1 = mono monitor attached (71 Hz high-res) */
    uint32_t ram_kb;
    char     rom[HOST_PATH_MAX];
    char     bin[HOST_PATH_MAX];
    uint32_t load_addr;
    char     floppy0[HOST_PATH_MAX];
    char     floppy1[HOST_PATH_MAX];
    char     hd[HOST_PATH_MAX];
    long     frames;
    uint64_t cycles;
    char     ppm[HOST_PATH_MAX];
    char     audio[HOST_PATH_MAX];
    char     save_state[HOST_PATH_MAX];
    char     load_state[HOST_PATH_MAX];
    char     serial_tx[HOST_PATH_MAX];  /* file: ST->host bytes are appended */
    char     serial_rx[HOST_PATH_MAX];  /* file: appended bytes are fed to the ST */
    int      serial_loopback;           /* 1 = ST tx bytes loop back into its rx */
    int      debug;
    int      gui;                   /* 1 = SDL2 windowed frontend (make gui) */
    int      crt;                   /* 1 = CRT filter in the SDL2 frontend (default off) */
    char     keymap[HOST_PATH_MAX]; /* SDL2 frontend: keymap override file ("" = built-in) */
    int      frames_set;            /* 1 if frames was given explicitly */
    int      realtime_set;         /* 1 if realtime/warp was given explicitly */
    int      realtime;              /* 1 = paced to video rate, 0 = warp */
    int      scale;                 /* integer PPM upscale factor (1..HOST_MAX_SCALE) */
    uint64_t bench;
} HostConfig;

void hconfig_defaults(HostConfig *c);
/* Load key=value pairs from a config file ('#' comments, blank lines
 * ignored). Unknown keys or malformed values return -1. */
int  hconfig_load_file(HostConfig *c, const char *path);
/* Parse CLI arguments, overriding file values. Handles --config FILE
 * (applied first, so CLI always wins regardless of position) plus all
 * host options. Returns 0 on success, -1 on unknown option/bad value. */
int  hconfig_parse_args(HostConfig *c, int argc, char **argv);

/* Write the RGBA framebuffer as a binary PPM, integer-upscaled by
 * `scale` (nearest neighbour, scale clamped to 1..HOST_MAX_SCALE).
 * Returns 0 on success, -1 on I/O error. */
int  host_write_ppm(const Machine *m, const char *path, int scale);

/* Frame pacer: locks presentation to the emulated video rate in
 * realtime mode; warp mode never sleeps. If the host falls more than
 * one frame behind, the deadline resyncs (catch-up, no death spiral). */
typedef struct HostPacer {
    int            realtime;
    double         frame_seconds;
    struct timespec t0;             /* wall clock at init (for fps stats) */
    struct timespec next;           /* next frame deadline */
} HostPacer;

void   host_pacer_init(HostPacer *p, int realtime, double frame_seconds);
void   host_pacer_frame(HostPacer *p);   /* call once per presented frame */
double host_pacer_elapsed(const HostPacer *p); /* wall seconds since init */

#endif
