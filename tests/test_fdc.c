/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_fdc.c — WD1772 + DMA read sector from .ST and .MSA images */
#include "machine.h"
#include "state.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

/* TOS-style sector read: select side/drive via PSG port A, program the
 * DMA address (mid byte), track/sector registers, issue READ SECTOR. */
static void fdc_read_sector(Machine *m, int porta, int track, int sector, int dma_mid) {
    fdc_set_porta(m, porta);
    fdc_write(m, 0xFF8609, 0x00);
    fdc_write(m, 0xFF860B, dma_mid);
    fdc_write(m, 0xFF860D, 0x00);
    fdc_write(m, 0xFF8606, 0x82); fdc_write(m, 0xFF8604, track);
    fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, sector);
    fdc_write(m, 0xFF8606, 0x80); fdc_write(m, 0xFF8604, 0x80);
    /* precise timing: rotational latency up to one revolution (~1.6M
       cycles) + 512 bytes at 32 us/byte (~257 cycles each) + slack */
    machine_run(m, 3000000);
}


/* ---- precise FDC timing (DEVLOG §20) ---- */
/* issue a command and run until the FDC IRQ fires; returns cycles used */
static uint64_t cmd_wait_irq(Machine *m, uint8_t cmd, uint64_t guard) {
    uint64_t t0;
    m->fdc.irq = 0;
    fdc_write(m, 0xFF8606, 0x80);
    fdc_write(m, 0xFF8604, cmd);
    t0 = m->cycles;
    while (!m->fdc.irq && m->cycles - t0 < guard)
        machine_run(m, 256);
    return m->cycles - t0;
}

