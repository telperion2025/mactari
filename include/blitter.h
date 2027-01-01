/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* blitter.h — Atari ST blitter (STE/Mega ST) */
#ifndef BLITTER_H
#define BLITTER_H
#include <stdint.h>

/* Register map (word offsets from 0xFF8A00), per Atari blitter docs and
   EmuTOS include/blitter.h.  Addresses are 24-bit, stored as a big-endian
   32-bit pointer: high word at the lower address (0x...24/0x...32),
   low word at the higher address (0x...26/0x...34). */
#define BLIT_BASE        0xFF8A00
#define BLIT_HALFTONE    0x00   /* 16 words: 0x00-0x1E */
#define BLIT_SRC_X_INC   0x20
#define BLIT_SRC_Y_INC   0x22
#define BLIT_SRC_ADDR_HI 0x24
#define BLIT_SRC_ADDR_LO 0x26
#define BLIT_ENDMASK1    0x28
#define BLIT_ENDMASK2    0x2A
#define BLIT_ENDMASK3    0x2C
#define BLIT_DST_X_INC   0x2E
#define BLIT_DST_Y_INC   0x30
#define BLIT_DST_ADDR_HI 0x32
#define BLIT_DST_ADDR_LO 0x34
#define BLIT_X_COUNT     0x36
#define BLIT_Y_COUNT     0x38
#define BLIT_HOP_OP      0x3A   /* byte 0x3A = HOP, byte 0x3B = OP */
#define BLIT_STATUS_SKEW 0x3C   /* byte 0x3C = status, byte 0x3D = skew */

#define BLIT_HOP_ALL_ONES   0
#define BLIT_HOP_HALFTONE   1
#define BLIT_HOP_SOURCE     2
#define BLIT_HOP_SRC_AND_HT 3

#define BLIT_STATUS_BUSY   0x80
#define BLIT_STATUS_HOG    0x40
#define BLIT_STATUS_SMUDGE 0x20
#define BLIT_STATUS_LINE   0x0F

#define BLIT_SKEW_FXSR 0x80
#define BLIT_SKEW_NFSR 0x40
#define BLIT_SKEW_MASK 0x0F

typedef struct Blitter {
    uint16_t halftone[16];
    int16_t  src_x_incr, src_y_incr;
    uint32_t src_addr;                 /* 24-bit */
    uint16_t endmask_1, endmask_2, endmask_3;
    int16_t  dst_x_incr, dst_y_incr;
    uint32_t dst_addr;                 /* 24-bit */
    uint16_t x_count, y_count;
    uint8_t  hop, op, status, skew;
    int      done_pulse;               /* deferred GPIP3 done interrupt */
} Blitter;

struct Machine;
void blitter_reset(struct Machine *m);
uint8_t  blitter_read8(struct Machine *m, uint32_t a);
uint16_t blitter_read16(struct Machine *m, uint32_t a);
void blitter_write8(struct Machine *m, uint32_t a, uint8_t v);
void blitter_write16(struct Machine *m, uint32_t a, uint16_t v);
void blitter_tick(struct Machine *m);
void blitter_advance(struct Machine *m, uint64_t cpu_cycles); /* bulk */

#endif
