/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_fdc.c — WD1772 + DMA read sector from .ST, .MSA and .STX images */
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

/* ---- STX (Pasti) image support (DEVLOG §21) ---- */
static void put16le(FILE *f, uint16_t v) {
    uint8_t b[2] = { (uint8_t)(v & 0xFF), (uint8_t)(v >> 8) };
    fwrite(b, 1, 2, f);
}
static void put32le(FILE *f, uint32_t v) {
    uint8_t b[4] = { (uint8_t)(v & 0xFF), (uint8_t)((v >> 8) & 0xFF),
                     (uint8_t)((v >> 16) & 0xFF), (uint8_t)(v >> 24) };
    fwrite(b, 1, 4, f);
}
static void stx_file_header(FILE *f, int track_count) {
    fwrite("RSY\0", 1, 4, f);
    put16le(f, 3);          /* version */
    put16le(f, 1);          /* tool: Pasti */
    put16le(f, 0);          /* reserved */
    fputc(track_count, f);
    fputc(2, f);            /* revision */
    put32le(f, 0);          /* reserved */
}
/* simple track: flags=0, sector data follows the header directly */
static void stx_simple_track(FILE *f, int cyl, int side, int spt, uint8_t first) {
    uint8_t sec[512];
    put32le(f, 16 + (uint32_t)spt * 512);  /* record size */
    put32le(f, 0);                          /* fuzzy mask */
    put16le(f, (uint16_t)spt);             /* sector count */
    put16le(f, 0);                          /* flags: simple */
    put16le(f, 0);                          /* track length */
    fputc(cyl | (side << 7), f);
    fputc(0, f);                            /* type */
    memset(sec, first, 512); fwrite(sec, 1, 512, f);
    memset(sec, 0, 512);
    for (int i = 1; i < spt; i++) fwrite(sec, 1, 512, f);
}
/* complex track: flags bit 0, sector descriptors + data area.
 * reverse != 0 stores the data area in reverse sector order (offsets
 * must still land each sector correctly). */
static void stx_complex_track(FILE *f, int cyl, int side, int spt, uint8_t first,
                              int reverse, uint16_t extra_flags,
                              uint8_t sflags, int scode) {
    uint8_t sec[512];
    put32le(f, 16 + (uint32_t)spt * 16 + (uint32_t)spt * 512);
    put32le(f, 0);
    put16le(f, (uint16_t)spt);
    put16le(f, (uint16_t)(1 | extra_flags));
    put16le(f, 0);
    fputc(cyl | (side << 7), f);
    fputc(0, f);
    for (int i = 0; i < spt; i++) {
        int snum = i + 1;
        uint32_t off = reverse ? (uint32_t)(spt - snum) * 512
                               : (uint32_t)i * 512;
        put32le(f, off);       /* data offset (relative to data area) */
        put16le(f, 0);         /* bit position */
        put16le(f, 0);         /* read time */
        fputc(cyl, f); fputc(side, f); fputc(snum, f); fputc(scode, f);
        put16le(f, 0);         /* CRC */
        fputc(sflags, f); fputc(0, f);
    }
    for (int i = 0; i < spt; i++) {
        int snum = reverse ? spt - i : i + 1;
        memset(sec, snum == 1 ? first : 0, 512);
        fwrite(sec, 1, 512, f);
    }
}

static void test_stx(void) {
    const char *path = "/tmp/test_fdc.stx";
    const char *bad = "/tmp/test_fdc_bad.stx";
    Machine *m;
    FILE *f;

    /* valid image: 2 cylinders x 2 sides x 9 sectors; t0 simple tracks,
     * t1 complex tracks (side 0 with reversed data area, side 1 with
     * track-flags bit 5 set, which must be ignored) */
    f = fopen(path, "wb");
    stx_file_header(f, 4);
    stx_simple_track(f, 0, 0, 9, 0x5A);
    stx_simple_track(f, 0, 1, 9, 0xA5);
    stx_complex_track(f, 1, 0, 9, 0xC3, 1, 0, 0, 2);
    stx_complex_track(f, 1, 1, 9, 0x7E, 0, 0x20, 0, 2);
    fclose(f);

    m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    bus_write16(m, 0x1000, 0x60FE); /* bra.s * */
    machine_reset(m);

    CHECK(fdc_open_image(m, 0, path) == 0);
    CHECK(m->fdc.present[0] == 1);
    CHECK(m->fdc.img_readonly[0] == 1);
    CHECK(!strcmp(m->fdc.img_name[0], path));
    CHECK(m->fdc.geom_spt[0] == 9 && m->fdc.geom_heads[0] == 2 &&
          m->fdc.geom_tracks[0] == 2);

    /* simple tracks (porta 0x01 = drive A side 0, 0x00 = side 1) */
    fdc_read_sector(m, 0x01, 0, 1, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x5A);
    CHECK(bus_read8(m, 0x4000 + 511) == 0x5A);
    fdc_read_sector(m, 0x00, 0, 1, 0x42);
    CHECK(bus_read8(m, 0x4200) == 0xA5);

    /* complex tracks: descriptor offsets (reversed data area) and the
     * ignored track-flags bit 5 */
    fdc_read_sector(m, 0x01, 1, 1, 0x44);
    CHECK(bus_read8(m, 0x4400) == 0xC3);
    CHECK(bus_read8(m, 0x4400 + 511) == 0xC3);
    fdc_read_sector(m, 0x00, 1, 1, 0x46);
    CHECK(bus_read8(m, 0x4600) == 0x7E);

    /* zero-filled sectors */
    fdc_read_sector(m, 0x01, 1, 9, 0x44);
    CHECK(bus_read8(m, 0x4400) == 0x00);
    fdc_read_sector(m, 0x01, 0, 9, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x00);

    /* write attempt on the read-only STX image: write-protect error */
    fdc_set_porta(m, 0x01);
    fdc_write(m, 0xFF8609, 0x00); fdc_write(m, 0xFF860B, 0x48); fdc_write(m, 0xFF860D, 0x00);
    fdc_write(m, 0xFF8606, 0x82); fdc_write(m, 0xFF8604, 0);
    fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, 1);
    fdc_write(m, 0xFF8606, 0x80); fdc_write(m, 0xFF8604, 0xA0);
    machine_run(m, 1000);
    CHECK(m->fdc.status & 0x40);
    fdc_read_sector(m, 0x01, 0, 1, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x5A);

    /* state round-trip: image re-opened (and re-decoded) on load */
    CHECK(machine_save_state(m, "/tmp/test_fdc_stx.stst") == 0);
    {
        Machine *m2 = machine_create(1, 512 * 1024);
        CHECK(machine_load_state(m2, "/tmp/test_fdc_stx.stst") == 0);
        CHECK(m2->fdc.present[0] == 1);
        CHECK(m2->fdc.img_readonly[0] == 1);
        CHECK(!strcmp(m2->fdc.img_name[0], path));
        fdc_read_sector(m2, 0x01, 0, 1, 0x40);
        CHECK(bus_read8(m2, 0x4000) == 0x5A);
        fdc_read_sector(m2, 0x01, 1, 1, 0x44);
        CHECK(bus_read8(m2, 0x4400) == 0xC3);
        machine_destroy(m2);
    }
    remove("/tmp/test_fdc_stx.stst");

    /* unsupported / corrupt files are rejected */
    f = fopen(bad, "wb");                       /* truncated header */
    fwrite("RSY\0", 1, 4, f); put16le(f, 3);
    fclose(f);
    CHECK(fdc_open_image(m, 0, bad) == -1);

    f = fopen(bad, "wb");                       /* raw image flag but no image header */
    stx_file_header(f, 1);
    put32le(f, 16); put32le(f, 0); put16le(f, 0); put16le(f, 0x40);
    put16le(f, 0); fputc(0, f); fputc(0, f);
    fclose(f);
    CHECK(fdc_open_image(m, 0, bad) == -1);

    f = fopen(bad, "wb");                       /* fuzzy mask */
    stx_file_header(f, 1);
    put32le(f, 16); put32le(f, 4); put16le(f, 0); put16le(f, 0);
    put16le(f, 0); fputc(0, f); fputc(0, f);
    fclose(f);
    CHECK(fdc_open_image(m, 0, bad) == -1);

    f = fopen(bad, "wb");                       /* fuzzy sector, mask too short */
    stx_file_header(f, 1);
    stx_complex_track(f, 0, 0, 1, 0x5A, 0, 0, 0x80, 2);
    fclose(f);
    CHECK(fdc_open_image(m, 0, bad) == -1);

    f = fopen(bad, "wb");                       /* timing flag but no timing data */
    stx_file_header(f, 1);
    stx_complex_track(f, 0, 0, 1, 0x5A, 0, 0, 0x01, 2);
    fclose(f);
    CHECK(fdc_open_image(m, 0, bad) == -1);

    f = fopen(bad, "wb");                       /* data shorter than the size code */
    stx_file_header(f, 1);
    stx_complex_track(f, 0, 0, 1, 0x5A, 0, 0, 0, 3);
    fclose(f);
    CHECK(fdc_open_image(m, 0, bad) == -1);

    f = fopen(bad, "wb");                       /* bad record size */
    stx_file_header(f, 1);
    put32le(f, 8); put32le(f, 0); put16le(f, 0); put16le(f, 0);
    put16le(f, 0); fputc(0, f); fputc(0, f);
    fclose(f);
    CHECK(fdc_open_image(m, 0, bad) == -1);

    f = fopen(bad, "wb");                       /* no decodable sectors */
    stx_file_header(f, 1);
    stx_simple_track(f, 0, 0, 0, 0);
    fclose(f);
    CHECK(fdc_open_image(m, 0, bad) == -1);

    remove(bad);
    remove(path);
    machine_destroy(m);
}

