/* test_ikbd.c — ACIA status register / IRQ / MFP GPIP4 line regression test */
#include "machine.h"
#include <stdio.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void) {
    Machine *m = machine_create(1, 512 * 1024);
    machine_reset(m);

    /* reading 0xFFFC00 must return the STATUS register (TDRE set, RDRF clear) */
    CHECK((ikbd_read(m, 0xFFFC00) & 0x02) != 0); /* TDRE */
    CHECK((ikbd_read(m, 0xFFFC00) & 0x01) == 0); /* RDRF clear */

    /* enable rx interrupt: ctrl = 0x96 (rx irq enable bit 7 set) */
    ikbd_write(m, 0xFFFC00, 0x96);
    CHECK(m->ikbd.ctrl == 0x96);

    /* inject a key: byte lands in rx buffer, RDRF+IRQ set, GPIP4 asserted */
    ikbd_key(m, 0x1C, 1);
    ikbd_tick(m);
    CHECK(m->ikbd.rx_n == 1);
    CHECK((m->ikbd.status & 0x81) == 0x81); /* RDRF | IRQ */
    CHECK((mfp_read(m, 0xFFFA00 + MFP_GPIP) & 0x10) == 0); /* GPIP4 low = asserted */
    CHECK((m->mfp.reg[MFP_IPRA] & 0x10) != 0); /* pending bit for GPIP4 (channel 12) */

    /* enable + unmask GPIP4 (IERA/IMRA bit 4), as EmuTOS does */
    mfp_write(m, 0xFFFA00 + MFP_IERA, 0x10);
    mfp_write(m, 0xFFFA00 + MFP_IMRA, 0x10);
    /* iack at level 6 returns vector 0x4C (VR 0x40 + channel 12) */
    CHECK(mfp_iack(m) == 0x4C);

    /* reading the data register consumes the byte and releases GPIP4 */
    CHECK(ikbd_read(m, 0xFFFC02) == 0x1C);
    CHECK(m->ikbd.rx_n == 0);
    CHECK((m->ikbd.status & 0x81) == 0);
    CHECK((mfp_read(m, 0xFFFA00 + MFP_GPIP) & 0x10) != 0); /* released high */

    /* ACIA reset (ctrl write with reset bits) must also release GPIP4 */
    ikbd_key(m, 0x1C, 1);
    ikbd_tick(m);
    CHECK((mfp_read(m, 0xFFFA00 + MFP_GPIP) & 0x10) == 0);
    ikbd_write(m, 0xFFFC00, 0x03); /* reset */
    CHECK((mfp_read(m, 0xFFFA00 + MFP_GPIP) & 0x10) != 0);

    machine_destroy(m);
    if (failures == 0) printf("test_ikbd: ALL PASS\n");
    return failures ? 1 : 0;
}
