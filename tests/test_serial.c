/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_serial.c — MFP 68901 USART (RS-232) stub + host bridge tests.
 *
 * Covers: register semantics (UCR/RSR/TSR/UDR), tx/rx enable bits,
 * transmit delivery with character-time delay, receive + overrun,
 * interrupt sources I10/I11/I12, loopback, the host rx-file bridge,
 * save-state round-trip (v2 tail + v1 compatibility + host-field
 * preservation), and the tests/demos/serial.bin guest program
 * (full-duplex echo through the virtualized link). */
#include "machine.h"
#include "state.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#define UCR (MFP_BASE + MFP_UCR)
#define RSR (MFP_BASE + MFP_RSR)
#define TSR (MFP_BASE + MFP_TSR)
#define UDR (MFP_BASE + MFP_UDR)

/* host capture of ST->host bytes */
static uint8_t cap_buf[256];
static int cap_n;
static void on_tx(Machine *m, uint8_t byte) {
    (void)m;
    if (cap_n < (int)sizeof cap_buf) cap_buf[cap_n++] = byte;
}

/* advance emulated time without executing the CPU (register-level tests) */
static void advance_cpu(Machine *m, double cpu_cycles) {
    mfp_advance(m, cpu_cycles * MFP_CYCLES_PER_CPU(m));
}

static Machine *new_machine(void) {
    Machine *m = machine_create(1, 512 * 1024);
    machine_reset(m);
    cap_n = 0;
    memset(cap_buf, 0, sizeof cap_buf);
    return m;
}

static void test_reset_defaults(void) {
    Machine *m = new_machine();
    CHECK(mfp_read(m, TSR) == MFP_TSR_EMPTY);       /* buffer empty, tx disabled */
    CHECK(mfp_read(m, RSR) == 0);                   /* rx disabled, no flags */
    CHECK(mfp_read(m, UCR) == 0);
    CHECK(m->mfp.rx_full == 0 && m->mfp.tx_pending == 0);
    machine_destroy(m);
}

static void test_ucr_readback(void) {
    Machine *m = new_machine();
    mfp_write(m, UCR, 0x88);                        /* EmuTOS default: /16 8N1 */
    CHECK(mfp_read(m, UCR) == 0x88);
    machine_destroy(m);
}

static void test_tx_disabled(void) {
    Machine *m = new_machine();
    m->serial_tx = on_tx;
    mfp_write(m, UDR, 0x41);                        /* transmitter not enabled */
    CHECK(m->mfp.tx_pending == 0);
    CHECK(mfp_read(m, TSR) == MFP_TSR_EMPTY);
    advance_cpu(m, 20000);
    CHECK(cap_n == 0);                              /* nothing delivered */
    machine_destroy(m);
}

static void test_tx_delivery(void) {
    Machine *m = new_machine();
    m->serial_tx = on_tx;
    mfp_write(m, TSR, MFP_TSR_ENABLE);              /* enable transmitter */
    CHECK(mfp_read(m, TSR) == (MFP_TSR_ENABLE | MFP_TSR_EMPTY));
    mfp_write(m, UDR, 0x41);
    CHECK(m->mfp.tx_pending == 1);
    CHECK(mfp_read(m, TSR) == MFP_TSR_ENABLE);      /* buffer no longer empty */
    advance_cpu(m, 4000);                           /* less than one char time */
    CHECK(cap_n == 0);
    CHECK(m->mfp.tx_pending == 1);
    advance_cpu(m, 8000);                           /* past the char time */
    CHECK(cap_n == 1 && cap_buf[0] == 0x41);
    CHECK(m->mfp.tx_pending == 0);
    CHECK(mfp_read(m, TSR) == (MFP_TSR_ENABLE | MFP_TSR_EMPTY));
    /* I10 (tx buffer empty) is pending: source 10 -> IPRA bit 2 */
    CHECK((m->mfp.reg[MFP_IPRA] & 0x04) != 0);
    machine_destroy(m);
}