/* ---- STX copy-protection phase 1: status bits + fuzzy bytes ---- */
struct prot_sector { uint8_t num, scode, flags, fill; };

/* complex track with per-sector descriptor flags and an optional fuzzy
 * mask record between the descriptors and the data area.  RNF sectors
 * get garbage size/offset fields (they carry no data). */
static void stx_prot_track(FILE *f, int cyl, int side, int n,
                           const struct prot_sector *sec,
                           const uint8_t *mask, uint32_t mask_len) {
    uint32_t data_len = 0, rec_size, off = 0;
    int i;
    for (i = 0; i < n; i++)
        if (!(sec[i].flags & STX_SECTOR_RNF)) data_len += 512;
    rec_size = 16 + (uint32_t)n * 16 + mask_len + data_len;
    put32le(f, rec_size);
    put32le(f, mask_len);
    put16le(f, (uint16_t)n);
    put16le(f, 1);              /* flags: sector descriptors */
    put16le(f, 0);
    fputc(cyl | (side << 7), f);
    fputc(0, f);
    for (i = 0; i < n; i++) {
        put32le(f, (sec[i].flags & STX_SECTOR_RNF) ? 0xDEADBEEFu : off);
        put16le(f, 0); put16le(f, 0);
        fputc(cyl, f); fputc(side, f);
        fputc(sec[i].num, f); fputc(sec[i].scode, f);
        put16le(f, 0);
        fputc(sec[i].flags, f); fputc(0, f);
        if (!(sec[i].flags & STX_SECTOR_RNF)) off += 512;
    }
    if (mask_len) fwrite(mask, 1, mask_len, f);
    for (i = 0; i < n; i++) {
        uint8_t buf[512];
        if (sec[i].flags & STX_SECTOR_RNF) continue;
        memset(buf, sec[i].fill, 512);
        fwrite(buf, 1, 512, f);
    }
}

static void test_stx_protection(void) {
    const char *path = "/tmp/test_fdc_prot.stx";
    Machine *m;
    FILE *f;
    int i, diff;
    struct prot_sector sec[9] = {
        { 1, 2, 0,                    0x5A },  /* plain */
        { 2, 0xB7, STX_SECTOR_RNF,    0x00 },  /* RNF, garbage size code */
        { 3, 2, STX_SECTOR_CRC,       0xC3 },  /* CRC error */
        { 4, 2, STX_SECTOR_DELETED,   0x7E },  /* deleted data mark */
        { 5, 2, STX_SECTOR_FUZZY,     0xAB },  /* fuzzy, mask 0x0F */
        { 6, 2, STX_SECTOR_FUZZY,     0xCD },  /* fuzzy, mask 0xF0 */
        { 7, 2, 0,                    0x00 },
        { 8, 2, 0,                    0x00 },
        { 9, 2, 0,                    0x00 },
    };
    uint8_t mask[1024];

    memset(mask, 0x0F, 512);    /* sector 5: low nibble stable */
    memset(mask + 512, 0xF0, 512); /* sector 6: high nibble stable */

    f = fopen(path, "wb");
    stx_file_header(f, 1);
    stx_prot_track(f, 0, 0, 9, sec, mask, sizeof mask);
    fclose(f);

    m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    bus_write16(m, 0x1000, 0x60FE); /* bra.s * */
    machine_reset(m);

    CHECK(fdc_open_image(m, 0, path) == 0);
    CHECK(m->fdc.geom_spt[0] == 9 && m->fdc.geom_heads[0] == 1 &&
          m->fdc.geom_tracks[0] == 1);
    CHECK(m->fdc.stx_meta[0] != NULL);

    /* plain sector: data lands, no error bits */
    fdc_read_sector(m, 0x01, 0, 1, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x5A);
    CHECK((m->fdc.status & 0x38) == 0);

    /* RNF sector: status bit 4, IRQ, and NO data written to the buffer */
    for (i = 0; i < 512; i++) bus_write8(m, 0x5000 + i, 0xEE);
    fdc_read_sector(m, 0x01, 0, 2, 0x50);
    CHECK((m->fdc.status & STX_SECTOR_RNF) != 0);
    CHECK(m->fdc.irq == 1);
    for (i = 0; i < 512; i++)
        if (bus_read8(m, 0x5000 + i) != 0xEE) { CHECK(0); break; }

    /* CRC error sector: data lands AND status bit 3 at completion */
    fdc_read_sector(m, 0x01, 0, 3, 0x42);
    CHECK(bus_read8(m, 0x4200) == 0xC3);
    CHECK((m->fdc.status & STX_SECTOR_CRC) != 0);

    /* deleted data mark: status bit 5 */
    fdc_read_sector(m, 0x01, 0, 4, 0x44);
    CHECK(bus_read8(m, 0x4400) == 0x7E);
    CHECK((m->fdc.status & STX_SECTOR_DELETED) != 0);

    /* a new command clears the previous error bits */
    fdc_read_sector(m, 0x01, 0, 1, 0x40);
    CHECK((m->fdc.status & 0x38) == 0);
    CHECK(bus_read8(m, 0x4000) == 0x5A);

    /* fuzzy sector 5 (mask 0x0F): low nibble stable, high nibble varies */
    fdc_read_sector(m, 0x01, 0, 5, 0x50);
    fdc_read_sector(m, 0x01, 0, 5, 0x52);
    diff = 0;
    for (i = 0; i < 512; i++) {
        uint8_t a = bus_read8(m, 0x5000 + i), b = bus_read8(m, 0x5200 + i);
        if ((a & 0x0F) != 0x0B || (b & 0x0F) != 0x0B) { CHECK(0); break; }
        if ((a & 0xF0) != (b & 0xF0)) diff = 1;
    }
    CHECK(diff);

    /* fuzzy sector 6 (mask 0xF0): high nibble stable, low nibble varies —
       also proves the mask pointer advanced past sector 5's 512 bytes */
    fdc_read_sector(m, 0x01, 0, 6, 0x50);
    fdc_read_sector(m, 0x01, 0, 6, 0x52);
    diff = 0;
    for (i = 0; i < 512; i++) {
        uint8_t a = bus_read8(m, 0x5000 + i), b = bus_read8(m, 0x5200 + i);
        if ((a & 0xF0) != 0xC0 || (b & 0xF0) != 0xC0) { CHECK(0); break; }
        if ((a & 0x0F) != (b & 0x0F)) diff = 1;
    }
    CHECK(diff);

    /* state round-trip: metadata is rebuilt from img_name on load */
    CHECK(machine_save_state(m, "/tmp/test_fdc_prot.stst") == 0);
    {
        Machine *m2 = machine_create(1, 512 * 1024);
        CHECK(machine_load_state(m2, "/tmp/test_fdc_prot.stst") == 0);
        CHECK(m2->fdc.stx_meta[0] != NULL);
        fdc_read_sector(m2, 0x01, 0, 2, 0x50);
        CHECK((m2->fdc.status & STX_SECTOR_RNF) != 0);
        fdc_read_sector(m2, 0x01, 0, 3, 0x42);
        CHECK((m2->fdc.status & STX_SECTOR_CRC) != 0);
        CHECK(bus_read8(m2, 0x4200) == 0xC3);
        fdc_read_sector(m2, 0x01, 0, 5, 0x50);
        fdc_read_sector(m2, 0x01, 0, 5, 0x52);
        diff = 0;
        for (i = 0; i < 512; i++) {
            uint8_t a = bus_read8(m2, 0x5000 + i), b = bus_read8(m2, 0x5200 + i);
            if ((a & 0x0F) != 0x0B || (b & 0x0F) != 0x0B) { CHECK(0); break; }
            if ((a & 0xF0) != (b & 0xF0)) diff = 1;
        }
        CHECK(diff);
        machine_destroy(m2);
    }
    remove("/tmp/test_fdc_prot.stst");

    /* eject frees the metadata */
    CHECK(fdc_eject_image(m, 0) == 0);
    CHECK(m->fdc.stx_meta[0] == NULL);

    /* a fuzzy mask record extending beyond the track record is corrupt */
    {
        const char *bad2 = "/tmp/test_fdc_prot_bad.stx";
        uint8_t buf[512];
        f = fopen(bad2, "wb");
        stx_file_header(f, 1);
        put32le(f, 16 + 16 + 512);   /* record: header + 1 descriptor + data */
        put32le(f, 0xFFFF);          /* fuzzy count far beyond the record */
        put16le(f, 1);               /* one sector */
        put16le(f, 1);               /* complex track */
        put16le(f, 0);
        fputc(0, f); fputc(0, f);    /* cyl 0 side 0 */
        put32le(f, 16 + 16);         /* data offset */
        put16le(f, 0); put16le(f, 0);
        fputc(0, f); fputc(0, f); fputc(1, f); fputc(2, f);
        put16le(f, 0);
        fputc(STX_SECTOR_FUZZY, f); fputc(0, f);
        memset(buf, 0x55, 512);
        fwrite(buf, 1, 512, f);
        fclose(f);
        CHECK(fdc_open_image(m, 0, bad2) == -1);
        remove(bad2);
    }

    /* a simple track ignores the fuzzy field (Hatari behavior) */
    {
        const char *simp = "/tmp/test_fdc_prot_simple.stx";
        uint8_t buf[512];
        f = fopen(simp, "wb");
        stx_file_header(f, 1);
        put32le(f, 16 + 512);        /* record: header + one sector */
        put32le(f, 999);             /* fuzzy field: must be ignored */
        put16le(f, 1);               /* one sector */
        put16le(f, 0);               /* simple track */
        put16le(f, 0);
        fputc(0, f); fputc(0, f);
        memset(buf, 0x77, 512);
        fwrite(buf, 1, 512, f);
        fclose(f);
        CHECK(fdc_open_image(m, 0, simp) == 0);
        CHECK(m->fdc.stx_meta[0] == NULL);
        fdc_read_sector(m, 0x01, 0, 1, 0x40);
        CHECK(bus_read8(m, 0x4000) == 0x77);
        CHECK((m->fdc.status & 0x38) == 0);
        CHECK(fdc_eject_image(m, 0) == 0);
        remove(simp);
    }

    remove(path);
    machine_destroy(m);
}

