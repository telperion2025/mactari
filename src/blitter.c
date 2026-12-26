/* blitter.c — Atari ST blitter (functional model) */
#include "machine.h"
#include <string.h>

/* register offsets (word index from 0xFF8A00) */
#define BLIT_HALFTONE 0x10 /* words 16-31? actually 0xFF8A20..0xFF8A3E */

void blitter_reset(Machine *m) {
    Blitter *b = &m->blitter;
    memset(b, 0, sizeof *b);
    b->busy = 0;
}

uint16_t blitter_read(Machine *m, uint32_t a) {
    Blitter *b = &m->blitter;
    int idx = (a - 0xFF8A00) / 2;
    if (idx >= 16 && idx < 32) return b->halftone[idx - 16];
    if (idx < 32) return b->reg[idx];
    return 0xFFFF;
}

void blitter_write(Machine *m, uint32_t a, uint16_t v) {
    Blitter *b = &m->blitter;
    int idx = (a - 0xFF8A00) / 2;
    if (idx >= 16 && idx < 32) { b->halftone[idx - 16] = v; return; }
    if (idx < 32) {
        b->reg[idx] = v;
        if (idx == 31) blitter_start(m); /* last register write starts blit (0xFF8A3E) */
    }
}

void blitter_start(Machine *m) {
    Blitter *b = &m->blitter;
    /* estimate work: dest width * height words, ~4 cycles/word + overhead */
    int xcount = b->reg[27] ? b->reg[27] : 64; /* 0xFF8A36? approximate */
    int ycount = b->reg[28] ? b->reg[28] : 1;
    b->cycles_left = (uint32_t)(xcount * ycount * 4 + 64);
    b->busy = 1;
    b->done_cycle = m->cycles + b->cycles_left;
    /* perform the copy immediately (functional), timing via done_cycle */
    uint32_t src = ((uint32_t)b->reg[17] << 16) | b->reg[18]; /* approx src addr regs */
    uint32_t dst = ((uint32_t)b->reg[23] << 16) | b->reg[24];
    int words = xcount * ycount;
    for (int i = 0; i < words; i++) {
        uint16_t w = bus_read16(m, (src + i * 2) & 0xFFFFFF);
        bus_write16(m, (dst + i * 2) & 0xFFFFFF, w);
    }
}

void blitter_advance(Machine *m, uint64_t cpu_cycles) {
    (void)cpu_cycles;
    blitter_tick(m);
}

void blitter_tick(Machine *m) {
    Blitter *b = &m->blitter;
    if (b->busy && m->cycles >= b->done_cycle) {
        b->busy = 0;
        mfp_set_gpip(m, 3, 1); /* blitter done -> GPIP3 */
    }
}
