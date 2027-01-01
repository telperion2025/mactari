/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* mfp.c — Motorola 68901 Multi-Function Peripheral */
#include "machine.h"
#include <string.h>

/* MFP clock 2.4576 MHz (own crystal); per-machine CPU ratio is in mfp.h */

/* vector = base + source (I0..I15 map directly) */

void mfp_reset(Machine *m) {
    Mfp *f = &m->mfp;
    memset(f, 0, sizeof *f);
    f->reg[MFP_VR] = 0x40;
    f->irq_line = 0;
    f->gpireg = 0xFF; /* inputs idle high (active low lines) */
    if (m->machine_mono) f->gpireg &= 0x7F; /* GPIP7: mono monitor detected (active low) */
    f->tsr = MFP_TSR_EMPTY; /* transmitter buffer empty (tx disabled) */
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
    if (on) dbg_log(m, DBG_EV_MFP_TIMER, source);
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

/* ---------- USART (RS-232) ----------
 * Semantics (MC68901 datasheet + Atari ST Internals; enable-bit layout
 * confirmed against an EmuTOS boot trace — Rsconf writes UCR=$88,
 * RSR=$01, TSR=$01):
 * - UCR (reg[MFP_UCR]) stores the line format: bit7 = clock /16,
 *   bits 6-5 = data bits (00=8..11=5), bits 4-3 = start/stop
 *   (01=1 stop, 10=1.5, 11=2), bit2 = parity enable, bit1 = parity type.
 * - RSR/TSR bit 0 are the receiver/transmitter enable bits (writable).
 *   Clearing the receiver enable clears all RSR flags (ST Internals).
 * - TSR bit7 (buffer empty) tracks tx_pending; RSR bit7 (buffer full)
 *   tracks rx_full.  Status bits are hardware-controlled.
 * - Baud-accurate clocking: when timer D runs in delay mode (the ST
 *   baud generator — TOS Rsconf programs it), each timer D expiry
 *   advances the USART bit clock (16 expiries per bit when UCR bit7
 *   sets /16); a char completes after start+data+parity+stop bit times
 *   derived from the UCR format.  TX delivers and RX lands on the bit
 *   clock.  When timer D is stopped, a fixed legacy char time
 *   (SERIAL_CHAR_CPU_CYCLES) is used so unprogrammed guests still work.
 * - Writing UDR while a byte is in flight flushes the previous byte
 *   immediately (lossless simplification).  The receiver buffer is one
 *   byte deep like the real chip: a byte pushed while another is on
 *   the wire or unread sets the overrun flag + I11, latest wins.
 * - Interrupts: I12 on rx buffer full, I11 on rx overrun, I10 on tx
 *   buffer empty.  I9 (tx error) is not modelled. */

/* timer D (baud generator) running in delay mode?  TCDCR low nibble. */
static int usart_timer_d_running(Mfp *f) {
    uint8_t tcr = f->reg[MFP_TCDCR] & 0xF;
    return (tcr & 7) != 0 && !(tcr & 8);
}

/* bits per char from the UCR format: start + data + parity + stop */
static int usart_bits_per_char(Mfp *f) {
    uint8_t ucr = f->reg[MFP_UCR];
    int data = 8 - ((ucr >> 5) & 3);          /* bits 6-5: 00=8 .. 11=5 */
    int stop = (ucr >> 3) & 3;                /* bits 4-3 */
    int stops = (stop == 0) ? 1 : (stop == 2 ? 2 : stop); /* 1.5 -> 2 */
    int parity = (ucr & 0x04) ? 1 : 0;       /* bit2 = parity enable */
    return 1 + data + parity + stops;
}

static void usart_rx_land_byte(Machine *m, uint8_t byte) {
    Mfp *f = &m->mfp;
    if (f->rx_full) {
        f->rsr |= MFP_RSR_OVERRUN;
        mfp_set_pending(m, MFP_SRC_USART_RX_ERR, 1);
    }
    f->rx_data = byte;
    f->rx_full = 1;
    f->rsr |= MFP_RSR_FULL;
    mfp_set_pending(m, MFP_SRC_USART_RX_FULL, 1);
}

static void serial_tx_deliver(Machine *m) {
    Mfp *f = &m->mfp;
    uint8_t byte = f->tx_data;
    f->tx_pending = 0;
    f->tsr |= MFP_TSR_EMPTY;
    if (m->serial_tx) m->serial_tx(m, byte);       /* host capture / file */
    if (m->serial_loopback) serial_rx_push(m, byte); /* and/or loop back */
    mfp_set_pending(m, MFP_SRC_USART_TX_EMPTY, 1);
}

/* one USART bit time elapsed (called on timer D expiries, divided by
 * the UCR /16 bit) */
static void usart_bit_clock(Machine *m) {
    Mfp *f = &m->mfp;
    int div = (f->reg[MFP_UCR] & 0x80) ? 16 : 1;
    if (++f->usart_div < div) return;
    f->usart_div = 0;
    if (f->tx_pending && f->tx_bitmode) {
        if (++f->tx_bits >= f->tx_bits_needed) serial_tx_deliver(m);
    }
    if (f->rx_pend) {
        if (++f->rx_bits >= f->rx_bits_needed) {
            uint8_t byte = f->rx_pend_data;
            f->rx_pend = 0;
            usart_rx_land_byte(m, byte);
        }
    }
}

void serial_rx_push(Machine *m, uint8_t byte) {
    Mfp *f = &m->mfp;
    if (!(f->rsr & MFP_RSR_ENABLE)) return; /* receiver disabled: drop */
    if (f->rx_pend) {
        /* previous byte still on the wire: overrun, latest wins */
        f->rsr |= MFP_RSR_OVERRUN;
        mfp_set_pending(m, MFP_SRC_USART_RX_ERR, 1);
    }
    if (usart_timer_d_running(f)) {
        /* baud-accurate: the byte lands after one char time on the
         * timer D bit clock */
        f->rx_pend = 1;
        f->rx_pend_data = byte;
        f->rx_bits = 0;
        f->rx_bits_needed = usart_bits_per_char(f);
        return;
    }
    usart_rx_land_byte(m, byte); /* legacy: lands immediately */
}

/* host -> ST: feed newly appended rx-file bytes to the receiver, one
 * byte per poll tick (the receiver buffer is one byte deep, so a burst
 * would overrun before the guest can read it; ~2 ms per byte gives a
 * polling or interrupt-driven guest ample time).  Polled from
 * mfp_advance every SERIAL_POLL_CPU_CYCLES of emulated time. */
static void serial_poll_rx_file(Machine *m) {
    FILE *f = m->serial_rx_file;
    uint8_t byte;
    long size;
    if (!f) return;
    clearerr(f);
    if (fseek(f, 0, SEEK_END) != 0) return;
    size = ftell(f);
    if (size < 0 || (uint64_t)size <= m->serial_rx_pos) return;
    if (fseek(f, (long)m->serial_rx_pos, SEEK_SET) != 0) return;
    if (fread(&byte, 1, 1, f) != 1) return;
    m->serial_rx_pos++;
    serial_rx_push(m, byte);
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
        case MFP_RSR: return f->rsr;
        case MFP_TSR: return f->tsr;
        case MFP_UDR: {
            /* reading the data register consumes the received byte and
               clears the receiver status flags (enable bit kept) */
            uint8_t v = f->rx_data;
            f->rx_full = 0;
            f->rsr &= MFP_RSR_ENABLE;
            return v;
        }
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
        case MFP_RSR:
            if (v & MFP_RSR_ENABLE) f->rsr |= MFP_RSR_ENABLE;
            else { f->rsr = 0; f->rx_full = 0; f->rx_pend = 0; } /* disable clears all flags */
            return;
        case MFP_TSR:
            if (!(v & MFP_TSR_ENABLE)) f->tx_pending = 0; /* disable aborts tx */
            f->tsr = (uint8_t)((f->tx_pending ? 0 : MFP_TSR_EMPTY) | (v & MFP_TSR_ENABLE));
            return;
        case MFP_UDR:
            if (!(f->tsr & MFP_TSR_ENABLE)) return; /* transmitter disabled */
            if (f->tx_pending) serial_tx_deliver(m); /* flush in-flight byte */
            f->tx_pending = 1;
            f->tx_data = v;
            f->tsr &= ~MFP_TSR_EMPTY;
            if (usart_timer_d_running(f)) {
                /* baud-accurate: clock the char out on the timer D bit clock */
                f->tx_bitmode = 1;
                f->tx_bits = 0;
                f->tx_bits_needed = usart_bits_per_char(f);
            } else {
                f->tx_bitmode = 0; /* legacy fixed char time */
                f->tx_timer = SERIAL_CHAR_CPU_CYCLES * MFP_CYCLES_PER_CPU(m);
            }
            return;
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
    mfp_advance(m, MFP_CYCLES_PER_CPU(m));
}

void mfp_advance(Machine *m, double mfp_cycles) {
    Mfp *f = &m->mfp;
    /* USART legacy mode: fixed char time when timer D is not running */
    if (f->tx_pending && !f->tx_bitmode) {
        f->tx_timer -= mfp_cycles;
        if (f->tx_timer <= 0.0) serial_tx_deliver(m);
    }
    /* USART: poll the host rx file for newly appended bytes */
    if (m->serial_rx_file) {
        m->serial_poll_acc += mfp_cycles;
        if (m->serial_poll_acc >= SERIAL_POLL_CPU_CYCLES * MFP_CYCLES_PER_CPU(m)) {
            m->serial_poll_acc = 0.0;
            serial_poll_rx_file(m);
        }
    }
    f->mfp_acc += mfp_cycles;
    while (f->mfp_acc >= 1.0) {
        f->mfp_acc -= 1.0;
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
            if (++f->psc[t] >= div) {
                f->psc[t] = 0;
                if (f->tcount[t] > 0) f->tcount[t]--;
                if (f->tcount[t] == 0) {
                    f->tcount[t] = f->tdr[t] ? f->tdr[t] : 256;
                    mfp_set_pending(m, timer_source[t], 1);
                    if (t == 3) usart_bit_clock(m); /* timer D = USART baud generator */
                }
            }
        }
    }
}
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
