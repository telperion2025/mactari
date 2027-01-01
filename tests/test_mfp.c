/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_mfp.c — MFP timer C 200 Hz interrupt test */
#include "machine.h"
#include <stdio.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void) {
    Machine *m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);       /* reset SSP */
    bus_write32(m, 4, 0x1000);       /* reset PC */
    bus_write32(m, 0x114, 0x2000);   /* vector 0x45 (Timer C) -> handler */

    /* main program at 0x1000: move.w #$2300,sr (IPL 3); bra.s * */
    uint16_t prog[] = { 0x46FC, 0x2300, 0x60FE };
    for (int i = 0; i < 3; i++) bus_write16(m, 0x1000 + i * 2, prog[i]);

    /* handler at 0x2000: addq.l #1,$800 ; move.b #$DF,$FFFA11 (ISRB EOI) ; rte */
    uint8_t hnd[] = {
        0x52, 0xB9, 0x00, 0x00, 0x08, 0x00,
        0x13, 0xFC, 0x00, 0xDF, 0x00, 0xFF, 0xFA, 0x11,
        0x4E, 0x73
    };
    for (unsigned i = 0; i < sizeof hnd; i++) bus_write8(m, 0x2000 + i, hnd[i]);
    machine_reset(m);

    mfp_write(m, MFP_BASE + MFP_VR, 0x48);     /* vector base 0x40, software EOI */
    mfp_write(m, MFP_BASE + MFP_TCDCR, 0x50);  /* Timer C prescale /64 */
    mfp_write(m, MFP_BASE + MFP_TCDR, 192);   /* 2.4576 MHz / 64 / 192 = 200 Hz */
    mfp_write(m, MFP_BASE + MFP_IERB, 0x20);  /* enable I5 (bit 5) */
    mfp_write(m, MFP_BASE + MFP_IMRB, 0x20);  /* unmask I5 */

    machine_run(m, 802105); /* ~0.1 s at 8.02105 MHz -> ~20 Timer C interrupts */

    uint32_t count = bus_read32(m, 0x800);
    CHECK(count >= 15 && count <= 25);
    CHECK((mfp_read(m, MFP_BASE + MFP_VR) & 0xF0) == 0x40);
    /* EOI cleared the in-service bit for I5 */
    CHECK((mfp_read(m, MFP_BASE + MFP_ISRB) & 0x20) == 0);
    if (failures == 0) printf("test_mfp: ALL PASS (%u timer C interrupts)\n", count);
    machine_destroy(m);
    return failures ? 1 : 0;
}