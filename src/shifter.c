/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* shifter.c — Shifter + GLUE video emulation (stock ST) */
#include "machine.h"
#include <string.h>
#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define HAVE_NEON 1
#endif

#define CYCLES_PER_LINE 512

static int lines_for(const Machine *m) {
    if (m->shifter.mono) return MONO_LINES;
    return m->machine_pal ? 313 : 263;
}

static int cycles_per_line(const Machine *m) {
    return m->shifter.mono ? MONO_CYCLES_PER_LINE : CYCLES_PER_LINE;
}

int shifter_lines(const Machine *m) { return lines_for(m); }
uint32_t shifter_frame_cycles(const Machine *m) {
    return (uint32_t)lines_for(m) * (uint32_t)cycles_per_line(m);
}

void shifter_reset(Machine *m) {
    Shifter *s = &m->shifter;
    memset(s, 0, sizeof *s);
    s->resolution = 0;
    s->base = 0x10000; /* bare-metal default screen address (TOS would set it) */
    s->line = 0;
    s->cycle_in_line = 0;
    s->frame = 0;
    s->mono = m->machine_mono; /* mono monitor attached -> 71 Hz high-res mode */
    for (int i = 0; i < 16; i++) s->palette[i] = 0;
}

uint16_t shifter_read(Machine *m, uint32_t a) {
    Shifter *s = &m->shifter;
    if (a >= 0xFF8240 && a < 0xFF8260) return s->palette[(a - 0xFF8240) / 2] & 0xFFF;
    if (a == 0xFF8260) return s->resolution;
    if (a == 0xFF8262) return s->sync;
    if (a == 0xFF8264) return 0; /* STE-only border color */
    if (a == 0xFF8266) return 0;
    if (a == 0xFF8201) return (uint8_t)(s->base >> 16);
    if (a == 0xFF8203) return (uint8_t)(s->base >> 8);
    if (a == 0xFF8205) return (uint8_t)s->base;
    return 0xFFFF;
}

void shifter_write(Machine *m, uint32_t a, uint16_t v) {
    Shifter *s = &m->shifter;
    if (a >= 0xFF8240 && a < 0xFF8260) { s->palette[(a - 0xFF8240) / 2] = v & 0xFFF; return; }
    if (a == 0xFF8260) { s->resolution = v & (s->mono ? 3 : 1); return; }
    if (a == 0xFF8262) { s->sync = v & 0xFF; return; }
    if (a == 0xFF8201) { s->base = (s->base & 0x00FFFF) | ((uint32_t)(v & 0xFF) << 16); return; }
    if (a == 0xFF8203) { s->base = (s->base & 0xFF00FF) | ((uint32_t)(v & 0xFF) << 8); return; }
    if (a == 0xFF8205) { s->base = (s->base & 0xFFFF00) | (v & 0xFF); return; }
}

static void rgb12(uint16_t c, uint8_t *out) {
    out[0] = (uint8_t)(((c >> 8) & 0xF) * 17); /* R */
    out[1] = (uint8_t)(((c >> 4) & 0xF) * 17); /* G */
    out[2] = (uint8_t)((c & 0xF) * 17);        /* B */
    out[3] = 255;
}

