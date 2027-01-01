/* test_fdc.c — WD1772 + DMA read sector from a .ST image */
#include "machine.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void) {
    /* build a 720KB .ST image: sector 1 (track 0, side 0, sector 1) filled with 0x5A */
    const char *path = "/tmp/test_fdc.st";
    FILE *f = fopen(path, "wb");
    uint8_t sector[512];
    memset(sector, 0x5A, sizeof sector);
    long total = 80 * 1 * 9 * 512;
    uint8_t zero[512] = {0};
    for (long i = 0; i < total / 512; i++) {
        if (i == 0) fwrite(sector, 1, 512, f); /* sector 1 = offset 0 */
        else fwrite(zero, 1, 512, f);
    }
    fclose(f);

    Machine *m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    uint16_t nop[] = { 0x4E71 };
    bus_write16(m, 0x1000, nop[0]);
    machine_reset(m);
    CHECK(fdc_open_image(m, 0, path) == 0);

    /* emulate TOS-style access: select FDC registers via the control word
       (0xFF8606) and read/write them through the data word (0xFF8604):
       FDC_TR = 0x82 (track), FDC_SR = 0x84 (sector), FDC_CS = 0x80 (cmd/status) */
    Fdc *fd = &m->fdc;
    fdc_write(m, 0xFF8606, 0x82); fdc_write(m, 0xFF8604, 0);    /* track = 0 */
    fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, 1);    /* sector = 1 */
    fdc_write(m, 0xFF8609, 0x00);                               /* dma addr high */
    fdc_write(m, 0xFF860B, 0x40);                               /* dma addr mid */
    fdc_write(m, 0xFF860D, 0x00);                               /* dma addr low */
    fdc_write(m, 0xFF8606, 0x80);                               /* select cmd/status */
    fdc_write(m, 0xFF8604, 0x80); /* READ SECTOR (single) */
    machine_run(m, 100000); /* plenty for 512 bytes * 8 cycles + overhead */
    CHECK(bus_read8(m, 0x4000) == 0x5A);
    CHECK(bus_read8(m, 0x4000 + 511) == 0x5A);
    CHECK(fd->irq == 1);

    /* runtime eject (M7 disk UI): present cleared, idempotent, and a
       subsequent read on the empty drive reports the error status bit */
    CHECK(fdc_eject_image(m, 0) == 0);
    CHECK(fd->present[0] == 0);
    CHECK(fd->img[0] == NULL);
    CHECK(fd->img_name[0][0] == 0);
    CHECK(fdc_eject_image(m, 0) == 0);      /* idempotent */
    CHECK(fdc_eject_image(m, 2) == -1);     /* invalid drive */
    fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, 1);
    fdc_write(m, 0xFF8606, 0x80); fdc_write(m, 0xFF8604, 0x80);
    machine_run(m, 1000);
    CHECK(fd->status & 0x04);

    machine_destroy(m);
    remove(path);
    if (failures == 0) printf("test_fdc: ALL PASS\n");
    return failures ? 1 : 0;
}
