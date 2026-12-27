/* test_mfp.c — MFP timer C 200 Hz test (real 68901 register map, base 0xFFFA00) */
#include "machine.h"
#include <stdio.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void) {
    Machine *m = machine_create(1, 512 * 1024);
    machine_reset(m);

    /* configure Timer C: prescale /64 (5) in TCDCR high nibble, data 192 -> 200 Hz */
    mfp_write(m, 0xFFFA00 + MFP_TCDCR, 0x50);
    mfp_write(m, 0xFFFA00 + MFP_TCDR, 192);
    mfp_write(m, 0xFFFA00 + MFP_IERB, 0x20); /* enable Timer C (IERB bit 5) */
    mfp_write(m, 0xFFFA00 + MFP_IMRB, 0x20); /* unmask Timer C */

    CHECK((mfp_read(m, 0xFFFA00 + MFP_VR) & 0xF0) == 0x40);

    /* advance ~0.1 s of CPU time in small steps, count rising edges of IPRB bit 5 */
    double total = 802105 * MFP_CYCLES_PER_CPU; /* 0.1 s at 8.02105 MHz */
    int edges = 0, prev = 0;
    for (int i = 0; i < 4000; i++) {
        mfp_advance(m, total / 4000.0);
        int pend = (m->mfp.reg[MFP_IPRB] & 0x20) != 0;
        if (pend) { edges++; m->mfp.reg[MFP_IPRB] &= ~0x20; } /* count each firing (EOI) */
        (void)prev;
    }
    printf("timer C interrupts in 0.1s: %d\n", edges);
    CHECK(edges >= 15 && edges <= 25); /* ~20 expected at 200 Hz */

    /* iack must return vector 0x45 (VR 0x40 + channel 5) and clear pending */
    while (!(m->mfp.reg[MFP_IPRB] & 0x20)) mfp_advance(m, total / 100.0);
    int v = mfp_iack(m);
    CHECK(v == 0x45);
    CHECK((m->mfp.reg[MFP_IPRB] & 0x20) == 0);

    /* FFFA alias must hit the same registers as FF89 alias */
    mfp_write(m, 0xFF8900 + MFP_VR, 0x40);
    CHECK((mfp_read(m, 0xFFFA00 + MFP_VR) & 0xF0) == 0x40);

    /* GPIP idle value: bit7=1, bit0=0 selects a color monitor in EmuTOS's
       monitor detect (bit0 set would negate the byte and force a warm reset) */
    CHECK((mfp_read(m, 0xFFFA00 + MFP_GPIP) & 0x81) == 0x80);

    machine_destroy(m);
    if (failures == 0) printf("test_mfp: ALL PASS\n");
    return failures ? 1 : 0;
}
