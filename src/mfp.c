/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* mfp.c — Motorola 68901 Multi-Function Peripheral */
#include "machine.h"
#include <string.h>

/* MFP clock 2.4576 MHz vs CPU 8.02105 MHz (PAL) */
#define MFP_CYCLES_PER_CPU (2.4576 / 8.02105)

/* vector = base + source (I0..I15 map directly) */

void mfp_reset(Machine *m) {
    Mfp *f = &m->mfp;
    memset(f, 0, sizeof *f);
    f->reg[MFP_VR] = 0x40;
    f->irq_line = 0;
    f->gpireg = 0xFF; /* inputs idle high (active low lines) */
    m68k_set_ipl(&m->cpu, 0);
}

static void mfp_update_irq(Machine *m) {
    Mfp *f = &m->mfp;
    uint8_t ipra = f->reg[MFP_IPRA], iprb = f->reg[MFP_IPRB];
    uint8_t iera = f->reg[MFP_IERA], ierb = f->reg[MFP_IERB];
    uint8_t imra = f->reg[MFP_IMRA], imrb = f->reg[MFP_IMRB];
    int active = ((ipra & iera & imra) || (iprb & ierb & imrb));
    f->irq_line = active ? 6 : 0;
    machine_update_ipl(m);
}

static void mfp_set_pending(Machine *m, int source, int on) {
    Mfp *f = &m->mfp;
    /* IPRA covers sources 15..8, IPRB sources 7..0; bit position = source & 7 */
    if (source >= 8) {
        int bit = source - 8;
        if (on) f->reg[MFP_IPRA] |= (1 << bit); else f->reg[MFP_IPRA] &= ~(1 << bit);
    } else {
        int bit = source;
        if (on) f->reg[MFP_IPRB] |= (1 << bit); else f->reg[MFP_IPRB] &= ~(1 << bit);
    }
    mfp_update_irq(m);
}

uint8_t mfp_read(Machine *m, uint32_t a) {
    Mfp *f = &m->mfp;
    int idx = (a - MFP_BASE) & 0x3F;
    switch (idx) {
        case MFP_GPIPDDR: return f->gpireg;
        case MFP_DDR: return f->gpddr;
        case MFP_TADR: return (uint8_t)(f->tcount[0] & 0xFF);
        case MFP_TBDR: return (uint8_t)(f->tcount[1] & 0xFF);
        case MFP_TCDR: return (uint8_t)(f->tcount[2] & 0xFF);
        case MFP_TDDR: return (uint8_t)(f->tcount[3] & 0xFF);
        default: return f->reg[idx];
    }
}

void mfp_write(Machine *m, uint32_t a, uint8_t v) {
    Mfp *f = &m->mfp;
    int idx = (a - MFP_BASE) & 0x3F;
    switch (idx) {
        case MFP_GPIPDDR:
            /* writes affect only output bits; external input lines keep their level */
            f->gpireg = (uint8_t)((f->gpireg & ~f->gpddr) | (v & f->gpddr));
            return;
        case MFP_DDR: f->gpddr = v; f->reg[MFP_DDR] = v; return;
        case MFP_TADR: f->tdr[0] = (f->tdr[0] & 0xFF00) | v; f->tcount[0] = f->tdr[0]; return;
        case MFP_TBDR: f->tdr[1] = (f->tdr[1] & 0xFF00) | v; f->tcount[1] = f->tdr[1]; return;
        case MFP_TCDR: f->tdr[2] = (f->tdr[2] & 0xFF00) | v; f->tcount[2] = f->tdr[2]; return;
        case MFP_TDDR: f->tdr[3] = (f->tdr[3] & 0xFF00) | v; f->tcount[3] = f->tdr[3]; return;
        /* in-service / pending clear: written 0 bits clear, 1 bits are ignored */
        case MFP_ISRA: f->reg[MFP_ISRA] &= v; return;
        case MFP_ISRB: f->reg[MFP_ISRB] &= v; mfp_update_irq(m); return;
        case MFP_IPRA: f->reg[MFP_IPRA] &= v; mfp_update_irq(m); return;
        case MFP_IPRB: f->reg[MFP_IPRB] &= v; mfp_update_irq(m); return;
        default: f->reg[idx] = v; mfp_update_irq(m); return;
    }
}