static void test_tx_interrupt(void) {
    Machine *m = new_machine();
    m->serial_tx = on_tx;
    mfp_write(m, MFP_BASE + MFP_VR, 0x40);
    mfp_write(m, TSR, MFP_TSR_ENABLE);
    mfp_write(m, MFP_BASE + MFP_IERA, 0x04);        /* enable I10 (bit 2) */
    mfp_write(m, MFP_BASE + MFP_IMRA, 0x04);        /* unmask I10 */
    mfp_write(m, UDR, 0x42);
    CHECK(m->mfp.irq_line == 0);                    /* not yet delivered */
    advance_cpu(m, 12000);
    CHECK(cap_n == 1);
    CHECK(m->mfp.irq_line == 6);                    /* MFP interrupt asserted */
    CHECK(mfp_iack(m) == 0x40 + MFP_SRC_USART_TX_EMPTY);
    machine_destroy(m);
}

static void test_tx_flush_on_fast_write(void) {
    Machine *m = new_machine();
    m->serial_tx = on_tx;
    mfp_write(m, TSR, MFP_TSR_ENABLE);
    mfp_write(m, UDR, 0x41);
    mfp_write(m, UDR, 0x42);                        /* in-flight byte flushed */
    CHECK(cap_n == 1 && cap_buf[0] == 0x41);
    CHECK(m->mfp.tx_pending == 1 && m->mfp.tx_data == 0x42);
    advance_cpu(m, 12000);
    CHECK(cap_n == 2 && cap_buf[1] == 0x42);
    machine_destroy(m);
}

static void test_rx_disabled(void) {
    Machine *m = new_machine();
    serial_rx_push(m, 0x55);                        /* receiver not enabled */
    CHECK(m->mfp.rx_full == 0);
    CHECK(mfp_read(m, RSR) == 0);
    CHECK((m->mfp.reg[MFP_IPRA] & 0x10) == 0);      /* no I12 pending */
    machine_destroy(m);
}

static void test_rx_receive(void) {
    Machine *m = new_machine();
    mfp_write(m, RSR, MFP_RSR_ENABLE);              /* enable receiver */
    CHECK(mfp_read(m, RSR) == MFP_RSR_ENABLE);
    serial_rx_push(m, 0x55);
    CHECK(m->mfp.rx_full == 1);
    CHECK(mfp_read(m, RSR) == (MFP_RSR_ENABLE | MFP_RSR_FULL));
    /* I12 (rx buffer full): source 12 -> IPRA bit 4 */
    CHECK((m->mfp.reg[MFP_IPRA] & 0x10) != 0);
    CHECK(mfp_read(m, UDR) == 0x55);                /* consume the byte */
    CHECK(m->mfp.rx_full == 0);
    CHECK(mfp_read(m, RSR) == MFP_RSR_ENABLE);      /* flags cleared, enable kept */
    machine_destroy(m);
}

static void test_rx_overrun(void) {
    Machine *m = new_machine();
    mfp_write(m, RSR, MFP_RSR_ENABLE);
    serial_rx_push(m, 0x11);
    serial_rx_push(m, 0x22);                        /* buffer still full */
    CHECK(mfp_read(m, RSR) == (MFP_RSR_ENABLE | MFP_RSR_FULL | MFP_RSR_OVERRUN));
    /* I11 (rx error): source 11 -> IPRA bit 3 */
    CHECK((m->mfp.reg[MFP_IPRA] & 0x08) != 0);
    CHECK(mfp_read(m, UDR) == 0x22);                /* latest byte wins */
    CHECK(mfp_read(m, RSR) == MFP_RSR_ENABLE);      /* overrun cleared on read */
    machine_destroy(m);
}

static void test_rx_disable_clears(void) {
    Machine *m = new_machine();
    mfp_write(m, RSR, MFP_RSR_ENABLE);
    serial_rx_push(m, 0x33);
    CHECK(m->mfp.rx_full == 1);
    mfp_write(m, RSR, 0x00);                        /* disable receiver */
    CHECK(mfp_read(m, RSR) == 0);                   /* all flags cleared */
    CHECK(m->mfp.rx_full == 0);
    machine_destroy(m);
}

