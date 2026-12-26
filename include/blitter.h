/* blitter.h — Atari ST blitter */
#ifndef BLITTER_H
#define BLITTER_H
#include <stdint.h>

typedef struct Blitter {
    uint16_t reg[32];       /* 0xFF8A00.. */
    uint16_t halftone[16];
    int busy;
    uint64_t done_cycle;
    uint32_t cycles_left;
} Blitter;

struct Machine;
void blitter_reset(struct Machine *m);
void blitter_write(struct Machine *m, uint32_t a, uint16_t v);
uint16_t blitter_read(struct Machine *m, uint32_t a);
void blitter_tick(struct Machine *m);
void blitter_advance(struct Machine *m, uint64_t cpu_cycles); /* bulk */
void blitter_start(struct Machine *m);

#endif