/* external GPIP line: bit 3 = blitter done, bit 4 = ACIA, bit 5 = FDC/HDC (active low) */
void mfp_set_gpip(Machine *m, int bit, int level) {
    Mfp *f = &m->mfp;
    int source = (bit == 3) ? 3 : (bit == 4) ? 6 : (bit == 5) ? 7 : bit;
    /* lines are active-low on hardware; level here: 1 = asserted(low), 0 = released */
    int aer_bit = (f->reg[MFP_AER] >> source) & 1; /* 1 = level-sensitive? AER: 1=level? actually 0=edge 1=level */
    int old = (f->gpireg >> bit) & 1;
    if (level) f->gpireg &= ~(1 << bit); else f->gpireg |= (1 << bit);
    int asserted = !level; /* active low */
    (void)old; (void)aer_bit;
    if (asserted) mfp_set_pending(m, source, 1);
    else if (aer_bit) mfp_set_pending(m, source, 0);
}

static const int prescale_tab[8] = { 0, 4, 10, 16, 50, 64, 100, 200 };

/* timer sources: A=I13, B=I8, C=I5, D=I4 */
static const int timer_source[4] = { 13, 8, 5, 4 };

void mfp_tick(Machine *m) {
    mfp_advance(m, MFP_CYCLES_PER_CPU);
}

/* fractional accumulator lives here */
static double mfp_acc;
void mfp_advance(Machine *m, double mfp_cycles) {
    Mfp *f = &m->mfp;
    mfp_acc += mfp_cycles;
    while (mfp_acc >= 1.0) {
        mfp_acc -= 1.0;
        for (int t = 0; t < 4; t++) {
            /* TCDCR packs timers C (high nibble) and D (low nibble) */
            uint8_t tcr;
            if (t == 0) tcr = f->reg[MFP_TACR];
            else if (t == 1) tcr = f->reg[MFP_TBCR];
            else if (t == 2) tcr = f->reg[MFP_TCDCR] >> 4;
            else tcr = f->reg[MFP_TCDCR] & 0xF;
            int ps = tcr & 7;
            int event_mode = (tcr >> 3) & 1;
            if (ps == 0 || event_mode) continue; /* stopped or event-count */
            int div = prescale_tab[ps];
            /* prescale counter stored in high byte of tdr? use separate array via reg hack: */
            /* we keep prescale counters in tcount high bits is messy; use static array */
            extern int mfp_psc[4];
            if (++mfp_psc[t] >= div) {
                mfp_psc[t] = 0;
                if (f->tcount[t] > 0) f->tcount[t]--;
                if (f->tcount[t] == 0) {
                    f->tcount[t] = f->tdr[t] ? f->tdr[t] : 256;
                    mfp_set_pending(m, timer_source[t], 1);
                }
            }
        }
    }
}
int mfp_psc[4];

/* called by CPU iack at level 6 */
int mfp_iack(Machine *m) {
    Mfp *f = &m->mfp;
    uint8_t ipra = f->reg[MFP_IPRA], iprb = f->reg[MFP_IPRB];
    uint8_t iera = f->reg[MFP_IERA], ierb = f->reg[MFP_IERB];
    uint8_t imra = f->reg[MFP_IMRA], imrb = f->reg[MFP_IMRB];
    for (int src = 15; src >= 0; src--) {
        int bit = src & 7;
        uint8_t ipr = (src >= 8) ? ipra : iprb;
        uint8_t ier = (src >= 8) ? iera : ierb;
        uint8_t imr = (src >= 8) ? imra : imrb;
        if ((ipr & ier & imr) & (1 << bit)) {
            /* set in-service, clear pending */
            if (src >= 8) { f->reg[MFP_ISRA] |= (1 << bit); f->reg[MFP_IPRA] &= ~(1 << bit); }
            else { f->reg[MFP_ISRB] |= (1 << bit); f->reg[MFP_IPRB] &= ~(1 << bit); }
            mfp_update_irq(m);
            return (f->reg[MFP_VR] & 0xF0) + src;
        }
    }
    return 24 + 6; /* spurious: autovector 6 */
}
