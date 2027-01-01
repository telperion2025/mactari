/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
   Based in part on do_blit() in EmuTOS vdi/vdi_raster.c:
   Copyright 2002 Joachim Hoenig (blitter)
   Copyright 2003-2025 The EmuTOS development team
   GPL, version 2 or at your option any later version. */
/* blitter.c — Atari ST blitter (STE/Mega ST), functional model.
 *
 * The blit algorithm is a direct port of do_blit() in EmuTOS vdi/vdi_raster.c
 * (EmuTOS's own blitter emulator, "a modified version of a blitter emulator"
 * from the Atari blitter documentation), extended with the HOP stage that
 * do_blit() omits because EmuTOS always calls it with HOP_SOURCE_ONLY.
 * Register map per EmuTOS include/blitter.h.
 *
 * Timing model: the blit runs to completion synchronously when BUSY is
 * written to the status register.  y_count is consumed (decremented to 0)
 * like the real hardware's line counter, so the CPU's `tas` polling
 * write-back (which re-sets BUSY) cannot re-run a finished blit; x_count is
 * preserved because it is a per-line reload value (EmuTOS vdi_line.c arms
 * it once outside its per-plane loop).  The done interrupt (MFP GPIP3) is
 * pulsed deferred via blitter_tick().
 */
#include "machine.h"
#include <string.h>

#define ADDR_MASK 0xFFFFFFu

static uint16_t rd16(Machine *m, uint32_t a) { return bus_read16(m, a & ADDR_MASK); }
static void wr16(Machine *m, uint32_t a, uint16_t v) { bus_write16(m, a & ADDR_MASK, v); }

/* Logic op: op bits select minterms bit0=S&D, bit1=S&~D, bit2=~S&D, bit3=~S&~D
 * (table verbatim from EmuTOS do_blit / vdi_raster.c BM_* cases). */
static uint16_t logic_op(int op, uint16_t s, uint16_t d) {
    switch (op & 0x0F) {
    case 0:  return 0;              /* BM_ALL_WHITE */
    case 1:  return s & d;          /* BM_S_AND_D */
    case 2:  return s & ~d;         /* BM_S_AND_NOTD */
    case 3:  return s;              /* BM_S_ONLY */
    case 4:  return ~s & d;         /* BM_NOTS_AND_D */
    case 5:  return d;              /* BM_D_ONLY */
    case 6:  return s ^ d;          /* BM_S_XOR_D */
    case 7:  return s | d;          /* BM_S_OR_D */
    case 8:  return ~s & ~d;        /* BM_NOT_SORD */
    case 9:  return ~s ^ d;         /* BM_NOT_SXORD */
    case 10: return ~d;             /* BM_NOT_D */
    case 11: return s | ~d;         /* BM_S_OR_NOTD */
    case 12: return ~s;             /* BM_NOT_S */
    case 13: return ~s | d;         /* BM_NOTS_OR_D */
    case 14: return ~s | ~d;        /* BM_NOT_SANDD */
    default: return 0xFFFF;         /* BM_ALL_BLACK */
    }
}

static void blitter_run(Machine *m) {
    Blitter *b = &m->blitter;
    uint32_t src = b->src_addr & ADDR_MASK;
    uint32_t dst = b->dst_addr & ADDR_MASK;
    int src_x = b->src_x_incr, src_y = b->src_y_incr;
    int dst_x = b->dst_x_incr, dst_y = b->dst_y_incr;
    int skew = b->skew & BLIT_SKEW_MASK;
    int fxrs = b->skew & BLIT_SKEW_FXSR;
    int nfsr = b->skew & BLIT_SKEW_NFSR;
    int hop = b->hop & 0x03, op = b->op & 0x0F;
    int lineno = b->status & BLIT_STATUS_LINE;
    uint32_t yc = b->y_count;

    if (!b->x_count || !yc) return;

    while (yc-- > 0) {
        uint32_t xc = b->x_count;
        int first = 1;
        uint32_t src_in = 0;
        uint16_t ht = b->halftone[lineno & 0x0F];
        while (xc > 0) {
            int last = (xc == 1);
            uint16_t s, d, r, mask, out;
            /* read source into the 32-bit shift register (verbatim do_blit) */
            if (src_x >= 0) {
                if (first && fxrs) { src_in = rd16(m, src); src += src_x; }
                src_in <<= 16;
                if (last && nfsr) {
                    src -= src_x;
                } else {
                    src_in |= rd16(m, src);
                    if (!last) src += src_x;
                }
            } else {
                if (first && fxrs) {
                    src_in = rd16(m, src);
                    src += src_x;
                } else {
                    src_in >>= 16;
                }
                if (last && nfsr) {
                    src -= src_x;
                } else {
                    src_in |= ((uint32_t)rd16(m, src) << 16);
                    if (!last) src += src_x;
                }
            }
            s = (uint16_t)(src_in >> skew);
            /* HOP: combine source with halftone before the logic op */
            switch (hop) {
            case BLIT_HOP_ALL_ONES:   s = 0xFFFF; break;
            case BLIT_HOP_HALFTONE:   s = ht; break;
            case BLIT_HOP_SOURCE:     break;
            default:                  s &= ht; break; /* SRC_AND_HT */
            }
            d = rd16(m, dst);
            r = logic_op(op, s, d);
            /* endmask: merge op result with destination */
            if (first)      mask = b->endmask_1;
            else if (last)  mask = b->endmask_3;
            else            mask = b->endmask_2;
            out = (uint16_t)((r & mask) | (d & ~mask));
            wr16(m, dst, out);
            if (!last) dst += dst_x;
            first = 0;
            xc--;
        }
        lineno = (lineno + (dst_y >= 0 ? 1 : 15)) & 0x0F;
        src += src_y;
        dst += dst_y;
    }

    b->src_addr = src & ADDR_MASK;
    b->dst_addr = dst & ADDR_MASK;
    b->y_count = 0;                       /* line counter consumed */
    b->status = (b->status & 0x70) | lineno; /* BUSY cleared, final line # */
    b->done_pulse = 1;
}