static void test_rx_interrupt(void) {
    Machine *m = new_machine();
    mfp_write(m, MFP_BASE + MFP_VR, 0x40);
    mfp_write(m, RSR, MFP_RSR_ENABLE);
    mfp_write(m, MFP_BASE + MFP_IERA, 0x10);        /* enable I12 (bit 4) */
    mfp_write(m, MFP_BASE + MFP_IMRA, 0x10);
    serial_rx_push(m, 0x66);
    CHECK(m->mfp.irq_line == 6);
    CHECK(mfp_iack(m) == 0x40 + MFP_SRC_USART_RX_FULL);
    machine_destroy(m);
}

/* program timer D as the baud generator: prescale /4, data 4 ->
 * 2.4576 MHz / 4 / 4 = 153.6 kHz; with UCR /16 that is 9600 baud.
 * One 8N1 char = 10 bits x 16 expiries x 16 MFP cycles = 2560 MFP
 * cycles ~ 8356 CPU cycles (PAL). */
static void program_9600(Machine *m) {
    mfp_write(m, MFP_BASE + MFP_TCDCR, 0x01);  /* timer D prescale /4 (low nibble) */
    mfp_write(m, MFP_BASE + MFP_TDDR, 4);      /* timer D data = 4 */
    mfp_write(m, UCR, 0x88);                   /* /16 clock, 8N1 */
}

static void test_baud_tx(void) {
    Machine *m = new_machine();
    m->serial_tx = on_tx;
    program_9600(m);
    mfp_write(m, TSR, MFP_TSR_ENABLE);
    mfp_write(m, UDR, 0x41);
    CHECK(m->mfp.tx_bitmode == 1);             /* clocked by timer D */
    CHECK(m->mfp.tx_bits_needed == 10);        /* start+8+stop */
    advance_cpu(m, 8300);                      /* ~2543 MFP cycles < 2560 */
    CHECK(cap_n == 0);
    CHECK(m->mfp.tx_pending == 1);
    advance_cpu(m, 200);                       /* past the char time */
    CHECK(cap_n == 1 && cap_buf[0] == 0x41);
    CHECK(m->mfp.tx_pending == 0);
    machine_destroy(m);
}

static void test_baud_div1(void) {
    /* UCR without the /16 bit: one bit per timer D expiry -> 16x faster */
    Machine *m = new_machine();
    m->serial_tx = on_tx;
    mfp_write(m, MFP_BASE + MFP_TCDCR, 0x01);
    mfp_write(m, MFP_BASE + MFP_TDDR, 4);
    mfp_write(m, UCR, 0x08);                   /* /1 clock, 8N1 */
    mfp_write(m, TSR, MFP_TSR_ENABLE);
    mfp_write(m, UDR, 0x42);
    CHECK(m->mfp.tx_bitmode == 1);
    advance_cpu(m, 400);                       /* char = 160 MFP cyc ~ 522 CPU */
    CHECK(cap_n == 0);
    advance_cpu(m, 200);
    CHECK(cap_n == 1 && cap_buf[0] == 0x42);
    machine_destroy(m);
}

static void test_baud_rx(void) {
    Machine *m = new_machine();
    program_9600(m);
    mfp_write(m, RSR, MFP_RSR_ENABLE);
    serial_rx_push(m, 0x55);
    CHECK(m->mfp.rx_pend == 1);                /* on the wire, not landed */
    CHECK(m->mfp.rx_full == 0);
    advance_cpu(m, 8300);
    CHECK(m->mfp.rx_full == 0);                /* still shifting in */
    advance_cpu(m, 200);
    CHECK(m->mfp.rx_pend == 0);
    CHECK(m->mfp.rx_full == 1);                /* landed after one char */
    CHECK(mfp_read(m, UDR) == 0x55);
    machine_destroy(m);
}

static void test_baud_loopback(void) {
    Machine *m = new_machine();
    m->serial_loopback = 1;
    program_9600(m);
    mfp_write(m, TSR, MFP_TSR_ENABLE);
    mfp_write(m, RSR, MFP_RSR_ENABLE);
    mfp_write(m, UDR, 0x42);
    advance_cpu(m, 9000);                      /* tx char done, rx shifting */
    CHECK(m->mfp.rx_full == 0);
    advance_cpu(m, 9000);                      /* rx char done too */
    CHECK(m->mfp.rx_full == 1);
    CHECK(mfp_read(m, UDR) == 0x42);
    machine_destroy(m);
}