/* ---- STX phase 2: raw track images + READ TRACK/READ ADDRESS (DEVLOG §24) ---- */
struct raw_sector {
    uint8_t id_track, id_head, id_sector, id_size;
    uint16_t id_crc;
    uint8_t flags, fill;
};

/* complex track with an optional raw MFM image between the descriptors
 * and the sector data area (offsets relative to the end of the image,
 * Hatari pSectorsImageData).  flags: bit0 descriptors, 0x40 image,
 * 0x80 image preceded by a sync-position word. */
static void stx_raw_track(FILE *f, int cyl, int side, int n,
                          const struct raw_sector *sec,
                          uint16_t mfm_size, uint16_t flags,
                          const uint8_t *image, uint16_t image_len,
                          uint16_t sync_pos) {
    uint32_t data_len = 0, rec_size, off;
    uint16_t hdr = (flags & 0x80) ? 4 : 2;
    int i;
    for (i = 0; i < n; i++)
        if (!(sec[i].flags & STX_SECTOR_RNF)) data_len += 512;
    rec_size = 16 + (uint32_t)n * 16 + ((flags & 0x40) ? hdr + image_len : 0) + data_len;
    /* DataOffsets are relative to track_data (before the image header) */
    off = (flags & 0x40) ? (uint32_t)(hdr + image_len) : 0;
    put32le(f, rec_size);
    put32le(f, 0);              /* fuzzy mask */
    put16le(f, (uint16_t)n);
    put16le(f, flags);
    put16le(f, mfm_size);
    fputc(cyl | (side << 7), f);
    fputc(0, f);
    for (i = 0; i < n; i++) {
        put32le(f, (sec[i].flags & STX_SECTOR_RNF) ? 0xDEADBEEFu : off);
        put16le(f, 100);        /* bit position */
        put16le(f, 0);          /* read time */
        fputc(sec[i].id_track, f); fputc(sec[i].id_head, f);
        fputc(sec[i].id_sector, f); fputc(sec[i].id_size, f);
        fputc((uint8_t)(sec[i].id_crc >> 8), f);
        fputc((uint8_t)(sec[i].id_crc & 0xFF), f);
        fputc(sec[i].flags, f); fputc(0, f);
        if (!(sec[i].flags & STX_SECTOR_RNF)) off += 512;
    }
    if (flags & 0x40) {
        if (flags & 0x80) put16le(f, sync_pos);
        put16le(f, image_len);
        if (image_len) fwrite(image, 1, image_len, f);
    }
    for (i = 0; i < n; i++) {
        uint8_t buf[512];
        if (sec[i].flags & STX_SECTOR_RNF) continue;
        memset(buf, sec[i].fill, 512);
        fwrite(buf, 1, 512, f);
    }
}

/* issue a type-III command with a DMA destination; returns cycles used */
static uint64_t fdc_type3(Machine *m, int porta, int track, uint8_t cmd,
                          int dma_mid, uint64_t guard) {
    uint64_t t0;
    fdc_set_porta(m, porta);
    fdc_write(m, 0xFF8609, 0x00);
    fdc_write(m, 0xFF860B, dma_mid);
    fdc_write(m, 0xFF860D, 0x00);
    fdc_write(m, 0xFF8606, 0x82); fdc_write(m, 0xFF8604, track);
    fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, 1);
    m->fdc.irq = 0;
    fdc_write(m, 0xFF8606, 0x80);
    fdc_write(m, 0xFF8604, cmd);
    t0 = m->cycles;
    while (!m->fdc.irq && m->cycles - t0 < guard)
        machine_run(m, 256);
    return m->cycles - t0;
}

static uint16_t test_crc16(uint16_t crc, uint8_t b) {
    int i;
    crc ^= (uint16_t)b << 8;
    for (i = 0; i < 8; i++)
        crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)
                             : (uint16_t)(crc << 1);
    return crc;
}

