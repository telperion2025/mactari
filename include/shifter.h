/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* shifter.h — Shifter + GLUE video */
#ifndef SHIFTER_H
#define SHIFTER_H
#include <stdint.h>

typedef struct Shifter {
    uint16_t palette[16];      /* 12-bit 0x0RGB */
    uint8_t  resolution;       /* 0=low 1=mid 2=high(mono) */
    uint16_t sync;             /* 0xFF8262? stored as hsync/vsync reg */
    uint8_t  line_offset;      /* not on stock ST; kept 0 */
    uint32_t base;             /* video base address (set by TOS) */

    /* timing state */
    int line;                  /* current scanline 0..lines-1 */
    int cycle_in_line;         /* 0..511 */
    int frame;                 /* frame counter */
    uint8_t fb[640 * 400 * 4]; /* RGBA framebuffer (high res size) */
    int mono;                  /* 1 = high-res mono output */
    int de;                    /* display enable */
    int hbl, vbl;              /* interrupt flags */
    int vbl_pending;
} Shifter;

struct Machine;
void shifter_reset(struct Machine *m);
void shifter_write(struct Machine *m, uint32_t a, uint16_t v);
uint16_t shifter_read(struct Machine *m, uint32_t a);
void shifter_tick(struct Machine *m); /* advance one CPU cycle worth of video */
void shifter_advance(struct Machine *m, uint64_t cycles); /* bulk advance (Apple Silicon hot path) */
int  shifter_lines(const struct Machine *m);
uint32_t shifter_frame_cycles(const struct Machine *m);
void shifter_render_line(struct Machine *m);

/* mono high-res video mode (mono monitor attached): 224 CPU cycles per
 * line, 501 lines per frame (~71.5 Hz at the PAL clock; nominal 71.2),
 * visible lines 34..433 = 400 rows of 640x1bpp (GLUE documentation:
 * DE lines 34-433).  Color modes stay 512 cycles/line, 313 (PAL) /
 * 263 (NTSC) lines. */
#define MONO_CYCLES_PER_LINE 224
#define MONO_LINES           501
#define MONO_VIS_TOP         34
#define MONO_VIS_LINES       400

#endif