static void test_loopback(void) {
    Machine *m = new_machine();
    m->serial_tx = on_tx;
    m->serial_loopback = 1;
    mfp_write(m, TSR, MFP_TSR_ENABLE);
    mfp_write(m, RSR, MFP_RSR_ENABLE);
    mfp_write(m, UDR, 0x42);
    advance_cpu(m, 12000);
    CHECK(cap_n == 1 && cap_buf[0] == 0x42);       /* host callback still fires */
    CHECK(m->mfp.rx_full == 1);
    CHECK(mfp_read(m, UDR) == 0x42);                /* ...and the byte looped back */
    machine_destroy(m);
}

static void test_rx_file_bridge(void) {
    Machine *m = new_machine();
    FILE *f = tmpfile();
    CHECK(f != NULL);
    if (!f) { machine_destroy(m); return; }
    mfp_write(m, RSR, MFP_RSR_ENABLE);
    fputc('A', f);
    fflush(f);
    m->serial_rx_file = f;
    m->serial_rx_pos = 0;
    advance_cpu(m, 20000);                          /* one poll tick (16384) */
    CHECK(m->mfp.rx_full == 1);
    CHECK(mfp_read(m, UDR) == 'A');
    /* append another byte: delivered on a later tick */
    fseek(f, 0, SEEK_END);
    fputc('B', f);
    fflush(f);
    advance_cpu(m, 20000);
    CHECK(mfp_read(m, UDR) == 'B');
    CHECK(m->serial_rx_pos == 2);
    /* no new data: nothing more arrives */
    advance_cpu(m, 40000);
    CHECK(m->mfp.rx_full == 0);
    m->serial_rx_file = NULL;                       /* machine_destroy would close it */
    fclose(f);
    machine_destroy(m);
}

static void test_state_roundtrip(void) {
    Machine *m = new_machine();
    Machine *m2;
    uint8_t *buf;
    size_t len;
    program_9600(m);                           /* baud-accurate mode */
    mfp_write(m, TSR, MFP_TSR_ENABLE);
    mfp_write(m, RSR, MFP_RSR_ENABLE);
    mfp_write(m, UDR, 0x77);                   /* tx in flight (bitmode) */
    serial_rx_push(m, 0x88);                   /* rx on the wire (bitmode) */
    advance_cpu(m, 1000);                      /* partial char time */
    len = machine_state_size(m);
    buf = malloc(len);
    CHECK(buf != NULL);
    CHECK(machine_state_write(m, buf, len) == 0);

    m2 = machine_create(1, 512 * 1024);
    CHECK(machine_state_read(m2, buf, len) == 0);
    CHECK(m2->mfp.rsr == m->mfp.rsr);
    CHECK(m2->mfp.tsr == m->mfp.tsr);
    CHECK(m2->mfp.rx_pend == 1 && m2->mfp.rx_pend_data == 0x88);
    CHECK(m2->mfp.tx_pending == 1 && m2->mfp.tx_data == 0x77);
    CHECK(m2->mfp.tx_bitmode == 1 && m2->mfp.tx_bits == m->mfp.tx_bits);
    CHECK(m2->mfp.tx_bits_needed == 10);
    CHECK(m2->mfp.usart_div == m->mfp.usart_div);
    /* the restored machine keeps transmitting on the bit clock */
    m2->serial_tx = on_tx;
    cap_n = 0;
    advance_cpu(m2, 9000);
    CHECK(cap_n == 1 && cap_buf[0] == 0x77);
    advance_cpu(m2, 9000);
    CHECK(mfp_read(m2, UDR) == 0x88);          /* rx byte landed too */

    /* v2 compatibility: version patched to 2, 32-byte v3 tail truncated */
    {
        Machine *m3 = machine_create(1, 512 * 1024);
        buf[4] = 2; buf[5] = 0; buf[6] = 0; buf[7] = 0;
        CHECK(machine_state_read(m3, buf, len - 32) == 0);
        CHECK(m3->mfp.tx_pending == 1 && m3->mfp.tx_data == 0x77);
        CHECK(m3->mfp.tx_bitmode == 0);        /* v3 fields default */
        CHECK(m3->mfp.rx_pend == 0);
        machine_destroy(m3);
    }
    /* v1 compatibility: version patched to 1, both tails (64 bytes) cut */
    {
        Machine *m3 = machine_create(1, 512 * 1024);
        buf[4] = 1; buf[5] = 0; buf[6] = 0; buf[7] = 0;
        CHECK(machine_state_read(m3, buf, len - 64) == 0);
        CHECK(m3->mfp.rsr == 0);
        CHECK(m3->mfp.tsr == MFP_TSR_EMPTY);
        CHECK(m3->mfp.rx_full == 0 && m3->mfp.tx_pending == 0);
        CHECK(m3->mfp.tx_bitmode == 0 && m3->mfp.rx_pend == 0);
        machine_destroy(m3);
    }
    free(buf);
    machine_destroy(m2);
    machine_destroy(m);
}