void blitter_reset(Machine *m) {
    memset(&m->blitter, 0, sizeof m->blitter);
}

static uint16_t reg_read16(Blitter *b, uint32_t off) {
    if (off < 0x20) return b->halftone[off >> 1];
    switch (off) {
    case BLIT_SRC_X_INC:   return (uint16_t)b->src_x_incr;
    case BLIT_SRC_Y_INC:   return (uint16_t)b->src_y_incr;
    case BLIT_SRC_ADDR_HI: return (uint16_t)(b->src_addr >> 16);
    case BLIT_SRC_ADDR_LO: return (uint16_t)b->src_addr;
    case BLIT_ENDMASK1:    return b->endmask_1;
    case BLIT_ENDMASK2:    return b->endmask_2;
    case BLIT_ENDMASK3:    return b->endmask_3;
    case BLIT_DST_X_INC:   return (uint16_t)b->dst_x_incr;
    case BLIT_DST_Y_INC:   return (uint16_t)b->dst_y_incr;
    case BLIT_DST_ADDR_HI: return (uint16_t)(b->dst_addr >> 16);
    case BLIT_DST_ADDR_LO: return (uint16_t)b->dst_addr;
    case BLIT_X_COUNT:     return b->x_count;
    case BLIT_Y_COUNT:     return b->y_count;
    case BLIT_HOP_OP:      return (uint16_t)((b->hop << 8) | b->op);
    case BLIT_STATUS_SKEW: return (uint16_t)((b->status << 8) | b->skew);
    }
    return 0xFFFF;
}

uint16_t blitter_read16(Machine *m, uint32_t a) {
    return reg_read16(&m->blitter, (a - BLIT_BASE) & 0x3E);
}

uint8_t blitter_read8(Machine *m, uint32_t a) {
    uint32_t off = (a - BLIT_BASE) & 0x3F;
    uint16_t w = reg_read16(&m->blitter, off & 0x3E);
    return (uint8_t)((off & 1) ? (w & 0xFF) : (w >> 8));
}

static void reg_write16(Machine *m, uint32_t off, uint16_t v) {
    Blitter *b = &m->blitter;
    if (off < 0x20) { b->halftone[off >> 1] = v; return; }
    switch (off) {
    case BLIT_SRC_X_INC:   b->src_x_incr = (int16_t)v; break;
    case BLIT_SRC_Y_INC:   b->src_y_incr = (int16_t)v; break;
    case BLIT_SRC_ADDR_HI: b->src_addr = (b->src_addr & 0xFFFFu) | ((uint32_t)v << 16); break;
    case BLIT_SRC_ADDR_LO: b->src_addr = (b->src_addr & 0xFF0000u) | v; break;
    case BLIT_ENDMASK1:    b->endmask_1 = v; break;
    case BLIT_ENDMASK2:    b->endmask_2 = v; break;
    case BLIT_ENDMASK3:    b->endmask_3 = v; break;
    case BLIT_DST_X_INC:   b->dst_x_incr = (int16_t)v; break;
    case BLIT_DST_Y_INC:   b->dst_y_incr = (int16_t)v; break;
    case BLIT_DST_ADDR_HI: b->dst_addr = (b->dst_addr & 0xFFFFu) | ((uint32_t)v << 16); break;
    case BLIT_DST_ADDR_LO: b->dst_addr = (b->dst_addr & 0xFF0000u) | v; break;
    case BLIT_X_COUNT:     b->x_count = v; break;
    case BLIT_Y_COUNT:     b->y_count = v; break;
    case BLIT_HOP_OP:      b->hop = (uint8_t)(v >> 8); b->op = (uint8_t)v; break;
    case BLIT_STATUS_SKEW:
        b->skew = (uint8_t)v;
        b->status = (uint8_t)(v >> 8);
        if (b->status & BLIT_STATUS_BUSY) {
            mfp_set_gpip(m, 3, 0);   /* release done line on new start */
            blitter_run(m);
        }
        break;
    }
}

void blitter_write16(Machine *m, uint32_t a, uint16_t v) {
    reg_write16(m, (a - BLIT_BASE) & 0x3E, v);
}

void blitter_write8(Machine *m, uint32_t a, uint8_t v) {
    Blitter *b = &m->blitter;
    uint32_t off = (a - BLIT_BASE) & 0x3F;
    if (off >= 0x3A) {
        /* byte-wide registers: HOP, OP, status, skew */
        switch (off) {
        case 0x3A: b->hop = v; break;
        case 0x3B: b->op = v; break;
        case 0x3C:
            b->status = v;
            if (v & BLIT_STATUS_BUSY) {
                mfp_set_gpip(m, 3, 0);
                blitter_run(m);
            }
            break;
        case 0x3D: b->skew = v; break;
        }
        return;
    }
    /* byte write into a word register: read-modify-write */
    uint16_t w = reg_read16(b, off & 0x3E);
    if (off & 1) w = (w & 0xFF00) | v;
    else         w = (w & 0x00FF) | ((uint16_t)v << 8);
    reg_write16(m, off & 0x3E, w);
}

void blitter_tick(Machine *m) {
    Blitter *b = &m->blitter;
    if (b->done_pulse) {
        b->done_pulse = 0;
        mfp_set_gpip(m, 3, 1);   /* blitter done -> GPIP3 (active low) */
    }
}

void blitter_advance(Machine *m, uint64_t cpu_cycles) {
    (void)cpu_cycles;
    blitter_tick(m);
}