static void test_stx_rawtrack(void) {
    const char *path = "/tmp/test_fdc_raw.stx";
    const char *simp = "/tmp/test_fdc_raw_simple.stx";
    const char *bad = "/tmp/test_fdc_raw_bad.stx";
    Machine *m;
    FILE *f;
    int i;
    uint8_t img64[64], img32[32], img16[16];
    struct raw_sector s00[2] = {
        /* mastered ID track/head deliberately disagree with the record */
        { 5, 1, 1, 2, 0xBEEF, 0, 0x5A },
        { 0, 0, 2, 2, 0x1234, STX_SECTOR_CRC, 0xC3 },
    };
    struct raw_sector s01[2] = {
        { 0, 1, 1, 2, 0x7777, 0, 0x77 },
        { 0, 1, 2, 2, 0x8888, STX_SECTOR_RNF | STX_SECTOR_CRC, 0x00 },
    };
    struct raw_sector s10[1] = {
        { 1, 0, 1, 2, 0xCAFE, 0, 0x99 },
    };

    for (i = 0; i < 64; i++) img64[i] = (uint8_t)i;
    for (i = 0; i < 32; i++) img32[i] = (uint8_t)(0xA0 + i);
    for (i = 0; i < 16; i++) img16[i] = (uint8_t)(0xB0 + i);

    /* CRC algorithm ground truth: CRC-16/CCITT-FALSE check vector */
    {
        uint16_t crc = 0xFFFF;
        const char *v = "123456789";
        for (i = 0; i < 9; i++) crc = test_crc16(crc, (uint8_t)v[i]);
        CHECK(crc == 0x29B1);
    }

    f = fopen(path, "wb");
    stx_file_header(f, 4);
    stx_raw_track(f, 0, 0, 2, s00, 6268, 0x41, img64, 64, 0);   /* image */
    stx_raw_track(f, 0, 1, 2, s01, 6268, 0xC1, img32, 32, 7);   /* image+sync */
    stx_raw_track(f, 1, 0, 1, s10, 700, 0x01, NULL, 0, 0);      /* no image */
    stx_raw_track(f, 2, 0, 0, NULL, 0, 0x40, img16, 16, 0);     /* image only */
    fclose(f);

    m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    bus_write16(m, 0x1000, 0x60FE); /* bra.s * */
    machine_reset(m);

    CHECK(fdc_open_image(m, 0, path) == 0);
    CHECK(m->fdc.geom_spt[0] == 2 && m->fdc.geom_heads[0] == 2 &&
          m->fdc.geom_tracks[0] == 3);
    CHECK(m->fdc.stx_raw[0] != NULL && m->fdc.stx_raw_count[0] == 6);
    CHECK(m->fdc.stx_raw[0][0].raw_size == 64 && m->fdc.stx_raw[0][0].sync_pos == 0);
    CHECK(m->fdc.stx_raw[0][1].raw_size == 32 && m->fdc.stx_raw[0][1].sync_pos == 7);
    CHECK(m->fdc.stx_raw[0][2].raw_off == STX_RAW_NONE &&
          m->fdc.stx_raw[0][2].mfm_size == 700);
    CHECK(m->fdc.stx_raw[0][4].raw_size == 16);

    /* sector reads: data lives after the raw image */
    fdc_read_sector(m, 0x01, 0, 1, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x5A);
    CHECK((m->fdc.status & 0x38) == 0);
    fdc_read_sector(m, 0x01, 0, 2, 0x42);
    CHECK(bus_read8(m, 0x4200) == 0xC3);
    CHECK((m->fdc.status & STX_SECTOR_CRC) != 0);
    fdc_read_sector(m, 0x00, 0, 1, 0x44);   /* side 1 */
    CHECK(bus_read8(m, 0x4400) == 0x77);

    /* READ TRACK t0s0: streams the 64 raw image bytes exactly */
    for (i = 0; i < 128; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_type3(m, 0x01, 0, 0xE0, 0x60, 4000000);
    CHECK(m->fdc.irq == 1);
    for (i = 0; i < 64; i++)
        if (bus_read8(m, 0x6000 + i) != (uint8_t)i) { CHECK(0); break; }
    CHECK(bus_read8(m, 0x6000 + 64) == 0xEE); /* exactly 64 bytes */

    /* READ TRACK t0s1 (image + sync word): 32 bytes */
    for (i = 0; i < 64; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_type3(m, 0x00, 0, 0xE0, 0x60, 4000000);
    for (i = 0; i < 32; i++)
        if (bus_read8(m, 0x6000 + i) != (uint8_t)(0xA0 + i)) { CHECK(0); break; }
    CHECK(bus_read8(m, 0x6000 + 32) == 0xEE);

    /* READ TRACK t2s0 (image-only track): 16 bytes */
    for (i = 0; i < 32; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_type3(m, 0x01, 2, 0xE0, 0x60, 4000000);
    for (i = 0; i < 16; i++)
        if (bus_read8(m, 0x6000 + i) != (uint8_t)(0xB0 + i)) { CHECK(0); break; }
    CHECK(bus_read8(m, 0x6000 + 16) == 0xEE);

    /* READ TRACK t1s0 (no image): synthesized standard track, mfm 700 */
    for (i = 0; i < 720; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_type3(m, 0x01, 1, 0xE0, 0x60, 4000000);
    CHECK(m->fdc.irq == 1);
    for (i = 0; i < 60; i++)
        if (bus_read8(m, 0x6000 + i) != 0x4E) { CHECK(0); break; }   /* GAP1 */
    for (i = 60; i < 72; i++)
        if (bus_read8(m, 0x6000 + i) != 0x00) { CHECK(0); break; }   /* GAP2 */
    CHECK(bus_read8(m, 0x6000 + 72) == 0xA1 && bus_read8(m, 0x6000 + 75) == 0xFE);
    /* mastered ID field + stored ID CRC */
    CHECK(bus_read8(m, 0x6000 + 76) == 1 && bus_read8(m, 0x6000 + 77) == 0 &&
          bus_read8(m, 0x6000 + 78) == 1 && bus_read8(m, 0x6000 + 79) == 2);
    CHECK(bus_read8(m, 0x6000 + 80) == 0xCA && bus_read8(m, 0x6000 + 81) == 0xFE);
    CHECK(bus_read8(m, 0x6000 + 116) == 0xA1 && bus_read8(m, 0x6000 + 119) == 0xFB);
    for (i = 120; i < 632; i++)
        if (bus_read8(m, 0x6000 + i) != 0x99) { CHECK(0); break; }   /* data */
    /* data CRC over A1 A1 A1 FB + 512 x 0x99 */
    {
        uint16_t crc = 0xFFFF;
        int j;
        for (j = 0; j < 3; j++) crc = test_crc16(crc, 0xA1);
        crc = test_crc16(crc, 0xFB);
        for (j = 0; j < 512; j++) crc = test_crc16(crc, 0x99);
        CHECK(bus_read8(m, 0x6000 + 632) == (uint8_t)(crc >> 8));
        CHECK(bus_read8(m, 0x6000 + 633) == (uint8_t)(crc & 0xFF));
    }
    for (i = 634; i < 700; i++)
        if (bus_read8(m, 0x6000 + i) != 0x4E) { CHECK(0); break; }   /* GAP4+5 */
    CHECK(bus_read8(m, 0x6000 + 700) == 0xEE); /* exactly 700 bytes */

    /* READ ADDRESS t0s0: 6 mastered ID bytes of the next sector */
    for (i = 0; i < 16; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_type3(m, 0x01, 0, 0xC0, 0x60, 4000000);
    CHECK(m->fdc.irq == 1);
    CHECK(bus_read8(m, 0x6000 + 6) == 0xEE); /* exactly 6 bytes */
    if (m->fdc.dma_next_sector == 1) {
        CHECK(bus_read8(m, 0x6000) == 5 && bus_read8(m, 0x6001) == 1 &&
              bus_read8(m, 0x6002) == 1 && bus_read8(m, 0x6003) == 2);
        CHECK(bus_read8(m, 0x6004) == 0xBE && bus_read8(m, 0x6005) == 0xEF);
        CHECK((m->fdc.status & STX_SECTOR_CRC) == 0);
    } else {
        CHECK(m->fdc.dma_next_sector == 2);
        CHECK(bus_read8(m, 0x6000) == 0 && bus_read8(m, 0x6001) == 0 &&
              bus_read8(m, 0x6002) == 2 && bus_read8(m, 0x6003) == 2);
        CHECK(bus_read8(m, 0x6004) == 0x12 && bus_read8(m, 0x6005) == 0x34);
        CHECK((m->fdc.status & STX_SECTOR_CRC) != 0); /* sector 2 has CRC flag */
    }

    /* READ ADDRESS t0s1: RNF+CRC ID field reports the CRC error bit */
    fdc_type3(m, 0x00, 0, 0xC0, 0x60, 4000000);
    if (m->fdc.dma_next_sector == 2)
        CHECK((m->fdc.status & STX_SECTOR_CRC) != 0);
    else
        CHECK(m->fdc.dma_next_sector == 1 && (m->fdc.status & 0x38) == 0);

    /* state round-trip: raw track index rebuilt from img_name on load */
    CHECK(machine_save_state(m, "/tmp/test_fdc_raw.stst") == 0);
    {
        Machine *m2 = machine_create(1, 512 * 1024);
        CHECK(machine_load_state(m2, "/tmp/test_fdc_raw.stst") == 0);
        CHECK(m2->fdc.stx_raw[0] != NULL && m2->fdc.stx_raw[0][0].raw_size == 64);
        for (i = 0; i < 80; i++) bus_write8(m2, 0x6000 + i, 0xEE);
        fdc_type3(m2, 0x01, 0, 0xE0, 0x60, 4000000);
        for (i = 0; i < 64; i++)
            if (bus_read8(m2, 0x6000 + i) != (uint8_t)i) { CHECK(0); break; }
        machine_destroy(m2);
    }
    remove("/tmp/test_fdc_raw.stst");

    CHECK(fdc_eject_image(m, 0) == 0);
    CHECK(m->fdc.stx_raw[0] == NULL && m->fdc.stx_track_blob[0] == NULL);
    machine_destroy(m);
    remove(path);

    /* READ ADDRESS on a descriptor-less (simple) track: physical ID
     * field with a computed CRC */
    f = fopen(simp, "wb");
    stx_file_header(f, 1);
    stx_simple_track(f, 0, 0, 1, 0x55);
    fclose(f);
    m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    bus_write16(m, 0x1000, 0x60FE);
    machine_reset(m);
    CHECK(fdc_open_image(m, 0, simp) == 0);
    for (i = 0; i < 16; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_type3(m, 0x01, 0, 0xC0, 0x60, 4000000);
    CHECK(bus_read8(m, 0x6000) == 0 && bus_read8(m, 0x6001) == 0 &&
          bus_read8(m, 0x6002) == 1 && bus_read8(m, 0x6003) == 2);
    {
        uint16_t crc = 0xFFFF;
        int j;
        uint8_t id[4] = { 0, 0, 1, 2 };
        for (j = 0; j < 3; j++) crc = test_crc16(crc, 0xA1);
        crc = test_crc16(crc, 0xFE);
        for (j = 0; j < 4; j++) crc = test_crc16(crc, id[j]);
        CHECK(bus_read8(m, 0x6004) == (uint8_t)(crc >> 8));
        CHECK(bus_read8(m, 0x6005) == (uint8_t)(crc & 0xFF));
    }
    machine_destroy(m);
    remove(simp);

    /* an image whose size word exceeds its record is corrupt */
    f = fopen(bad, "wb");
    stx_file_header(f, 1);
    put32le(f, 16 + 16 + 2 + 4);   /* record: header + 1 descr + hdr + 4 */
    put32le(f, 0);
    put16le(f, 1);
    put16le(f, 0x41);              /* descriptors + image */
    put16le(f, 0);
    fputc(0, f); fputc(0, f);
    put32le(f, 0);                 /* data offset */
    put16le(f, 0); put16le(f, 0);
    fputc(0, f); fputc(0, f); fputc(1, f); fputc(2, f);
    put16le(f, 0);
    fputc(0, f); fputc(0, f);
    put16le(f, 100);               /* image size far beyond the record */
    { uint8_t b[4] = { 1, 2, 3, 4 }; fwrite(b, 1, 4, f); }
    fclose(f);
    m = machine_create(1, 512 * 1024);
    CHECK(fdc_open_image(m, 0, bad) == -1);
    machine_destroy(m);
    remove(bad);
}

/* ---- STX phase 3: variable bit rate — timing tables + ReadTime (DEVLOG §25) ---- */
struct timing_sector {
    uint8_t num, flags, fill;
    uint16_t read_time;     /* us, 0 = standard */
    int      has_table;     /* timing flag + 32-word table */
    uint16_t table_word;    /* word value for all 32 blocks */
};

/* complex track (revision 2) with per-sector ReadTime and an optional
 * timing record after the sector data (4-byte descriptor + big-endian
 * words, 32 words per timing-flagged sector, in descriptor order) */
static void stx_timing_track(FILE *f, int cyl, int side, int n,
                             const struct timing_sector *sec) {
    uint32_t data_len = 0, rec_size, off = 0, timing_words = 0;
    int i;
    for (i = 0; i < n; i++) {
        data_len += 512;
        if (sec[i].has_table) timing_words += 32;
    }
    rec_size = 16 + (uint32_t)n * 16 + data_len +
               (timing_words ? 4 + timing_words * 2 : 0);
    put32le(f, rec_size);
    put32le(f, 0);              /* fuzzy mask */
    put16le(f, (uint16_t)n);
    put16le(f, 1);              /* flags: sector descriptors */
    put16le(f, 6268);           /* MFM size */
    fputc(cyl | (side << 7), f);
    fputc(0, f);
    for (i = 0; i < n; i++) {
        put32le(f, off);
        put16le(f, 100);        /* bit position */
        put16le(f, sec[i].read_time);
        fputc(cyl, f); fputc(side, f);
        fputc(sec[i].num, f); fputc(2, f);
        put16le(f, 0);          /* ID CRC */
        fputc(sec[i].flags, f); fputc(0, f);
        off += 512;
    }
    for (i = 0; i < n; i++) {
        uint8_t buf[512];
        memset(buf, sec[i].fill, 512);
        fwrite(buf, 1, 512, f);
    }
    if (timing_words) {
        put16le(f, 5);          /* timing flags */
        put16le(f, (uint16_t)(timing_words * 2)); /* timing size */
        for (i = 0; i < n; i++) {
            int w;
            if (!sec[i].has_table) continue;
            for (w = 0; w < 32; w++) {
                fputc((uint8_t)(sec[i].table_word >> 8), f); /* big-endian */
                fputc((uint8_t)(sec[i].table_word & 0xFF), f);
            }
        }
    }
}

/* read a sector and measure the transfer phase (first DMA byte -> IRQ),
 * which cancels the rotational latency */
static uint64_t measure_read(Machine *m, int porta, int track, int sector, int dma_mid) {
    uint64_t t0 = 0, t1;
    uint64_t guard = m->cycles + 60000000;
    int i;
    for (i = 0; i < 512; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_set_porta(m, porta);
    fdc_write(m, 0xFF8609, 0x00);
    fdc_write(m, 0xFF860B, dma_mid);
    fdc_write(m, 0xFF860D, 0x00);
    fdc_write(m, 0xFF8606, 0x82); fdc_write(m, 0xFF8604, track);
    fdc_write(m, 0xFF8606, 0x84); fdc_write(m, 0xFF8604, sector);
    m->fdc.irq = 0;
    fdc_write(m, 0xFF8606, 0x80); fdc_write(m, 0xFF8604, 0x80);
    while (!t0 && m->cycles < guard) {
        machine_run(m, 64);
        if (bus_read8(m, 0x6000) != 0xEE) t0 = m->cycles;
    }
    while (!m->fdc.irq && m->cycles < guard) machine_run(m, 64);
    t1 = m->cycles;
    return t1 - t0;
}

static void test_stx_timing(void) {
    const char *path = "/tmp/test_fdc_vbr.stx";
    const char *rev0 = "/tmp/test_fdc_vbr_rev0.stx";
    const char *bad = "/tmp/test_fdc_vbr_bad.stx";
    Machine *m;
    FILE *f;
    double plain, timed, rt, rev0_rate;
    struct timing_sector sec[3] = {
        { 1, 0,                0x5A, 0,    0, 0    }, /* standard rate */
        { 2, STX_SECTOR_TIMING, 0xC3, 0,    1, 0x100 }, /* 2x slow blocks */
        { 3, 0,                0x7E, 8192, 0, 0    }, /* ReadTime: half rate */
    };

    f = fopen(path, "wb");
    stx_file_header(f, 1);      /* writes revision 2 */
    stx_timing_track(f, 0, 0, 3, sec);
    fclose(f);

    m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    bus_write16(m, 0x1000, 0x60FE); /* bra.s * */
    machine_reset(m);

    CHECK(fdc_open_image(m, 0, path) == 0);
    CHECK(m->fdc.stx_timing[0] != NULL && m->fdc.stx_timing_size[0] == 32);
    CHECK(m->fdc.stx_meta[0] != NULL);
    CHECK(m->fdc.stx_meta[0][0].timing_off == STX_NO_TIMING);
    CHECK(m->fdc.stx_meta[0][1].timing_off == 0);
    CHECK(m->fdc.stx_meta[0][1].read_time == 0);
    CHECK(m->fdc.stx_meta[0][2].timing_off == STX_NO_TIMING);
    CHECK(m->fdc.stx_meta[0][2].read_time == 8192);
    CHECK(m->fdc.stx_timing[0][0] == 0x100); /* big-endian converted */

    /* data still lands correctly on timed sectors */
    fdc_read_sector(m, 0x01, 0, 2, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0xC3);
    CHECK(bus_read8(m, 0x4000 + 511) == 0xC3);

    /* transfer-rate ratios (rotational latency cancels out) */
    plain = (double)measure_read(m, 0x01, 0, 1, 0x60) / 512.0;
    timed = (double)measure_read(m, 0x01, 0, 2, 0x60) / 512.0;
    rt    = (double)measure_read(m, 0x01, 0, 3, 0x60) / 512.0;
    CHECK(plain > 250.0 && plain < 265.0);            /* ~257 cycles/byte PAL */
    CHECK(timed / plain > 1.8 && timed / plain < 2.2); /* word 0x100 -> ~2x */
    CHECK(rt / plain > 0.4 && rt / plain < 0.6);       /* 8192us -> ~0.5x */

    CHECK(fdc_eject_image(m, 0) == 0);
    CHECK(m->fdc.stx_timing[0] == NULL);
    machine_destroy(m);
    remove(path);

    /* revision-0 file: timing flag uses the fixed default table
     * (Hatari TimingDataDefault) and needs no timing data in the file */
    f = fopen(rev0, "wb");
    fwrite("RSY\0", 1, 4, f);
    put16le(f, 3); put16le(f, 1); put16le(f, 0);
    fputc(1, f);                  /* track count */
    fputc(0, f);                  /* revision 0 */
    put32le(f, 0);
    {
        struct timing_sector rsec[1] = { { 1, STX_SECTOR_TIMING, 0x99, 0, 1, 0 } };
        /* builder writes a timing record; strip it by declaring a
           smaller record size: rev 0 needs no timing data */
        stx_timing_track(f, 0, 0, 1, rsec);
    }
    fclose(f);
    /* patch the record size to exclude the timing record */
    {
        long sz;
        f = fopen(rev0, "r+b");
        fseek(f, 16, SEEK_SET);
        sz = 16 + 16 + 512;       /* header + 1 descriptor + data */
        put32le(f, (uint32_t)sz);
        fclose(f);
    }
    m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    bus_write16(m, 0x1000, 0x60FE);
    machine_reset(m);
    CHECK(fdc_open_image(m, 0, rev0) == 0);
    CHECK(m->fdc.stx_timing[0] != NULL && m->fdc.stx_timing_size[0] == 32);
    CHECK(m->fdc.stx_meta[0][0].timing_off == 0); /* shared default table */
    CHECK(m->fdc.stx_timing[0][0] == 0x7f);       /* default table word */
    fdc_read_sector(m, 0x01, 0, 1, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x99);
    rev0_rate = (double)measure_read(m, 0x01, 0, 1, 0x60) / 512.0;
    CHECK(rev0_rate / plain > 0.8 && rev0_rate / plain < 1.2); /* ~standard avg */
    machine_destroy(m);
    remove(rev0);

    /* revision-2 image whose timing data exceeds the record: corrupt */
    f = fopen(bad, "wb");
    stx_file_header(f, 1);
    put32le(f, 16 + 16 + 512 + 4 + 8); /* record claims 8 bytes of table */
    put32le(f, 0);
    put16le(f, 1);
    put16le(f, 1);
    put16le(f, 6268);
    fputc(0, f); fputc(0, f);
    put32le(f, 0);                 /* data offset */
    put16le(f, 100); put16le(f, 0);
    fputc(0, f); fputc(0, f); fputc(1, f); fputc(2, f);
    put16le(f, 0);
    fputc(STX_SECTOR_TIMING, f); fputc(0, f);
    { uint8_t buf[512]; memset(buf, 0x55, 512); fwrite(buf, 1, 512, f); }
    put16le(f, 5); put16le(f, 16); /* timing descriptor */
    { uint8_t b[8] = {0}; fwrite(b, 1, 8, f); } /* only 8 of 64 bytes */
    fclose(f);
    m = machine_create(1, 512 * 1024);
    CHECK(fdc_open_image(m, 0, bad) == -1);
    machine_destroy(m);
    remove(bad);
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


/* ---- FDC gaps: absent sectors + WRITE TRACK save buffer (DEVLOG §26) ---- */
/* descriptor track where only the listed sectors exist; sectors without a
 * descriptor are absent from the image (Hatari STX_FindSector fails) */
static void stx_sparse_track(FILE *f, int cyl, int side,
                             const int *sectors, const uint8_t *fills, int n) {
    uint8_t sec[512];
    int i;
    put32le(f, 16 + (uint32_t)n * 16 + (uint32_t)n * 512);
    put32le(f, 0);              /* fuzzy mask */
    put16le(f, (uint16_t)n);    /* sector count = descriptor count */
    put16le(f, 1);              /* flags: sector descriptors */
    put16le(f, 0);              /* track length */
    fputc(cyl | (side << 7), f);
    fputc(0, f);
    for (i = 0; i < n; i++) {
        put32le(f, (uint32_t)i * 512); /* data offset rel. to track data */
        put16le(f, 0);         /* bit position */
        put16le(f, 0);         /* read time */
        fputc(cyl, f); fputc(side, f); fputc(sectors[i], f); fputc(2, f);
        put16le(f, 0);         /* CRC */
        fputc(0, f); fputc(0, f);
    }
    for (i = 0; i < n; i++) {
        memset(sec, fills[i], 512);
        fwrite(sec, 1, 512, f);
    }
}

static void test_fdc_gaps(void) {
    const char *path = "/tmp/test_fdc_gaps.stx";
    const char *stpath = "/tmp/test_fdc_gaps.st";
    Machine *m, *m2;
    FILE *f;
    int i, k;
    uint8_t imgA[64], imgB[32], pat[64], pat2[64];
    int sp02[] = { 1, 3 };       /* t0s0: sector 2 absent (middle gap) */
    uint8_t fl02[] = { 0x11, 0x33 };
    int sp2[] = { 3 };           /* t2s0: only sector 3 present */
    uint8_t fl2[] = { 0x55 };
    struct raw_sector sA[1] = { { 1, 0, 1, 2, 0x1234, 0, 0x99 } };
    struct raw_sector sB[1] = { { 1, 1, 1, 2, 0x5678, 0, 0x88 } };

    for (i = 0; i < 64; i++) {
        imgA[i] = (uint8_t)(i * 3 + 1);
        pat[i] = (uint8_t)(i * 5 + 7);
        pat2[i] = (uint8_t)(0x80 + i);
    }
    for (i = 0; i < 32; i++) imgB[i] = (uint8_t)(0xA0 + i);

    f = fopen(path, "wb");
    stx_file_header(f, 5);
    stx_sparse_track(f, 0, 0, sp02, fl02, 2);  /* t0s0: 1,3 present */
    stx_simple_track(f, 0, 1, 3, 0x77);        /* t0s1: simple track */
    stx_raw_track(f, 1, 0, 1, sA, 6268, 0x41, imgA, 64, 0); /* t1s0 */
    stx_raw_track(f, 1, 1, 1, sB, 6268, 0x41, imgB, 32, 0); /* t1s1 */
    stx_sparse_track(f, 2, 0, sp2, fl2, 1);    /* t2s0: only sector 3 */
    fclose(f);

    m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    bus_write16(m, 0x1000, 0x60FE); /* bra.s * */
    machine_reset(m);

    CHECK(fdc_open_image(m, 0, path) == 0);
    CHECK(m->fdc.geom_spt[0] == 3 && m->fdc.geom_heads[0] == 2 &&
          m->fdc.geom_tracks[0] == 3);

    /* absent sector (no descriptor) -> RNF, IRQ, no DMA write */
    for (i = 0; i < 512; i++) bus_write8(m, 0x4000 + i, 0xEE);
    fdc_read_sector(m, 0x01, 0, 2, 0x40);
    CHECK(m->fdc.irq == 1);
    CHECK((m->fdc.status & STX_SECTOR_RNF) != 0);
    CHECK(bus_read8(m, 0x4000) == 0xEE && bus_read8(m, 0x41FF) == 0xEE);

    /* present sectors on the same track still read fine */
    fdc_read_sector(m, 0x01, 0, 1, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x11);
    CHECK((m->fdc.status & 0x38) == 0);
    fdc_read_sector(m, 0x01, 0, 3, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x33);
    CHECK((m->fdc.status & 0x38) == 0);

    /* t2s0: sectors 1 and 2 absent, sector 3 present */
    fdc_read_sector(m, 0x01, 2, 1, 0x40);
    CHECK((m->fdc.status & STX_SECTOR_RNF) != 0);
    fdc_read_sector(m, 0x01, 2, 2, 0x40);
    CHECK((m->fdc.status & STX_SECTOR_RNF) != 0);
    fdc_read_sector(m, 0x01, 2, 3, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x55);
    CHECK((m->fdc.status & 0x38) == 0);

    /* simple tracks keep the zero-fill behavior (documented deviation) */
    fdc_read_sector(m, 0x00, 0, 2, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x00);
    CHECK((m->fdc.status & 0x38) == 0);
    CHECK(m->fdc.irq == 1);

    /* READ ADDRESS on t2s0 must always return sector 3's ID field,
     * whatever the rotational position (absent sectors are skipped) */
    for (k = 0; k < 4; k++) {
        for (i = 0; i < 16; i++) bus_write8(m, 0x6000 + i, 0xEE);
        fdc_type3(m, 0x01, 2, 0xC0, 0x60, 4000000);
        CHECK(m->fdc.irq == 1);
        CHECK(m->fdc.dma_next_sector == 3);
        CHECK(bus_read8(m, 0x6002) == 3);
        CHECK(bus_read8(m, 0x6006) == 0xEE); /* exactly 6 bytes */
    }
    /* READ ADDRESS on t0s0 never returns the absent sector 2 */
    for (k = 0; k < 6; k++) {
        for (i = 0; i < 16; i++) bus_write8(m, 0x6000 + i, 0xEE);
        fdc_type3(m, 0x01, 0, 0xC0, 0x60, 4000000);
        CHECK(m->fdc.irq == 1);
        CHECK(m->fdc.dma_next_sector != 2);
        CHECK(bus_read8(m, 0x6002) != 2);
    }

    /* WRITE TRACK on STX (t1s0, 64-byte raw image): streams memory into
     * the save buffer, then READ TRACK plays it back byte-exactly */
    for (i = 0; i < 64; i++) bus_write8(m, 0x6000 + i, pat[i]);
    fdc_type3(m, 0x01, 1, 0xF0, 0x60, 4000000);
    CHECK(m->fdc.irq == 1);
    CHECK((m->fdc.status & 0x3C) == 0);
    CHECK(m->fdc.wt_valid[0] == 1 && m->fdc.wt_size[0] == 64 &&
          m->fdc.wt_track[0] == 1 && m->fdc.wt_side[0] == 0);
    for (i = 0; i < 128; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_type3(m, 0x01, 1, 0xE0, 0x60, 4000000);
    CHECK(m->fdc.irq == 1);
    for (i = 0; i < 64; i++) CHECK(bus_read8(m, 0x6000 + i) == pat[i]);
    CHECK(bus_read8(m, 0x6040) == 0xEE); /* exactly 64 bytes */

    /* the written track shadows only its own track/side: t1s1 still
     * streams its raw image */
    for (i = 0; i < 64; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_type3(m, 0x00, 1, 0xE0, 0x60, 4000000);
    CHECK(m->fdc.irq == 1);
    for (i = 0; i < 32; i++) CHECK(bus_read8(m, 0x6000 + i) == imgB[i]);
    CHECK(bus_read8(m, 0x6020) == 0xEE);

    /* rewriting the same track replaces the save buffer */
    for (i = 0; i < 64; i++) bus_write8(m, 0x6000 + i, pat2[i]);
    fdc_type3(m, 0x01, 1, 0xF0, 0x60, 4000000);
    CHECK(m->fdc.irq == 1);
    CHECK((m->fdc.status & 0x3C) == 0);
    for (i = 0; i < 128; i++) bus_write8(m, 0x6000 + i, 0xEE);
    fdc_type3(m, 0x01, 1, 0xE0, 0x60, 4000000);
    CHECK(m->fdc.irq == 1);
    for (i = 0; i < 64; i++) CHECK(bus_read8(m, 0x6000 + i) == pat2[i]);
    CHECK(bus_read8(m, 0x6040) == 0xEE);

    /* sector reads are unaffected by the written track */
    fdc_read_sector(m, 0x01, 1, 1, 0x40);
    CHECK(bus_read8(m, 0x4000) == 0x99);
    CHECK((m->fdc.status & 0x38) == 0);

    /* eject frees the save buffer */
    CHECK(fdc_eject_image(m, 0) == 0);
    CHECK(m->fdc.wt_buf[0] == NULL && m->fdc.wt_valid[0] == 0);
    machine_destroy(m);

    /* WRITE TRACK on a plain .ST image: not supported, lost-data status
     * (Hatari FDC_WriteTrack_ST), no save buffer, image untouched */
    f = fopen(stpath, "wb");
    {
        uint8_t zero[512] = { 0 };
        for (i = 0; i < 2 * 9; i++) fwrite(zero, 1, 512, f);
    }
    fclose(f);
    m2 = machine_create(1, 512 * 1024);
    bus_write32(m2, 0, 0x8000);
    bus_write32(m2, 4, 0x1000);
    bus_write16(m2, 0x1000, 0x60FE);
    machine_reset(m2);
    CHECK(fdc_open_image(m2, 0, stpath) == 0);
    for (i = 0; i < 64; i++) bus_write8(m2, 0x6000 + i, 0x5A);
    fdc_type3(m2, 0x01, 0, 0xF0, 0x60, 4000000);
    CHECK(m2->fdc.irq == 1);
    CHECK((m2->fdc.status & 0x04) != 0); /* lost data */
    CHECK(m2->fdc.wt_valid[0] == 0 && m2->fdc.wt_buf[0] == NULL);
    /* the image still reads back normally afterwards */
    fdc_read_sector(m2, 0x01, 0, 1, 0x40);
    CHECK(m2->fdc.irq == 1);
    CHECK((m2->fdc.status & 0x3C) == 0);
    machine_destroy(m2);

    remove(path);
    remove(stpath);
}

/* ---- variable sector sizes: 128 << (ID_Size & 3) (DEVLOG §27) ---- */
/* descriptor track with per-sector size codes; data offsets pack each
 * sector's 128 << (code & 3) bytes; optional fuzzy mask between the
 * descriptors and the data area */
static void stx_sized_track(FILE *f, int cyl, int side, int n,
                            const uint8_t *codes, const uint8_t *fills,
                            const uint8_t *sflags,
                            const uint8_t *mask, uint32_t mask_len) {
    uint32_t data_len = 0, rec_size, off = 0;
    uint8_t buf[1024];
    int i;
    for (i = 0; i < n; i++)
        if (!(sflags[i] & STX_SECTOR_RNF)) data_len += 128u << (codes[i] & 3);
    rec_size = 16 + (uint32_t)n * 16 + mask_len + data_len;
    put32le(f, rec_size);
    put32le(f, mask_len);
    put16le(f, (uint16_t)n);
    put16le(f, 1);              /* flags: sector descriptors */
    put16le(f, 0);              /* track length */
    fputc(cyl | (side << 7), f);
    fputc(0, f);
    for (i = 0; i < n; i++) {
        put32le(f, (sflags[i] & STX_SECTOR_RNF) ? 0xDEADBEEFu : off);
        put16le(f, 0); put16le(f, 0);
        fputc(cyl, f); fputc(side, f);
        fputc(i + 1, f); fputc(codes[i], f);
        put16le(f, 0);
        fputc(sflags[i], f); fputc(0, f);
        if (!(sflags[i] & STX_SECTOR_RNF)) off += 128u << (codes[i] & 3);
    }
    if (mask_len) fwrite(mask, 1, mask_len, f);
    for (i = 0; i < n; i++) {
        uint32_t sz = 128u << (codes[i] & 3);
        if (sflags[i] & STX_SECTOR_RNF) continue;
        memset(buf, fills[i], sz);
        fwrite(buf, 1, sz, f);
    }
}

static void clear_sent(Machine *m, uint32_t addr, int len) {
    int i;
    for (i = 0; i < len; i++) bus_write8(m, addr + (uint32_t)i, 0xEE);
}

static void test_stx_sectorsize(void) {
    const char *path = "/tmp/test_fdc_size.stx";
    Machine *m;
    FILE *f;
    int i, k, next;
    double plain, timed;
    uint8_t codes[4] = { 0, 1, 2, 3 };
    uint8_t fills[4] = { 0x11, 0x22, 0x33, 0x44 };
    uint8_t sflags4[4] = { 0, 0, 0, 0 };
    uint8_t code1[1] = { 0x83 }; /* high bits masked: & 3 -> 1024 bytes */
    uint8_t fill1[1] = { 0x55 };
    uint8_t sflags1[1] = { 0 };
    uint8_t codes2[2] = { 0, 2 };
    uint8_t fills2[2] = { 0xAB, 0xCD };
    uint8_t sflags2[2] = { STX_SECTOR_FUZZY, STX_SECTOR_FUZZY };
    uint8_t mask[640];
    uint8_t buf[1024];
    StxSectorMeta *meta;

    memset(mask, 0x0F, 128);       /* sector 1: low nibble stable */
    memset(mask + 128, 0xF0, 512); /* sector 2: high nibble stable */

    f = fopen(path, "wb");
    stx_file_header(f, 4);
    stx_sized_track(f, 0, 0, 4, codes, fills, sflags4, NULL, 0);   /* t0s0 */
    stx_sized_track(f, 1, 0, 1, code1, fill1, sflags1, NULL, 0);    /* t1s0 */
    stx_sized_track(f, 2, 0, 2, codes2, fills2, sflags2, mask, sizeof mask); /* t2s0 */
    /* t3s0: one 128-byte sector with an 8-word timing table (word
     * 0x0100 -> ~2x slow blocks), record at track_data + max_end(128) */
    put32le(f, 16 + 16 + 128 + 4 + 16);
    put32le(f, 0);
    put16le(f, 1);
    put16le(f, 1);
    put16le(f, 0);
    fputc(3, f); fputc(0, f);
    put32le(f, 0);                 /* data offset */
    put16le(f, 0); put16le(f, 0);
    fputc(3, f); fputc(0, f); fputc(1, f); fputc(0, f); /* size code 0 */
    put16le(f, 0);
    fputc(STX_SECTOR_TIMING, f); fputc(0, f);
    memset(buf, 0x66, 128); fwrite(buf, 1, 128, f);
    put16le(f, 5); put16le(f, 16); /* timing descriptor: 8 words */
    for (i = 0; i < 8; i++) { fputc(0x01, f); fputc(0x00, f); }
    fclose(f);

    m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    bus_write16(m, 0x1000, 0x60FE); /* bra.s * */
    machine_reset(m);

    CHECK(fdc_open_image(m, 0, path) == 0);
    CHECK(m->fdc.geom_spt[0] == 4 && m->fdc.geom_heads[0] == 1 &&
          m->fdc.geom_tracks[0] == 4);

    /* layout pass: per-slot offset+size in the decoded temp image
     * (slot idx = cyl*4 + sector-1; heads=1, spt=4) */
    meta = m->fdc.stx_meta[0];
    CHECK(meta != NULL && m->fdc.stx_meta_count[0] == 16);
    CHECK(meta[0].data_size == 128 && meta[0].data_off == 0);
    CHECK(meta[1].data_size == 256 && meta[1].data_off == 128);
    CHECK(meta[2].data_size == 512 && meta[2].data_off == 384);
    CHECK(meta[3].data_size == 1024 && meta[3].data_off == 896);
    CHECK(meta[4].data_size == 1024 && meta[4].data_off == 1920);
    CHECK(meta[4].id_size == 0x83); /* mastered code kept, size masked */
    CHECK(meta[8].data_size == 128 && meta[8].data_off == 4480);
    CHECK(meta[9].data_size == 512 && meta[9].data_off == 4608);
    CHECK(meta[12].data_size == 128 && meta[12].data_off == 6144);
    /* fuzzy mask consumed SectorSize bytes per fuzzy sector (Hatari) */
    CHECK(meta[8].fuzzy_off == 0 && meta[9].fuzzy_off == 128);
    /* timing table: 128/16 = 8 words for the 128-byte sector */
    CHECK(m->fdc.stx_timing_size[0] == 8 && meta[12].timing_off == 0);

    /* reads transfer exactly the descriptor's size */
    clear_sent(m, 0x4000, 0x1800);
    fdc_read_sector(m, 0x01, 0, 1, 0x40);         /* 128 bytes */
    for (i = 0; i < 128; i++) CHECK(bus_read8(m, 0x4000 + i) == 0x11);
    CHECK(bus_read8(m, 0x4080) == 0xEE);
    CHECK((m->fdc.status & 0x38) == 0 && m->fdc.irq == 1);

    clear_sent(m, 0x4000, 0x1800);
    fdc_read_sector(m, 0x01, 0, 2, 0x40);         /* 256 bytes */
    for (i = 0; i < 256; i++) CHECK(bus_read8(m, 0x4000 + i) == 0x22);
    CHECK(bus_read8(m, 0x4100) == 0xEE);
    CHECK((m->fdc.status & 0x38) == 0);

    clear_sent(m, 0x4000, 0x1800);
    fdc_read_sector(m, 0x01, 0, 3, 0x40);         /* 512 bytes */
    for (i = 0; i < 512; i++) CHECK(bus_read8(m, 0x4000 + i) == 0x33);
    CHECK(bus_read8(m, 0x4200) == 0xEE);
    CHECK((m->fdc.status & 0x38) == 0);

    clear_sent(m, 0x4000, 0x1800);
    fdc_read_sector(m, 0x01, 0, 4, 0x40);         /* 1024 bytes */
    for (i = 0; i < 1024; i++) CHECK(bus_read8(m, 0x4000 + i) == 0x44);
    CHECK(bus_read8(m, 0x4400) == 0xEE);
    CHECK((m->fdc.status & 0x38) == 0);

    clear_sent(m, 0x4000, 0x1800);
    fdc_read_sector(m, 0x01, 1, 1, 0x40);         /* t1s0: 1024 bytes */
    for (i = 0; i < 1024; i++) CHECK(bus_read8(m, 0x4000 + i) == 0x55);
    CHECK(bus_read8(m, 0x4400) == 0xEE);
    CHECK((m->fdc.status & 0x38) == 0);

    /* fuzzy sectors: exact length + masked bits stable */
    clear_sent(m, 0x4000, 0x1800);
    fdc_read_sector(m, 0x01, 2, 1, 0x40);         /* 128-byte fuzzy */
    for (i = 0; i < 128; i++)
        CHECK((bus_read8(m, 0x4000 + i) & 0x0F) == 0x0B);
    CHECK(bus_read8(m, 0x4080) == 0xEE);
    CHECK((m->fdc.status & 0x38) == 0);

    clear_sent(m, 0x4000, 0x1800);
    fdc_read_sector(m, 0x01, 2, 2, 0x40);         /* 512-byte fuzzy */
    for (i = 0; i < 512; i++)
        CHECK((bus_read8(m, 0x4000 + i) & 0xF0) == 0xC0);
    CHECK(bus_read8(m, 0x4200) == 0xEE);
    CHECK((m->fdc.status & 0x38) == 0);

    clear_sent(m, 0x4000, 0x1800);
    fdc_read_sector(m, 0x01, 3, 1, 0x40);         /* timing sector */
    for (i = 0; i < 128; i++) CHECK(bus_read8(m, 0x4000 + i) == 0x66);
    CHECK(bus_read8(m, 0x4080) == 0xEE);
    CHECK((m->fdc.status & 0x38) == 0);

    /* READ ADDRESS returns the mastered size code of the next sector */
    for (k = 0; k < 4; k++) {
        clear_sent(m, 0x6000, 16);
        fdc_type3(m, 0x01, 0, 0xC0, 0x60, 4000000);
        CHECK(m->fdc.irq == 1);
        next = m->fdc.dma_next_sector;
        CHECK(next >= 1 && next <= 4);
        CHECK(bus_read8(m, 0x6002) == next);
        CHECK(bus_read8(m, 0x6003) == codes[next - 1]);
    }

    /* READ TRACK synthesis uses each sector's size (data at
     * 120/350/708/1322, GAP5 padding from 2388) */
    clear_sent(m, 0x6000, 0x2000);
    fdc_type3(m, 0x01, 0, 0xE0, 0x60, 6000000);
    CHECK(m->fdc.irq == 1);
    CHECK(bus_read8(m, 0x6000 + 120) == 0x11);
    CHECK(bus_read8(m, 0x6000 + 247) == 0x11);
    CHECK(bus_read8(m, 0x6000 + 350) == 0x22);
    CHECK(bus_read8(m, 0x6000 + 605) == 0x22);
    CHECK(bus_read8(m, 0x6000 + 708) == 0x33);
    CHECK(bus_read8(m, 0x6000 + 1219) == 0x33);
    CHECK(bus_read8(m, 0x6000 + 1322) == 0x44);
    CHECK(bus_read8(m, 0x6000 + 2345) == 0x44);
    CHECK(bus_read8(m, 0x6000 + 2400) == 0x4E);
    CHECK(bus_read8(m, 0x6000 + 6267) == 0x4E);

    /* variable bit rate scales with the sector size: the 128-byte
     * timing sector (word 0x0100) reads at ~2x the plain 128-byte rate */
    plain = (double)measure_read(m, 0x01, 0, 1, 0x60) / 128.0;
    timed = (double)measure_read(m, 0x01, 3, 1, 0x60) / 128.0;
    CHECK(plain > 250.0 && plain < 265.0);
    CHECK(timed / plain > 1.8 && timed / plain < 2.2);

    CHECK(fdc_eject_image(m, 0) == 0);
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

    test_stx();
    test_stx_protection();
    test_stx_rawtrack();
    test_stx_timing();
    test_precise_timing();
    test_fdc_gaps();
    test_stx_sectorsize();

    machine_destroy(m);
    remove(path);
    if (failures == 0) printf("test_fdc: ALL PASS\n");
    return failures ? 1 : 0;
}