static void test_state_preserves_host_fields(void) {
    Machine *m = new_machine();
    Machine *m2;
    FILE *f = tmpfile();
    uint8_t *buf;
    size_t len;
    CHECK(f != NULL);
    if (!f) { machine_destroy(m); return; }
    m->serial_tx = on_tx;
    m->serial_loopback = 1;
    m->serial_rx_file = f;
    m->serial_rx_pos = 5;
    len = machine_state_size(m);
    buf = malloc(len);
    CHECK(machine_state_write(m, buf, len) == 0);
    m2 = machine_create(1, 512 * 1024);
    /* host fields set on the TARGET survive the load */
    m2->serial_tx = on_tx;
    m2->serial_loopback = 1;
    m2->serial_rx_file = f;
    m2->serial_rx_pos = 5;
    CHECK(machine_state_read(m2, buf, len) == 0);
    CHECK(m2->serial_tx == on_tx);
    CHECK(m2->serial_loopback == 1);
    CHECK(m2->serial_rx_file == f);
    CHECK(m2->serial_rx_pos == 5);
    m->serial_rx_file = NULL;                       /* shared FILE*: close once */
    m2->serial_rx_file = NULL;
    fclose(f);
    free(buf);
    machine_destroy(m2);
    machine_destroy(m);
}

static void load_bin(Machine *m, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL: cannot open %s\n", path); failures++; return; }
    fread(m->ram, 1, m->ram_size, f);
    fclose(f);
}

static void test_guest_demo(void) {
    Machine *m = machine_create(1, 512 * 1024);
    load_bin(m, "tests/demos/serial.bin");
    if (failures) { machine_destroy(m); return; }
    machine_reset(m);
    m->serial_tx = on_tx;
    cap_n = 0;
    memset(cap_buf, 0, sizeof cap_buf);

    machine_run(m, 120000);                         /* greeting "ST>" */
    CHECK(cap_n == 3);
    CHECK(cap_n >= 3 && !memcmp(cap_buf, "ST>", 3));

    serial_rx_push(m, 'H');                         /* host -> ST */
    machine_run(m, 40000);
    serial_rx_push(m, 'I');
    machine_run(m, 40000);

    CHECK(cap_n == 5);                              /* greeting + 2 echoes */
    CHECK(cap_n >= 5 && !memcmp(cap_buf + 3, "HI", 2));
    CHECK(bus_read8(m, 0x4000) == 'H');             /* demo receive buffer */
    CHECK(bus_read8(m, 0x4001) == 'I');
    CHECK((m->mfp.rsr & MFP_RSR_OVERRUN) == 0);     /* no bytes lost */
    machine_destroy(m);
}

int main(void) {
    test_reset_defaults();
    test_ucr_readback();
    test_tx_disabled();
    test_tx_delivery();
    test_tx_interrupt();
    test_tx_flush_on_fast_write();
    test_rx_disabled();
    test_rx_receive();
    test_rx_overrun();
    test_rx_disable_clears();
    test_rx_interrupt();
    test_baud_tx();
    test_baud_div1();
    test_baud_rx();
    test_baud_loopback();
    test_loopback();
    test_rx_file_bridge();
    test_state_roundtrip();
    test_state_preserves_host_fields();
    test_guest_demo();
    if (failures == 0) printf("test_serial: ALL PASS (%d host bytes captured in demo)\n", cap_n);
    return failures ? 1 : 0;
}