static void test_precise_timing(void) {
    const char *path = "/tmp/test_fdc_timing.st";
    FILE *f = fopen(path, "wb");
    uint8_t sector[512];
    uint8_t zero[512] = { 0 };
    Machine *m;
    uint64_t t1, t9, t_seek, t_v, t_e, t_empty, rev = 1604210; /* 200 ms PAL */
    int found, i, idx;

    memset(sector, 0x5A, sizeof sector);
    for (long i2 = 0; i2 < 80 * 9; i2++)
        fwrite(i2 < 9 ? sector : zero, 1, 512, f);
    fclose(f);

    m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    bus_write16(m, 0x1000, 0x60FE); /* bra.s * */
    machine_reset(m);
    CHECK(fdc_open_image(m, 0, path) == 0);
    fdc_set_porta(m, 0x01); /* drive A side 0 */
    fdc_write(m, 0xFF8609, 0x00);
    fdc_write(m, 0xFF860B, 0x40);
    fdc_write(m, 0xFF860D, 0x00);
    fdc_write(m, 0xFF8606, 0x82); fdc_write(m, 0xFF8604, 0); /* track 0 */

    /* 1. 32 us/byte transfer floor: sector 1 near the index pulse.
       512 bytes x 257 cycles = 131584 (old model: 4096). */
    fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, 1);
    t1 = cmd_wait_irq(m, 0x80, 3000000);
    CHECK(t1 >= 512 * 257);
    CHECK(t1 < rev / 2); /* sector 1 is at the index: no long wait */

    /* 2. rotational latency: sector 9 (target 8/9 rev) takes much longer */
    fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, 9);
    t9 = cmd_wait_irq(m, 0x80, 4000000);
    CHECK(t9 > t1 + rev / 2);
    CHECK(t9 < 2 * rev);

    /* 3. E flag (bit 4) adds the 15 ms pre-execution delay */
    fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, 1);
    t_e = cmd_wait_irq(m, 0x90, 4000000);
    CHECK(t_e >= 512 * 257 + 120000); /* transfer + 15 ms */

    /* 4. type-I seek timing with media: 10 tracks at rate 3 (3 ms) */
    fdc_write(m, 0xFF8606, 0x86); fdc_write(m, 0xFF8604, 10); /* data = 10 */
    m->fdc.irq = 0;
    fdc_write(m, 0xFF8606, 0x80);
    fdc_write(m, 0xFF8604, 0x13); /* seek, rate bits 3 = 3 ms/track */
    CHECK(m->fdc.track == 10);      /* track register updates immediately */
    CHECK(m->fdc.irq == 0);         /* but the IRQ waits for the head */
    {
        uint64_t t0 = m->cycles;
        while (!m->fdc.irq && m->cycles - t0 < 1000000)
            machine_run(m, 256);
        t_seek = m->cycles - t0;
    }
    CHECK(t_seek >= 200000 && t_seek <= 300000); /* 10 x 3 ms = 30 ms */

    /* 5. verify flag (bit 2) adds the 15 ms head settle */
    fdc_write(m, 0xFF8606, 0x86); fdc_write(m, 0xFF8604, 11); /* data = 11 */
    m->fdc.irq = 0;
    fdc_write(m, 0xFF8606, 0x80);
    fdc_write(m, 0xFF8604, 0x17); /* seek + verify, rate 3 */
    {
        uint64_t t0 = m->cycles;
        while (!m->fdc.irq && m->cycles - t0 < 1000000)
            machine_run(m, 256);
        t_v = m->cycles - t0;
    }
    CHECK(t_v >= 120000 && t_v <= 170000); /* 1 x 3 ms + 15 ms = 18 ms */

    /* 6. no media: legacy instant completion (protects boot goldens) */
    CHECK(fdc_eject_image(m, 0) == 0);
    fdc_write(m, 0xFF8606, 0x86); fdc_write(m, 0xFF8604, 5);
    t_empty = cmd_wait_irq(m, 0x13, 100000);
    CHECK(t_empty < 10000);

    /* 7. index pulse: one DBG_EV_FDC_INDEX per 200 ms revolution */
    m->dbg_log_enabled = 1;
    machine_run(m, rev + rev / 2);
    found = 0;
    for (i = 0; i < m->dbg_log_count; i++) {
        idx = (m->dbg_log_head - m->dbg_log_count + i + DBG_LOG_N) % DBG_LOG_N;
        if (m->dbg_log_type[idx] == DBG_EV_FDC_INDEX) found++;
    }
    CHECK(found >= 1 && found <= 3);

    machine_destroy(m);
    remove(path);
}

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
    bus_write16(m, 0x1000, 0x60FE); /* bra.s * — spin while the FDC works */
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
    machine_run(m, 3000000); /* rotational latency + 512 bytes at 32 us/byte */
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

    /* ---- MSA image (M4): magic-detected, RLE-decoded, read-only ---- */
    {
        const char *mpath = "/tmp/test_fdc.msa";
        uint8_t hdr[10] = { 0x0E, 0x0F, 0x00, 0x09, 0x00, 0x01,
                            0x00, 0x00, 0x00, 0x01 };
        uint8_t sec[512], lenb[2];
        FILE *mf = fopen(mpath, "wb");
        /* header: magic, spt=9, sides-1=1 (2 sides), tracks 0..1 */
        fwrite(hdr, 1, 10, mf);
        /* t0s0: raw track, sector 1 = 0x5A, rest 0 */
        lenb[0] = 0x12; lenb[1] = 0x00;              /* 4608 = 9*512 raw */
        fwrite(lenb, 1, 2, mf);
        memset(sec, 0x5A, 512); fwrite(sec, 1, 512, mf);
        memset(sec, 0, 512);
        for (int i = 0; i < 8; i++) fwrite(sec, 1, 512, mf);
        /* t0s1: RLE: 16 literals 0x10..0x1F, run 496 x 0xA5, run 4096 x 0 */
        {
            uint8_t t[24];
            int p = 0;
            for (int i = 0; i < 16; i++) t[p++] = 0x10 + i;
            t[p++] = 0xE5; t[p++] = 0xA5; t[p++] = 0x01; t[p++] = 0xF0;
            t[p++] = 0xE5; t[p++] = 0x00; t[p++] = 0x10; t[p++] = 0x00;
            lenb[0] = 0x00; lenb[1] = 0x18;          /* 24 bytes */
            fwrite(lenb, 1, 2, mf);
            fwrite(t, 1, 24, mf);
        }
        /* t1s0: RLE with literal $E5: run 1 x $E5, run 511 x 0x5A, run 4096 x 0 */
        {
            uint8_t t[12] = { 0xE5, 0xE5, 0x00, 0x01, 0xE5, 0x5A, 0x01, 0xFF,
                              0xE5, 0x00, 0x10, 0x00 };
            lenb[0] = 0x00; lenb[1] = 0x0C;          /* 12 bytes */
            fwrite(lenb, 1, 2, mf);
            fwrite(t, 1, 12, mf);
        }
        /* t1s1: raw track, sector 1 = 0xC3, rest 0 */
        lenb[0] = 0x12; lenb[1] = 0x00;
        fwrite(lenb, 1, 2, mf);
        memset(sec, 0xC3, 512); fwrite(sec, 1, 512, mf);
        memset(sec, 0, 512);
        for (int i = 0; i < 8; i++) fwrite(sec, 1, 512, mf);
        fclose(mf);

        CHECK(fdc_open_image(m, 0, mpath) == 0);
        CHECK(fd->present[0] == 1);
        CHECK(fd->img_readonly[0] == 1);
        CHECK(!strcmp(fd->img_name[0], mpath));
        CHECK(fd->geom_spt[0] == 9 && fd->geom_heads[0] == 2 && fd->geom_tracks[0] == 2);

        /* t0s0s1: raw track reads back 0x5A (porta 0x01 = drive A side 0) */
        fdc_read_sector(m, 0x01, 0, 1, 0x40);
        CHECK(bus_read8(m, 0x4000) == 0x5A);
        CHECK(bus_read8(m, 0x4000 + 511) == 0x5A);

        /* t0s1s1: RLE track — literals then run (porta 0x00 = side 1) */
        fdc_read_sector(m, 0x00, 0, 1, 0x42);
        CHECK(bus_read8(m, 0x4200) == 0x10);
        CHECK(bus_read8(m, 0x4200 + 15) == 0x1F);
        CHECK(bus_read8(m, 0x4200 + 16) == 0xA5);
        CHECK(bus_read8(m, 0x4200 + 511) == 0xA5);

        /* t1s0s1: literal $E5 via run, then 0x5A run */
        fdc_read_sector(m, 0x01, 1, 1, 0x44);
        CHECK(bus_read8(m, 0x4400) == 0xE5);
        CHECK(bus_read8(m, 0x4400 + 1) == 0x5A);
        CHECK(bus_read8(m, 0x4400 + 511) == 0x5A);

        /* t1s1s1: second raw track at the correct absolute offset */
        fdc_read_sector(m, 0x00, 1, 1, 0x46);
        CHECK(bus_read8(m, 0x4600) == 0xC3);
        /* t1s1s9: last sector of the image is zero-filled raw data */
        fdc_read_sector(m, 0x00, 1, 9, 0x46);
        CHECK(bus_read8(m, 0x4600) == 0x00);

        /* write attempt on the read-only MSA image: write-protect error */
        fdc_set_porta(m, 0x01);
        fdc_write(m, 0xFF8609, 0x00); fdc_write(m, 0xFF860B, 0x48); fdc_write(m, 0xFF860D, 0x00);
        fdc_write(m, 0xFF8606, 0x82); fdc_write(m, 0xFF8604, 0);
        fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, 1);
        fdc_write(m, 0xFF8606, 0x80); fdc_write(m, 0xFF8604, 0xA0);
        machine_run(m, 1000);
        CHECK(fd->status & 0x40);
        /* data untouched */
        fdc_read_sector(m, 0x01, 0, 1, 0x40);
        CHECK(bus_read8(m, 0x4000) == 0x5A);

        /* state round-trip: read-only flag recomputed on load */
        CHECK(machine_save_state(m, "/tmp/test_fdc_msa.stst") == 0);
        {
            Machine *m2 = machine_create(1, 512 * 1024);
            CHECK(machine_load_state(m2, "/tmp/test_fdc_msa.stst") == 0);
            CHECK(m2->fdc.present[0] == 1);
            CHECK(m2->fdc.img_readonly[0] == 1);
            CHECK(!strcmp(m2->fdc.img_name[0], mpath));
            fdc_read_sector(m2, 0x01, 0, 1, 0x40);
            CHECK(bus_read8(m2, 0x4000) == 0x5A);
            machine_destroy(m2);
        }
        remove("/tmp/test_fdc_msa.stst");

        /* corrupt MSA files are rejected */
        {
            FILE *bf = fopen("/tmp/test_fdc_bad.msa", "wb");
            uint8_t short_hdr[4] = { 0x0E, 0x0F, 0x00, 0x09 };
            fwrite(short_hdr, 1, 4, bf);
            fclose(bf);
            CHECK(fdc_open_image(m, 0, "/tmp/test_fdc_bad.msa") == -1);
            bf = fopen("/tmp/test_fdc_bad.msa", "wb");
            hdr[2] = 0x00; hdr[3] = 0x00;             /* spt = 0: invalid */
            fwrite(hdr, 1, 10, bf);
            fclose(bf);
            CHECK(fdc_open_image(m, 0, "/tmp/test_fdc_bad.msa") == -1);
            remove("/tmp/test_fdc_bad.msa");
        }
        remove(mpath);
    }

    test_precise_timing();

    machine_destroy(m);
    remove(path);
    if (failures == 0) printf("test_fdc: ALL PASS\n");
    return failures ? 1 : 0;
}
