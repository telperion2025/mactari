/* shifter.c — Shifter + GLUE video emulation (stock ST) */
#include "machine.h"
#include <string.h>
#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define HAVE_NEON 1
#endif

#define CYCLES_PER_LINE 512

static int lines_for(const Machine *m) { return m->machine_pal ? 313 : 263; }

int shifter_lines(const Machine *m) { return lines_for(m); }
uint32_t shifter_frame_cycles(const Machine *m) { return (uint32_t)lines_for(m) * CYCLES_PER_LINE; }

void shifter_reset(Machine *m) {
    Shifter *s = &m->shifter;
    memset(s, 0, sizeof *s);
    s->resolution = 0;
    s->base = 0x10000; /* bare-metal default screen address (TOS would set it) */
    s->line = 0;
    s->cycle_in_line = 0;
    s->frame = 0;
    s->mono = !m->machine_pal ? 0 : 0; /* mono high-res selected by config, default color */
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
    if (a == 0xFF8260) { s->resolution = v & 1; return; }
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
    if (s->resolution == 0) { /* low res 320x200x16, planar: 20 groups of 8 bytes (4 plane words per 16 px) */
        uint32_t addr = s->base + (uint32_t)row * 160;
        for (int x = 0; x < 320; x++) {
            int g = x / 16, bit = 15 - (x % 16);
            int ci = 0;
            for (int p = 0; p < 4; p++) {
                uint16_t w = bus_read16(m, addr + g * 8 + p * 2);
                ci |= ((w >> bit) & 1) << p;
            }
            uint8_t c[4]; rgb12(s->palette[ci], c);
            memcpy(&s->fb[(row * FB_WIDTH + x) * 4], c, 4);
        }
        /* right border to 640 */
        uint8_t c[4]; rgb12(s->palette[0], c);
        for (int x = 320; x < FB_WIDTH; x++) memcpy(&s->fb[(row * FB_WIDTH + x) * 4], c, 4);
    } else if (s->resolution == 1) { /* mid res 640x200x4, planar: 40 groups of 4 bytes (2 plane words per 16 px) */
        uint32_t addr = s->base + (uint32_t)row * 160;
        for (int x = 0; x < 640; x++) {
            int g = x / 16, bit = 15 - (x % 16);
            int ci = 0;
            for (int p = 0; p < 2; p++) {
                uint16_t w = bus_read16(m, addr + g * 4 + p * 2);
                ci |= ((w >> bit) & 1) << p;
            }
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
        int to_line_end = CYCLES_PER_LINE - s->cycle_in_line;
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
        machine_update_ipl(m);
        if (m->frame_done) m->frame_done(m);
    }
}