void shifter_render_line(Machine *m) {
    Shifter *s = &m->shifter;
    int line = s->line;
    if (s->mono) {
        /* high-res mono 640x400: visible lines 34..433 map to fb rows
         * 0..399, 80 bytes per line, 1 bit per pixel (bit set = black
         * ink on white paper).  Border lines are outside the fb. */
        int row, x;
        if (line < MONO_VIS_TOP || line >= MONO_VIS_TOP + MONO_VIS_LINES) return;
        row = line - MONO_VIS_TOP;
        {
            uint32_t addr = s->base + (uint32_t)row * 80;
            for (x = 0; x < 640; x++) {
                int word = x / 16;
                int bit = 15 - (x % 16);
                uint16_t w = bus_read16(m, addr + word * 2);
                int on = (w >> bit) & 1;
                uint8_t c[4] = { on ? 0 : 255, on ? 0 : 255, on ? 0 : 255, 255 };
                memcpy(&s->fb[(row * FB_WIDTH + x) * 4], c, 4);
            }
        }
        return;
    }
    /* visible window (approximate stock ST): PAL lines 63..262 low res */
    int vis_top = m->machine_pal ? 63 : 47;
    int vis_lines = 200;
    if (line < vis_top || line >= vis_top + vis_lines) {
        /* border line: fill 320 px (or 640) with palette[0] */
        uint8_t c[4]; rgb12(s->palette[0], c);
        int width = (s->resolution == 2) ? 640 : (s->resolution == 1 ? 640 : 320);
        int y = line - 0; if (y < 0 || y >= FB_HEIGHT) return;
        for (int x = 0; x < width && x < FB_WIDTH; x++)
            memcpy(&s->fb[(y * FB_WIDTH + x) * 4], c, 4);
        return;
    }
    int row = line - vis_top;
    if (row >= FB_HEIGHT) return;
    if (s->resolution == 0) { /* low res 320x200x16: 16 pixels per word */
        uint32_t addr = s->base + (uint32_t)row * 160;
#ifdef HAVE_NEON
        /* Apple Silicon NEON path: 16-entry RGBA palette as a 64-byte table,
           de-interleaved into 4 channel vectors (vld4q); each screen word
           yields 4 palette indices; 16 pixels written per group via vtbl2
           lookups per channel + interleaved vst4q store */
        uint8_t pal[64];
        for (int i = 0; i < 16; i++) { uint8_t c[4]; rgb12(s->palette[i], c); memcpy(pal + i * 4, c, 4); }
        uint8x16x4_t palv = vld4q_u8(pal); /* palv.val[c][entry] = channel c */
        uint8x8x2_t tc[4];
        for (int c = 0; c < 4; c++)
            tc[c] = (uint8x8x2_t){ vget_low_u8(palv.val[c]), vget_high_u8(palv.val[c]) };
        uint8_t *dst = &s->fb[(size_t)row * FB_WIDTH * 4];
        for (int g = 0; g < 20; g++) { /* 4 words = 16 pixels per group */
            uint8_t idx[16];
            for (int k = 0; k < 4; k++) {
                uint16_t w = bus_read16(m, addr + (g * 4 + k) * 2);
                idx[k * 4 + 0] = (uint8_t)((w >> 12) & 0xF);
                idx[k * 4 + 1] = (uint8_t)((w >> 8) & 0xF);
                idx[k * 4 + 2] = (uint8_t)((w >> 4) & 0xF);
                idx[k * 4 + 3] = (uint8_t)(w & 0xF);
            }
            uint8x16_t v = vld1q_u8(idx);
            uint8x8_t vlo = vget_low_u8(v), vhi = vget_high_u8(v);
            uint8x16x4_t out;
            for (int c = 0; c < 4; c++)
                out.val[c] = vcombine_u8(vtbl2_u8(tc[c], vlo), vtbl2_u8(tc[c], vhi));
            vst4q_u8(dst + g * 64, out);
        }
#else
        for (int x = 0; x < 320; x++) {
            int word = x / 4;
            int shift = 12 - 4 * (x % 4);
            uint16_t w = bus_read16(m, addr + word * 2);
            int ci = (w >> shift) & 0xF;
            uint8_t c[4]; rgb12(s->palette[ci], c);
            memcpy(&s->fb[(row * FB_WIDTH + x) * 4], c, 4);
        }
#endif
        /* right border to 640 */
        uint8_t c[4]; rgb12(s->palette[0], c);
        for (int x = 320; x < FB_WIDTH; x++) memcpy(&s->fb[(row * FB_WIDTH + x) * 4], c, 4);
    } else if (s->resolution == 1) { /* mid res 640x200x4 */
        uint32_t addr = s->base + (uint32_t)row * 160;
        for (int x = 0; x < 640; x++) {
            int word = x / 8;
            int shift = 14 - 2 * (x % 8);
            uint16_t w = bus_read16(m, addr + word * 2);
            int ci = (w >> shift) & 3;
            uint8_t c[4]; rgb12(s->palette[ci], c);
            memcpy(&s->fb[(row * FB_WIDTH + x) * 4], c, 4);
        }
    } else { /* high res mono 640x400 */
        /* render 2 lines per row */
        for (int sub = 0; sub < 2; sub++) {
            int r = row * 2 + sub;
            if (r >= FB_HEIGHT) break;
            uint32_t addr = s->base + (uint32_t)(r) * 80;
            for (int x = 0; x < 640; x++) {
                int word = x / 16;
                int bit = 15 - (x % 16);
                uint16_t w = bus_read16(m, addr + word * 2);
                int on = (w >> bit) & 1;
                uint8_t c[4] = { on ? 255 : 0, on ? 255 : 0, on ? 255 : 0, 255 };
                memcpy(&s->fb[(r * FB_WIDTH + x) * 4], c, 4);
            }
        }
    }
}

static void shifter_line_end(Machine *m);
void shifter_tick(Machine *m) { shifter_advance(m, 1); }

/* bulk advance: jump to line boundaries instead of per-cycle stepping */
void shifter_advance(Machine *m, uint64_t cycles) {
    Shifter *s = &m->shifter;
    while (cycles > 0) {
        int to_line_end = cycles_per_line(m) - s->cycle_in_line;
        if ((uint64_t)to_line_end > cycles) {
            s->cycle_in_line += (int)cycles;
            cycles = 0;
            break;
        }
        cycles -= to_line_end;
        s->cycle_in_line = 0;
        shifter_line_end(m);
    }
}

static void shifter_line_end(Machine *m) {
    Shifter *s = &m->shifter;
    /* render the line we just finished (line index still = finished line) */
    shifter_render_line(m);
    s->line++;
    if (s->line >= lines_for(m)) {
        s->line = 0;
        s->frame++;
        /* VBL at frame start (IPL 4 autovector $70); cleared when CPU takes it */
        s->vbl_pending = 1;
        dbg_log(m, DBG_EV_VBL, s->frame);
        machine_update_ipl(m);
        if (m->frame_done) m->frame_done(m);
    }
}
