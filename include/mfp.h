/* mfp.h — Motorola 68901 MFP */
#ifndef MFP_H
#define MFP_H
#include <stdint.h>

typedef struct Mfp {
    uint8_t reg[64];           /* indexed by byte offset from MFP_BASE */
    /* timers */
    uint16_t tdr[4];           /* data registers A,B,C,D */
    uint16_t tcr;              /* timer control: prescale + mode bits */
    int tcount[4];
    /* GPIP */
    uint8_t gpddr, gpireg;
    int gpip_state;            /* external lines (bit5=FDC/HDC, bit4=ACIA, bit3=blitter) */
    uint64_t next_timer_evt;   /* scheduler deadline */
    int irq_line;              /* current IPL contribution (6 or 0) */
    double mfp_acc;            /* fractional MFP-clock accumulator (bulk advance) */
    int psc[4];                /* per-timer prescale counters (bulk advance) */
} Mfp;

struct Machine;
void mfp_reset(struct Machine *m);
void mfp_write(struct Machine *m, uint32_t a, uint8_t v);
uint8_t mfp_read(struct Machine *m, uint32_t a);
void mfp_tick(struct Machine *m);
void mfp_advance(struct Machine *m, double mfp_cycles); /* bulk advance in MFP clocks */
/* CPU clocks: PAL 8.02105 MHz, NTSC 8.05397625 MHz (32.215905 MHz
 * master / 4 — the NTSC color-burst crystal; real NTSC STs run ~0.4%
 * faster than PAL).  WARNING: the PAL branch of MFP_CYCLES_PER_CPU must
 * stay bit-identical to the literal (2.4576 / 8.02105) — golden state
 * hashes depend on that exact double (the scaled form 2457600.0/8021050.0
 * differs by 1 ulp). */
#define CPU_HZ_PAL 8021050.0
#define CPU_HZ_NTSC 8053976.25
#define MFP_CYCLES_PER_CPU(m) ((m)->machine_pal ? (2.4576 / 8.02105) : (2.4576 / 8.05397625))
void mfp_set_gpip(struct Machine *m, int bit, int level); /* external device lines */
int  mfp_iack(struct Machine *m); /* returns vector for IACK, -1 if none */

/* MFP base address on the ST (registers at odd addresses) */
#define MFP_BASE    0xFFFA00

/* register indices (byte offset from MFP_BASE; registers live at odd addresses) */
#define MFP_GPIPDDR 0x01
#define MFP_AER     0x03
#define MFP_DDR     0x05
#define MFP_IERA    0x07
#define MFP_IERB    0x09
#define MFP_IPRA    0x0B
#define MFP_IPRB    0x0D
#define MFP_ISRA    0x0F
#define MFP_ISRB    0x11
#define MFP_IMRA    0x13
#define MFP_IMRB    0x15
#define MFP_VR      0x17
#define MFP_TACR    0x19
#define MFP_TBCR    0x1B
#define MFP_TCDCR   0x1D
#define MFP_TADR    0x1F
#define MFP_TBDR    0x21
#define MFP_TCDR    0x23
#define MFP_TDDR    0x25
#define MFP_SCR     0x27
#define MFP_UCR     0x29
#define MFP_RSR     0x2B
#define MFP_TSR     0x2D
#define MFP_UDR     0x2F

#endif
