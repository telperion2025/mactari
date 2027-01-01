/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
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
    /* USART (RS-232).  Register semantics per MC68901 datasheet + Atari ST
     * Internals: UCR holds the line format (bit7 = clock /16, bits 6-5 =
     * data bits, bits 4-3 = start/stop, bit2 = parity enable, bit1 = parity
     * type) and lives in reg[MFP_UCR].  RSR/TSR bit 0 are the receiver /
     * transmitter ENABLE bits (writable); the status bits are
     * hardware-controlled: RSR bit7 = buffer full, bit6 = overrun error;
     * TSR bit7 = buffer empty. */
    uint8_t rsr;               /* receiver status (bit0 = rx enable) */
    uint8_t tsr;               /* transmitter status (bit0 = tx enable) */
    uint8_t rx_data;           /* received byte, valid while rx_full */
    int     rx_full;           /* receiver buffer holds an unread byte */
    int     tx_pending;        /* a transmitted byte is in flight */
    uint8_t tx_data;           /* byte being transmitted */
    double  tx_timer;          /* legacy mode: MFP clocks until tx completes */
    /* baud-accurate mode (Timer D bit clock; see mfp.c): when timer D runs
     * in delay mode, chars are clocked out/in bit by bit — usart_div counts
     * timer D expiries toward one bit time (16 per bit when UCR bit7 = /16),
     * tx_bits/rx_bits count bit times toward tx_bits_needed/rx_bits_needed
     * (derived from the UCR format).  When timer D is stopped the legacy
     * fixed char time (tx_timer) is used instead. */
    int     tx_bitmode;        /* 1 = tx clocked by the timer D bit clock */
    int     tx_bits;
    int     tx_bits_needed;
    int     usart_div;         /* timer D expiries accumulated toward 1 bit */
    int     rx_pend;           /* host byte on the wire, not yet landed */
    int     rx_bits;
    int     rx_bits_needed;
    uint8_t rx_pend_data;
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

/* USART host bridge (RS-232).  serial_rx_push injects one byte from the
 * host into the MFP receiver (dropped unless RSR bit0 = receiver enable).
 * Transmitted bytes leave via m->serial_tx (host callback) or loop back
 * into the receiver when m->serial_loopback is set. */
void serial_rx_push(struct Machine *m, uint8_t byte);

/* USART interrupt sources (spec 8.2): I12 = rx buffer full, I11 = rx
 * error, I10 = tx buffer empty, I9 = tx error (not modelled by the stub) */
#define MFP_SRC_USART_RX_FULL  12
#define MFP_SRC_USART_RX_ERR   11
#define MFP_SRC_USART_TX_EMPTY 10

/* RSR/TSR status bits */
#define MFP_RSR_ENABLE    0x01   /* bit0: receiver enable (writable) */
#define MFP_RSR_FULL      0x80   /* bit7: receive buffer full */
#define MFP_RSR_OVERRUN   0x40   /* bit6: overrun error */
#define MFP_TSR_ENABLE    0x01   /* bit0: transmitter enable (writable) */
#define MFP_TSR_EMPTY     0x80   /* bit7: transmit buffer empty */

/* Stub character time (legacy fallback when timer D is not running):
 * one byte every ~1 ms (approx 9600 baud 8N1 at 8 MHz).  When the guest
 * programs timer D (like TOS Rsconf does), the USART is clocked bit by
 * bit from timer D expiries instead — baud-accurate (see mfp.c). */
#define SERIAL_CHAR_CPU_CYCLES  8192.0
/* Host rx-file poll interval (~2 ms of emulated time) */
#define SERIAL_POLL_CPU_CYCLES  16384.0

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
