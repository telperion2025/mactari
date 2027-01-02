/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* fdc.c — WD1772 floppy controller + DMA + ACSI hard disk (functional model) */
#include "machine.h"
#include <string.h>
#include <stdlib.h>

#define ST_SPT 9
#define ST_TRACKS 80
#define ST_SECTOR 512

/* ---- precise timing helpers (see include/fdc.h for the model) ---- */
static double fdc_cpu_hz(Machine *m) {
    return m->machine_pal ? CPU_HZ_PAL : CPU_HZ_NTSC;
}

/* one byte on the wire at 250 kbit/s (32 us), rounded to whole cycles */
static uint64_t fdc_byte_cycles(Machine *m) {
    return (uint64_t)(FDC_BYTE_US * 1e-6 * fdc_cpu_hz(m) + 0.5);
}

static uint64_t fdc_ms_cycles(Machine *m, double ms) {
    return (uint64_t)(ms * 1e-3 * fdc_cpu_hz(m) + 0.5);
}

/* one disk revolution at 300 RPM (index pulse period) */
static uint64_t fdc_rev_cycles(Machine *m) {
    return fdc_ms_cycles(m, FDC_REV_MS);
}

/* WD1772 type-I stepping rate from command bits 0-1 (TOS seekrate
 * encoding: 0=6ms, 1=12ms, 2=2ms, 3=3ms per track) */
static uint64_t fdc_step_cycles(Machine *m, uint8_t cmd) {
    static const double rate_ms[4] = { 6.0, 12.0, 2.0, 3.0 };
    return fdc_ms_cycles(m, rate_ms[cmd & 3]);
}

/* rotational latency until the requested sector rotates under the head:
 * sectors lie sequentially from the index pulse; the phase free-runs
 * from reset.  Plus the ID-field/data-mark lead before the first DRQ,
 * and the E-flag (bit 4) pre-execution delay on type II/III commands. */
static uint64_t fdc_rot_latency(Machine *m) {
    Fdc *f = &m->fdc;
    uint64_t rev = fdc_rev_cycles(m);
    uint64_t byte = fdc_byte_cycles(m);
    uint64_t pos = m->cycles % rev;
    uint64_t spt = f->geom_spt[f->cur_drive] ? (uint64_t)f->geom_spt[f->cur_drive] : ST_SPT;
    int sector = f->sector;
    uint64_t target, lat;
    if (sector < 1) sector = 1;
    if ((uint64_t)sector > spt) sector = (int)spt;
    target = (uint64_t)(sector - 1) * (rev / spt);
    lat = (target + rev - pos) % rev;
    lat += FDC_ID_LEAD_BYTES * byte;
    if (f->cmd & 0x10) lat += fdc_ms_cycles(m, FDC_SETTLE_MS); /* E flag */
    return lat;
}

void fdc_reset(Machine *m) {
    Fdc *f = &m->fdc;
    f->status = 0x00; /* bit0 (busy) clear at reset */
    f->track = 0; f->sector = 1; f->data = 0;
    f->cmd = 0;
    f->irq = 0; f->drq = 0;
    f->dma_addr = 0; f->dma_mode = 0; f->sector_count = 0;
    f->dma_active = 0; f->pending_cmd = 0; f->sector_bytes_left = 0;
    f->dma_next_sector = 0;
    f->cur_drive = 0; f->cur_side = 0; f->selected = 0;
    for (int i = 0; i < 2; i++) { f->geom_spt[i] = ST_SPT; f->geom_heads[i] = 1; f->geom_tracks[i] = ST_TRACKS; }
}

void fdc_close(Machine *m) {
    Fdc *f = &m->fdc;
    for (int i = 0; i < 2; i++) fdc_unload_image(m, i);
    if (f->hd_img) { fclose(f->hd_img); f->hd_img = NULL; }
}

static void detect_geom(Fdc *f, int drive) {
    if (!f->img[drive]) return;
    fseek(f->img[drive], 0, SEEK_END);
    long size = ftell(f->img[drive]);
    long sectors = size / ST_SECTOR;
    f->geom_tracks[drive] = ST_TRACKS;
    f->geom_heads[drive] = (sectors > ST_SPT * ST_TRACKS) ? 2 : 1;
    f->geom_spt[drive] = ST_SPT;
    f->present[drive] = 1;
}

/* ---- MSA (Magic Shadow Archiver) image support ----
 * Format (all words big-endian):
 *   header:  word $0E0F magic, word sectors/track, word sides-1,
 *            word starting track, word ending track (all 0-based)
 *   then one block per track+side in alternating side order:
 *            word data length, then data bytes.
 *   data length == 512*spt  -> raw track, copy verbatim
 *   data length <  512*spt  -> RLE: bytes copy literally until $E5, which
 *            starts a run: $E5 <byte> <word count BE> (a literal $E5 on
 *            disk is encoded as the run $E5 $E5 $00 $01)
 * The decoded image is written to an anonymous tmpfile in absolute
 * .ST layout (tracks before the starting track are zero-filled) and is
 * read-only: writes get the WD1772 write-protect error. */
static int msa_open(Machine *m, int drive, const char *path) {
    Fdc *f = &m->fdc;
    FILE *in = NULL, *out = NULL;
    uint8_t hdr[10], lenb[2], zero[512] = { 0 };
    uint8_t *buf = NULL;
    int spt, sides, trk0, trk1, t, s, track_bytes, rc = -1;

    in = fopen(path, "rb");
    if (!in) return -1;
    if (fread(hdr, 1, 10, in) != 10) goto done;
    spt   = (hdr[2] << 8) | hdr[3];
    sides = ((hdr[4] << 8) | hdr[5]) + 1;
    trk0  = (hdr[6] << 8) | hdr[7];
    trk1  = (hdr[8] << 8) | hdr[9];
    if (spt < 1 || spt > 32 || sides < 1 || sides > 2 ||
        trk0 > trk1 || trk1 > 255) goto done;
    track_bytes = spt * ST_SECTOR;
    buf = malloc(track_bytes);
    out = tmpfile();
    if (!buf || !out) goto done;

    /* zero-fill tracks before the starting track (absolute offsets) */
    for (t = 0; t < trk0 * sides; t++)
        for (s = 0; s < spt; s++)
            if (fwrite(zero, 1, ST_SECTOR, out) != ST_SECTOR) goto done;

    for (t = trk0; t <= trk1; t++) {
        for (s = 0; s < sides; s++) {
            int len, produced = 0, consumed = 0;
            if (fread(lenb, 1, 2, in) != 2) goto done;
            len = (lenb[0] << 8) | lenb[1];
            if (len == track_bytes) {
                /* uncompressed track */
                if (fread(buf, 1, track_bytes, in) != (size_t)track_bytes) goto done;
            } else if (len < track_bytes) {
                /* RLE-compressed track */
                while (consumed < len && produced < track_bytes) {
                    int c = fgetc(in);
                    if (c == EOF) goto done;
                    consumed++;
                    if (c != 0xE5) {
                        buf[produced++] = (uint8_t)c;
                    } else {
                        int d = fgetc(in), hi = fgetc(in), lo = fgetc(in), run;
                        if (d == EOF || hi == EOF || lo == EOF) goto done;
                        consumed += 3;
                        run = (hi << 8) | lo;
                        if (run < 1 || produced + run > track_bytes) goto done;
                        memset(buf + produced, d, run);
                        produced += run;
                    }
                }
                if (produced != track_bytes) goto done; /* under-run */
            } else {
                goto done; /* length larger than a whole track: corrupt */
            }
            if (fwrite(buf, 1, track_bytes, out) != (size_t)track_bytes) goto done;
        }
    }
    rc = 0;

done:
    if (in) fclose(in);
    free(buf);
    if (rc != 0) {
        if (out) fclose(out);
        return -1;
    }
    f->img[drive] = out;
    strncpy(f->img_name[drive], path, 511);
    f->img_name[drive][511] = 0;
    f->geom_spt[drive] = spt;
    f->geom_heads[drive] = sides;
    f->geom_tracks[drive] = trk1 + 1;
    f->present[drive] = 1;
    f->img_readonly[drive] = 1;
    return 0;
}

/* ---- STX (Pasti) image support ----
 * Format (all multi-byte values little-endian):
 *   file header (16 bytes): "RSY\0" magic, word version (3), word tool
 *   (1 = Pasti, $CC = Discovery Cartridge), word reserved, byte track
 *   record count, byte revision (0/2), long reserved
 *   then one track record per track+side, advanced by the record size:
 *     track header (16 bytes): long record size (whole record), long
 *     fuzzy mask size, word sector count, word flags (bit 0 = sector
 *     descriptors present, bit 6 = raw MFM track image present, bit 7 =
 *     track image has a sync word), word track length, byte track number
 *     (bit 7 = side), byte type
 *     simple track (flags bit 0 clear, no track image): the sector data
 *     follows the header directly, sectorCount x 512 bytes, sectors
 *     1..N in order (the ".ST-like" layout Pasti writes for plain disks)
 *     complex track (flags bit 0 set): sectorCount 16-byte sector
 *     descriptors, then the optional fuzzy mask, then the sector data
 *     area; each descriptor: long data offset (relative to the data
 *     area), word bit position, word read time, byte address track,
 *     byte address head, byte sector number, byte size code
 *     (sector size = 128 << code), word CRC, byte flags (bit 7 = fuzzy
 *     bytes, bit 5 = deleted, bit 4 = record not found, bit 3 = CRC
 *     error, bit 0 = timing record follows), byte reserved
 * The decoded image is written to an anonymous tmpfile in absolute
 * .ST layout and is read-only: writes get the WD1772 write-protect
 * error.  Protection features this emulator cannot represent (raw
 * track images, fuzzy masks/bytes, deleted/RNF/CRC-error sectors,
 * non-512-byte sectors, timing records) are rejected with a clear
 * error on stderr. */
static uint16_t stx_u16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t stx_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- STX protection metadata helpers ---- */
/* lookup by (cyl, side, sector); NULL when the drive has no metadata */
static StxSectorMeta *stx_meta_find(Fdc *f, int drive, int cyl, int side, int sector) {
    uint32_t idx;
    if (!f->stx_meta[drive] || sector < 1 || cyl < 0 || side < 0) return NULL;
    idx = ((uint32_t)(cyl * f->geom_heads[drive] + side) * (uint32_t)f->geom_spt[drive]
           + (uint32_t)(sector - 1));
    if (idx >= f->stx_meta_count[drive]) return NULL;
    return &f->stx_meta[drive][idx];
}

/* deterministic per-byte random source for fuzzy bits: reads at
 * different cycle counts give different bits, and a saved state
 * replays identically (hash of cycles + position) */
static uint8_t stx_fuzzy_rand(Machine *m, uint32_t salt) {
    uint32_t h = (uint32_t)m->cycles * 2654435761u;
    h ^= salt * 2246822519u;
    h ^= (uint32_t)m->fdc.track * 40503u + (uint32_t)m->fdc.sector * 277u
       + (uint32_t)m->fdc.cur_side * 131u + (uint32_t)m->fdc.cur_drive * 17u;
    h ^= h >> 15; h *= 3266489917u; h ^= h >> 16;
    return (uint8_t)h;
}

void fdc_unload_image(Machine *m, int drive) {
    Fdc *f = &m->fdc;
    if (drive < 0 || drive > 1) return;
    if (f->img[drive]) { fclose(f->img[drive]); f->img[drive] = NULL; }
    free(f->stx_meta[drive]);   f->stx_meta[drive] = NULL;
    f->stx_meta_count[drive] = 0;
    free(f->stx_fuzzy[drive]);  f->stx_fuzzy[drive] = NULL;
    f->stx_fuzzy_size[drive] = 0;
    free(f->stx_raw[drive]);    f->stx_raw[drive] = NULL;
    f->stx_raw_count[drive] = 0;
    free(f->stx_track_blob[drive]); f->stx_track_blob[drive] = NULL;
    f->stx_track_blob_size[drive] = 0;
    free(f->stx_timing[drive]); f->stx_timing[drive] = NULL;
    f->stx_timing_size[drive] = 0;
    free(f->wt_buf[drive]); f->wt_buf[drive] = NULL;
    f->wt_size[drive] = 0;
    f->wt_valid[drive] = 0;
    f->dma_next_sector = 0;
    f->present[drive] = 0;
    f->img_readonly[drive] = 0;
    f->img_name[drive][0] = 0;
}

/* Default timing table for revision-0 files (Hatari TimingDataDefault,
 * Macrodos): 1 unit = 32 FDC cycles + 28 per 16-byte block, so 0x7f/0x80
 * is a standard block (4092-4124 cycles) */
static const uint16_t stx_timing_default[32] = {
    0x7f,0x7f,0x7f,0x7f,0x7f,0x7f,0x7f,0x7f,
    0x85,0x85,0x85,0x85,0x85,0x85,0x85,0x85,
    0x79,0x79,0x79,0x79,0x79,0x79,0x79,0x79,
    0x7f,0x7f,0x7f,0x7f,0x7f,0x7f,0x7f,0x7f
};

static int stx_open(Machine *m, int drive, const char *path) {
    Fdc *f = &m->fdc;
    FILE *in = NULL, *out = NULL;
    uint8_t *buf = NULL;
    long size;
    size_t p;
    int track_count, t, rc = -1;
    int spt = 0, heads = 0, tracks = 0;
    int any_meta = 0, saw_descr = 0, saw_raw = 0, saw_rev0_timing = 0;
    uint32_t fuzzy_needed = 0;   /* mask bytes consumed by fuzzy sectors */
    uint32_t fuzzy_total = 0;    /* mask bytes present in the file */
    uint32_t stx_layout_total = 0; /* decoded temp-image bytes (layout pass) */
    uint32_t raw_total = 0;      /* raw track image bytes present in the file */
    uint32_t timing_words_total = 0; /* rev-2 timing table words in the file */
    uint32_t default_timing_off = 0; /* word offset of the shared rev-0 table */
    int revision = 0;

    in = fopen(path, "rb");
    if (!in) return -1;
    if (fseek(in, 0, SEEK_END) != 0 || (size = ftell(in)) < 0 ||
        fseek(in, 0, SEEK_SET) != 0) goto done;
    if (size < 16 || size > 32 * 1024 * 1024) goto done;
    buf = malloc((size_t)size);
    if (!buf || fread(buf, 1, (size_t)size, in) != (size_t)size) goto done;
    if (memcmp(buf, "RSY\0", 4) != 0) goto done;
    track_count = buf[10];
    if (track_count < 1) goto done;
    revision = buf[11];

    /* pass 1: validate every track record and compute the geometry */
    p = 16;
    for (t = 0; t < track_count; t++) {
        uint32_t rec_size, fuzzy;
        uint16_t sector_count, flags, mfm_size;
        int cyl, side;
        int simple;
        uint16_t s;
        uint32_t max_end = 0, track_timing_words = 0;
        size_t img_hdr = 0;
        uint32_t img_size = 0;
        if (p + 16 > (size_t)size) goto done;
        rec_size = stx_u32(buf + p);
        fuzzy = stx_u32(buf + p + 4);
        sector_count = stx_u16(buf + p + 8);
        flags = stx_u16(buf + p + 10);
        mfm_size = stx_u16(buf + p + 12);
        cyl = buf[p + 14] & 0x7F;
        side = buf[p + 14] >> 7;
        (void)mfm_size;
        if (rec_size < 16 || p + rec_size > (size_t)size) {
            fprintf(stderr, "stx: track record %d: bad record size\n", t);
            goto done;
        }
        if (cyl + 1 > tracks) tracks = cyl + 1;
        if (side + 1 > heads) heads = side + 1;
        /* Hatari STX_BuildTrack: a track with sectors and no descriptor
           block is a simple track (image flags ignored); everything else
           carries the fuzzy mask and the optional raw track image */
        simple = sector_count > 0 && !(flags & STX_TRACK_SECTORS);
        if (!simple) {
            /* validate the fuzzy mask and the optional raw image header
               (sync word + size word precede the image; sector data
               follows the image) */
            size_t track_data = p + 16 + (size_t)sector_count * 16 + fuzzy;
            if (p + 16 + (size_t)sector_count * 16 > p + rec_size) {
                fprintf(stderr, "stx: track %d side %d: descriptors outside record\n",
                        cyl, side);
                goto done;
            }
            if (track_data > p + rec_size) {
                fprintf(stderr, "stx: track %d side %d: fuzzy mask outside record\n",
                        cyl, side);
                goto done;
            }
            fuzzy_total += fuzzy;
            if (flags & STX_TRACK_IMAGE) {
                img_hdr = (flags & STX_TRACK_IMAGE_SYNC) ? 4 : 2;
                if (track_data + img_hdr > p + rec_size) {
                    fprintf(stderr, "stx: track %d side %d: image header outside record\n",
                            cyl, side);
                    goto done;
                }
                img_size = stx_u16(buf + track_data +
                                   ((flags & STX_TRACK_IMAGE_SYNC) ? 2 : 0));
                if (track_data + img_hdr + img_size > p + rec_size) {
                    fprintf(stderr, "stx: track %d side %d: track image outside record\n",
                            cyl, side);
                    goto done;
                }
                raw_total += img_size;
                saw_raw = 1;
            }
            if (flags & STX_TRACK_SECTORS) {
                saw_descr = 1;
                for (s = 0; s < sector_count; s++) {
                const uint8_t *d = buf + p + 16 + s * 16;
                uint8_t sflags = d[14], scode = d[11];
                int snum = d[10];
                if (sflags & STX_SECTOR_RNF) {
                    /* RNF sectors carry no data and their ID fields may
                       be garbage (Hatari skips size/offset checks) */
                    any_meta = 1;
                    if (snum >= 1 && snum <= 32 && snum > spt) spt = snum;
                    continue;
                }
                {
                    /* Hatari: SectorSize = 128 << (ID_Size & 3); high
                       bits of the size code are masked off (warning only
                       there, silent here) */
                    uint32_t ssize = 128u << (scode & 3);
                    uint32_t doff = stx_u32(d);
                    if (doff + ssize > max_end) max_end = doff + ssize;
                    if (sflags & STX_SECTOR_TIMING) track_timing_words += ssize / 16;
                    if (sflags & STX_SECTOR_FUZZY) fuzzy_needed += ssize;
                }
                if (snum < 1 || snum > 32) {
                    fprintf(stderr, "stx: track %d side %d: bad sector number %d\n",
                            cyl, side, snum);
                    goto done;
                }
                if (snum > spt) spt = snum;
                if (sflags & (STX_SECTOR_CRC | STX_SECTOR_DELETED | STX_SECTOR_FUZZY))
                    any_meta = 1;
                }
            }
            if (track_timing_words) {
                /* Hatari: timings live after the sector data
                   (pTrackData + MaxOffsetSectorEnd), or just after the
                   track image when all sector data sits inside it */
                size_t sectors_image = track_data + img_hdr + img_size;
                size_t timing_pos = track_data + max_end;
                if (timing_pos < sectors_image) timing_pos = sectors_image;
                if (revision == 2) {
                    if (timing_pos + 4 + (size_t)track_timing_words * 2 > p + rec_size) {
                        fprintf(stderr, "stx: track %d side %d: timing data outside record\n",
                                cyl, side);
                        goto done;
                    }
                    timing_words_total += track_timing_words;
                } else {
                    saw_rev0_timing = 1; /* fixed default table (Hatari) */
                }
            }
        } else {
            /* simple track: sectorCount x 512 bytes follow the header */
            if (sector_count > 32 ||
                rec_size < 16 + (uint32_t)sector_count * ST_SECTOR) {
                fprintf(stderr, "stx: track %d side %d: bad simple track layout\n",
                        cyl, side);
                goto done;
            }
            if (sector_count > spt) spt = sector_count;
        }
        p += rec_size;
    }
    if (spt < 1 && saw_raw) spt = 1; /* image-only tracks: dummy geometry */
    if (spt < 1 || heads < 1 || tracks < 1) {
        fprintf(stderr, "stx: no decodable sectors\n");
        goto done;
    }
    if (fuzzy_needed > fuzzy_total) {
        fprintf(stderr, "stx: fuzzy mask too short (%u bytes present, %u needed)\n",
                fuzzy_total, fuzzy_needed);
        goto done;
    }

    /* protection metadata + per-track raw image index (host state) */
    {
        uint32_t count = (uint32_t)tracks * (uint32_t)heads * (uint32_t)spt;
        uint32_t tcount = (uint32_t)tracks * (uint32_t)heads;
        uint32_t i;
        if (any_meta || saw_descr) {
            f->stx_meta[drive] = calloc(count, sizeof(StxSectorMeta));
            f->stx_meta_count[drive] = count;
            if (!f->stx_meta[drive]) goto done;
            for (i = 0; i < count; i++) {
                f->stx_meta[drive][i].fuzzy_off = STX_NO_FUZZY;
                f->stx_meta[drive][i].timing_off = STX_NO_TIMING;
            }
        }
        if (fuzzy_total) {
            f->stx_fuzzy[drive] = malloc(fuzzy_total);
            f->stx_fuzzy_size[drive] = fuzzy_total;
            if (!f->stx_fuzzy[drive]) goto done;
        }
        f->stx_raw[drive] = calloc(tcount, sizeof(StxTrackInfo));
        f->stx_raw_count[drive] = tcount;
        if (!f->stx_raw[drive]) goto done;
        for (i = 0; i < tcount; i++)
            f->stx_raw[drive][i].raw_off = STX_RAW_NONE;
        if (raw_total) {
            f->stx_track_blob[drive] = malloc(raw_total);
            f->stx_track_blob_size[drive] = raw_total;
            if (!f->stx_track_blob[drive]) goto done;
        }
        if (timing_words_total || saw_rev0_timing) {
            uint32_t words = timing_words_total + (saw_rev0_timing ? 32 : 0);
            f->stx_timing[drive] = malloc((size_t)words * sizeof(uint16_t));
            f->stx_timing_size[drive] = words;
            if (!f->stx_timing[drive]) goto done;
            if (saw_rev0_timing) {
                default_timing_off = timing_words_total;
                memcpy(f->stx_timing[drive] + default_timing_off,
                       stx_timing_default, sizeof stx_timing_default);
            }
        }
    }

    /* sector-size layout (DEVLOG §27): when any descriptor exists every
     * slot gets an explicit offset+size in the decoded temp image so
     * variable-size sectors pack correctly; slots without a descriptor
     * keep 512-byte zero fill. Without descriptors the fixed .ST formula
     * applies (all simple tracks are 512-byte). */
    {
        uint32_t layout_total = (uint32_t)tracks * (uint32_t)heads *
                                (uint32_t)spt * ST_SECTOR;
        if (f->stx_meta[drive]) {
            uint32_t run = 0, i;
            int s;
            p = 16;
            for (i = 0; i < f->stx_meta_count[drive]; i++)
                f->stx_meta[drive][i].data_size = ST_SECTOR;
            for (t = 0; t < track_count; t++) {
                uint32_t rec_size = stx_u32(buf + p);
                uint16_t sector_count = stx_u16(buf + p + 8);
                uint16_t flags = stx_u16(buf + p + 10);
                int cyl = buf[p + 14] & 0x7F;
                int side = buf[p + 14] >> 7;
                if (flags & STX_TRACK_SECTORS)
                    for (s = 0; s < sector_count; s++) {
                        const uint8_t *d = buf + p + 16 + s * 16;
                        uint32_t idx;
                        if ((d[14] & STX_SECTOR_RNF) || d[10] < 1 || d[10] > spt)
                            continue;
                        idx = ((uint32_t)(cyl * heads + side) * (uint32_t)spt
                               + (uint32_t)(d[10] - 1));
                        if (idx < f->stx_meta_count[drive])
                            f->stx_meta[drive][idx].data_size =
                                (uint16_t)(128u << (d[11] & 3));
                    }
                p += rec_size;
            }
            for (i = 0; i < f->stx_meta_count[drive]; i++) {
                f->stx_meta[drive][i].data_off = run;
                run += f->stx_meta[drive][i].data_size;
            }
            layout_total = run;
        }
        stx_layout_total = layout_total;
    }

    /* pass 2: decode into a tmpfile in absolute .ST layout */
    out = tmpfile();
    if (!out) goto done;
    {
        uint8_t zero[ST_SECTOR] = { 0 };
        long total = (long)stx_layout_total;
        long i;
        for (i = 0; i < total; i += ST_SECTOR) {
            long chunk = total - i < ST_SECTOR ? total - i : ST_SECTOR;
            if (fwrite(zero, 1, (size_t)chunk, out) != (size_t)chunk) goto done;
        }
    }
    {
        uint32_t fuzzy_base = 0;  /* blob offset of this track's mask record */
        uint32_t raw_base = 0;    /* blob offset of this track's raw image */
        uint32_t timing_base = 0; /* word offset of this track's timing table */
        p = 16;
        for (t = 0; t < track_count; t++) {
            uint32_t rec_size = stx_u32(buf + p);
            uint32_t fuzzy = stx_u32(buf + p + 4);
            uint16_t sector_count = stx_u16(buf + p + 8);
            uint16_t flags = stx_u16(buf + p + 10);
            uint16_t mfm_size = stx_u16(buf + p + 12);
            int cyl = buf[p + 14] & 0x7F;
            int side = buf[p + 14] >> 7;
            int simple = sector_count > 0 && !(flags & STX_TRACK_SECTORS);
            uint16_t s;
            uint32_t fuzzy_cur = 0;  /* mask offset within this track */
            uint32_t max_end = 0, track_timing_words = 0;
            size_t img_hdr = 0;
            uint32_t img_size = 0;
            size_t track_data = p + 16 + (size_t)sector_count * 16 + fuzzy;
            size_t data_area = track_data;
            StxTrackInfo *ti = NULL;
            if ((uint32_t)(cyl * heads + side) < f->stx_raw_count[drive])
                ti = &f->stx_raw[drive][cyl * heads + side];
            if (ti) {
                ti->mfm_size = mfm_size;
                ti->is_simple = (uint8_t)simple;
                ti->has_descr = (uint8_t)(!simple && sector_count > 0 &&
                                          (flags & STX_TRACK_SECTORS));
            }
            if (!simple) {
                if (flags & STX_TRACK_IMAGE) {
                    img_hdr = (flags & STX_TRACK_IMAGE_SYNC) ? 4 : 2;
                    img_size = stx_u16(buf + track_data +
                                       ((flags & STX_TRACK_IMAGE_SYNC) ? 2 : 0));
                    if (ti) {
                        ti->raw_off = raw_base;
                        ti->raw_size = (uint16_t)img_size;
                        ti->sync_pos = (flags & STX_TRACK_IMAGE_SYNC)
                                           ? stx_u16(buf + track_data) : 0;
                    }
                    if (f->stx_track_blob[drive] && img_size)
                        memcpy(f->stx_track_blob[drive] + raw_base,
                               buf + track_data + img_hdr, img_size);
                    raw_base += img_size;
                    /* NB: descriptor DataOffsets are relative to
                       track_data (Pasti doc: sector_data_position =
                       track_data_position + dataOffset), so sector data
                       may sit inside or after the image */
                }
                if (f->stx_fuzzy[drive] && fuzzy)
                    memcpy(f->stx_fuzzy[drive] + fuzzy_base,
                           buf + p + 16 + (size_t)sector_count * 16, fuzzy);
                if (flags & STX_TRACK_SECTORS)
                for (s = 0; s < sector_count; s++) {
                    const uint8_t *d = buf + p + 16 + s * 16;
                    uint8_t sflags = d[14];
                    int snum = d[10];
                    StxSectorMeta *meta = NULL;
                    uint32_t off;
                    uint32_t ssize = 128u << (d[11] & 3);
                    uint32_t copy;
                    size_t src;
                    long dest;
                    if (f->stx_meta[drive] && snum >= 1 && snum <= spt) {
                        uint32_t idx = ((uint32_t)(cyl * heads + side) * (uint32_t)spt
                                        + (uint32_t)(snum - 1));
                        if (idx < f->stx_meta_count[drive])
                            meta = &f->stx_meta[drive][idx];
                    }
                    if (meta) {
                        /* ID field as mastered (returned by READ ADDRESS) */
                        meta->id_track = d[8]; meta->id_head = d[9];
                        meta->id_sector = d[10]; meta->id_size = d[11];
                        meta->id_crc = (uint16_t)((d[12] << 8) | d[13]);
                        meta->bit_pos = stx_u16(d + 4);
                        meta->id_valid = 1;
                        meta->read_time = stx_u16(d + 6);
                    }
                    if (sflags & STX_SECTOR_RNF) {
                        /* record not found: no data in the image */
                        if (meta) meta->flags |= STX_SECTOR_RNF;
                        continue;
                    }
                    if (meta) {
                        meta->flags |= (uint8_t)(sflags & (STX_SECTOR_CRC | STX_SECTOR_DELETED));
                        if (sflags & STX_SECTOR_FUZZY) {
                            /* mask consumed SectorSize bytes per fuzzy
                               sector, in descriptor order (Hatari) */
                            meta->flags |= STX_SECTOR_FUZZY;
                            meta->fuzzy_off = fuzzy_base + fuzzy_cur;
                            fuzzy_cur += ssize;
                        }
                    }
                    off = stx_u32(d);
                    if (off + ssize > max_end) max_end = off + ssize;
                    if (sflags & STX_SECTOR_TIMING) track_timing_words += ssize / 16;
                    src = data_area + off;
                    copy = meta ? meta->data_size : ssize;
                    dest = meta ? (long)meta->data_off
                                : ((long)(cyl * heads + side) * spt + (snum - 1)) * ST_SECTOR;
                    if (src + copy > p + rec_size) {
                        fprintf(stderr, "stx: track %d side %d sector %d: data outside record\n",
                                cyl, side, snum);
                        goto done;
                    }
                    if (fseek(out, dest, SEEK_SET) != 0 ||
                        fwrite(buf + src, 1, copy, out) != copy) goto done;
                }
            } else {
                for (s = 0; s < sector_count; s++) {
                    size_t src = p + 16 + (size_t)s * ST_SECTOR;
                    long dest = ((long)(cyl * heads + side) * spt + s) * ST_SECTOR;
                    if (f->stx_meta[drive]) {
                        uint32_t idx = (uint32_t)(cyl * heads + side) *
                                       (uint32_t)spt + (uint32_t)s;
                        if (idx < f->stx_meta_count[drive])
                            dest = (long)f->stx_meta[drive][idx].data_off;
                    }
                    if (fseek(out, dest, SEEK_SET) != 0 ||
                        fwrite(buf + src, 1, ST_SECTOR, out) != ST_SECTOR) goto done;
                }
            }
            if (!simple && track_timing_words) {
                /* timing table location (Hatari): after the sector data,
                   or just after the track image when all sector data
                   sits inside it */
                size_t sectors_image = track_data + img_hdr + img_size;
                size_t timing_pos = track_data + max_end;
                uint32_t tbase, i;
                if (timing_pos < sectors_image) timing_pos = sectors_image;
                if (revision == 2) {
                    tbase = timing_base;
                    for (i = 0; i < track_timing_words; i++)
                        f->stx_timing[drive][timing_base + i] =
                            (uint16_t)((buf[timing_pos + 4 + i * 2] << 8) |
                                       buf[timing_pos + 4 + i * 2 + 1]);
                    timing_base += track_timing_words;
                } else {
                    tbase = default_timing_off; /* shared rev-0 table */
                }
                for (s = 0; s < sector_count; s++) {
                    const uint8_t *d = buf + p + 16 + s * 16;
                    uint8_t sflags = d[14];
                    int snum = d[10];
                    StxSectorMeta *meta = NULL;
                    if ((sflags & STX_SECTOR_RNF) || !(sflags & STX_SECTOR_TIMING))
                        continue;
                    if (f->stx_meta[drive] && snum >= 1 && snum <= spt) {
                        uint32_t idx = ((uint32_t)(cyl * heads + side) * (uint32_t)spt
                                        + (uint32_t)(snum - 1));
                        if (idx < f->stx_meta_count[drive])
                            meta = &f->stx_meta[drive][idx];
                    }
                    if (meta) {
                        meta->timing_off = tbase;
                        tbase += (128u << (d[11] & 3)) / 16;
                    }
                }
            }
            if (!simple) fuzzy_base += fuzzy;
            p += rec_size;
        }
    }
    rc = 0;

done:
    if (in) fclose(in);
    free(buf);
    if (rc != 0) {
        if (out) fclose(out);
        free(f->stx_meta[drive]);   f->stx_meta[drive] = NULL;
        f->stx_meta_count[drive] = 0;
        free(f->stx_fuzzy[drive]);  f->stx_fuzzy[drive] = NULL;
        f->stx_fuzzy_size[drive] = 0;
        free(f->stx_raw[drive]);    f->stx_raw[drive] = NULL;
        f->stx_raw_count[drive] = 0;
        free(f->stx_track_blob[drive]); f->stx_track_blob[drive] = NULL;
        f->stx_track_blob_size[drive] = 0;
        free(f->stx_timing[drive]); f->stx_timing[drive] = NULL;
        f->stx_timing_size[drive] = 0;
        return -1;
    }
    f->img[drive] = out;
    strncpy(f->img_name[drive], path, 511);
    f->img_name[drive][511] = 0;
    f->geom_spt[drive] = spt;
    f->geom_heads[drive] = heads;
    f->geom_tracks[drive] = tracks;
    f->present[drive] = 1;
    f->img_readonly[drive] = 1;
    return 0;
}

int fdc_open_image(Machine *m, int drive, const char *path) {
    Fdc *f = &m->fdc;
    FILE *img;
    uint8_t magic[4];
    size_t n;
    if (drive < 0 || drive > 1) return -1;
    fdc_unload_image(m, drive);
    img = fopen(path, "r+b");
    if (!img) img = fopen(path, "rb");
    if (!img) return -1;
    /* format auto-detect by magic (same convention as other emulators) */
    n = fread(magic, 1, 4, img);
    if (n >= 2 && magic[0] == 0x0E && magic[1] == 0x0F) {
        fclose(img);
        return msa_open(m, drive, path);
    }
    if (n == 4 && memcmp(magic, "RSY\0", 4) == 0) {
        fclose(img);
        return stx_open(m, drive, path);
    }
    rewind(img);
    f->img[drive] = img;
    strncpy(f->img_name[drive], path, 511);
    f->img_name[drive][511] = 0;
    detect_geom(f, drive);
    return 0;
}

int fdc_eject_image(Machine *m, int drive) {
    Fdc *f = &m->fdc;
    if (drive < 0 || drive > 1) return -1;
    fdc_unload_image(m, drive);
    if (f->cur_drive == drive) {
        /* abort any in-progress transfer so the CPU cannot hang on DRQ */
        f->dma_active = 0;
        f->drq = 0;
        f->status &= ~0x01;
        f->pending_cmd = 0;
    }
    return 0;
}

int fdc_open_hd(Machine *m, const char *path) {
    Fdc *f = &m->fdc;
    if (f->hd_img) fclose(f->hd_img);
    f->hd_img = fopen(path, "r+b");
    if (!f->hd_img) f->hd_img = fopen(path, "rb");
    if (!f->hd_img) return -1;
    strncpy(f->hd_name, path, 511);
    return 0;
}

static void fdc_irq(Machine *m, int on) {
    m->fdc.irq = on;
    mfp_set_gpip(m, 5, on ? 1 : 0); /* GPIP5 active */
}

static void fdc_complete_cmd(Machine *m);

/* PSG port A (register 14) low bits, active low (see TOS floppy.c
   convert_drive_and_side): bit0 = side (0 = side 1), bit1 = drive 0
   select, bit2 = drive 1 select. */
void fdc_set_porta(Machine *m, uint8_t porta) {
    Fdc *f = &m->fdc;
    if (!(porta & 0x02)) { f->cur_drive = 0; f->selected = 1; }
    else if (!(porta & 0x04)) { f->cur_drive = 1; f->selected = 1; }
    else f->selected = 0; /* no drive selected */
    f->cur_side = (porta & 0x01) ? 0 : 1;
}

/* A stock ST always has the internal drive A: connected; drive B: exists
   only when media is attached.  A command issued to a drive that is not
   connected never completes (the TOS floppy driver times it out). */
static int fdc_drive_connected(Fdc *f) {
    if (!f->selected) return 0;
    if (f->cur_drive == 0) return 1;
    if (f->cur_drive == 1) return f->present[1];
    return 0;
}

/* WD1772 type-I status: bit2 = TRACK0 (head over track 0), bit4 = seek
   error.  Maintain TRACK0 from the head position after each type-I command. */
static void fdc_type1_done(Machine *m) {
    Fdc *f = &m->fdc;
    if (f->track == 0) f->status |= 0x04;
    else f->status &= ~0x04;
    f->status &= ~0x10; /* clear seek error */
    fdc_complete_cmd(m);
}

static void fdc_complete_cmd(Machine *m) {
    Fdc *f = &m->fdc;
    f->status &= ~0x01; /* not busy */
    dbg_log(m, DBG_EV_FDC_CMD, f->cmd);
    fdc_irq(m, 1);
}

static long sector_offset(Fdc *f, int drive) {
    StxSectorMeta *meta = stx_meta_find(f, drive, f->track, f->cur_side, f->sector);
    long off;
    if (meta && meta->data_size) return (long)meta->data_off;
    off = ((long)f->track * f->geom_heads[drive] + f->cur_side) * f->geom_spt[drive] + (f->sector - 1);
    return off * ST_SECTOR;
}

/* size in bytes of the current sector: the STX descriptor's
 * 128 << (ID_Size & 3) when the drive has an STX layout, else 512 */
static uint32_t fdc_sector_size(Fdc *f, int drive) {
    StxSectorMeta *meta = stx_meta_find(f, drive, f->track, f->cur_side, f->sector);
    if (meta && meta->data_size) return meta->data_size;
    return ST_SECTOR;
}

/* ---- raw track images + READ TRACK / READ ADDRESS (DEVLOG §24) ---- */

/* CRC-16/CCITT-FALSE (poly 0x1021, preset 0xFFFF, MSB-first): the MFM
 * CRC the WD1772 generates over address marks + data (Hatari crc16) */
static uint16_t fdc_crc16_update(uint16_t crc, uint8_t b) {
    int i;
    crc ^= (uint16_t)b << 8;
    for (i = 0; i < 8; i++)
        crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)
                             : (uint16_t)(crc << 1);
    return crc;
}

static StxTrackInfo *stx_raw_find(Fdc *f, int drive, int cyl, int side) {
    uint32_t idx;
    if (!f->stx_raw[drive] || cyl < 0 || side < 0) return NULL;
    idx = (uint32_t)(cyl * f->geom_heads[drive] + side);
    if (idx >= f->stx_raw_count[drive]) return NULL;
    return &f->stx_raw[drive][idx];
}

/* ID field (6 bytes) for a sector: mastered values from the STX
 * descriptor when present, else physical values with a computed CRC */
static void fdc_id_field(Machine *m, int sector, uint8_t id[6]) {
    Fdc *f = &m->fdc;
    StxSectorMeta *meta = stx_meta_find(f, f->cur_drive, f->track, f->cur_side, sector);
    if (meta && meta->id_valid) {
        id[0] = meta->id_track; id[1] = meta->id_head;
        id[2] = meta->id_sector; id[3] = meta->id_size;
        id[4] = (uint8_t)(meta->id_crc >> 8); id[5] = (uint8_t)(meta->id_crc & 0xFF);
    } else {
        uint16_t crc = 0xFFFF;
        int i;
        id[0] = f->track; id[1] = (uint8_t)f->cur_side;
        id[2] = (uint8_t)sector; id[3] = 2; /* 512-byte sectors */
        for (i = 0; i < 3; i++) crc = fdc_crc16_update(crc, 0xA1);
        crc = fdc_crc16_update(crc, 0xFE);
        for (i = 0; i < 4; i++) crc = fdc_crc16_update(crc, id[i]);
        id[4] = (uint8_t)(crc >> 8); id[5] = (uint8_t)(crc & 0xFF);
    }
}

/* bytes in one track revolution: raw image size when present, else the
 * track header's MFMSize (bits for simple tracks), else standard */
static uint32_t fdc_track_size(Machine *m) {
    Fdc *f = &m->fdc;
    StxTrackInfo *ti;
    int d = f->cur_drive;
    if (f->wt_valid[d] && f->wt_track[d] == f->track &&
        f->wt_side[d] == f->cur_side && f->wt_size[d])
        return f->wt_size[d]; /* written track takes precedence */
    ti = stx_raw_find(f, d, f->track, f->cur_side);
    if (ti && ti->raw_off != STX_RAW_NONE && ti->raw_size) return ti->raw_size;
    if (ti && ti->mfm_size) {
        uint32_t sz = ti->is_simple ? (uint32_t)ti->mfm_size / 8 : ti->mfm_size;
        if (sz) return sz;
    }
    return FDC_TRACK_BYTES_STANDARD;
}

/* one byte of the current track at position pos: the raw image when the
 * STX record carries one, else a synthesized standard-layout track
 * (Hatari FDC_ReadTrack_STX): GAP1, then per sector GAP2 + sync + ID
 * field + GAP3a + GAP3b + data mark + data + CRC + GAP4, GAP5 padding */
static uint8_t fdc_track_byte(Machine *m, uint32_t pos) {
    Fdc *f = &m->fdc;
    StxTrackInfo *ti = stx_raw_find(f, f->cur_drive, f->track, f->cur_side);
    uint32_t total = fdc_track_size(m);
    int spt = f->geom_spt[f->cur_drive] ? f->geom_spt[f->cur_drive] : ST_SPT;
    uint32_t p;
    int s;
    {
        int d = f->cur_drive;
        if (f->wt_valid[d] && f->wt_track[d] == f->track &&
            f->wt_side[d] == f->cur_side && pos < f->wt_size[d])
            return f->wt_buf[d][pos]; /* written track takes precedence */
    }
    if (ti && ti->raw_off != STX_RAW_NONE && pos < ti->raw_size)
        return f->stx_track_blob[f->cur_drive][ti->raw_off + pos];
    if (pos >= total || pos < FDC_GAP1) return 0x4E;
    p = FDC_GAP1;
    for (s = 1; s <= spt; s++) {
        uint8_t id[6];
        long off = ((long)f->track * f->geom_heads[f->cur_drive] + f->cur_side) * spt + (s - 1);
        long data_off = off * ST_SECTOR;
        uint32_t ssize = ST_SECTOR;
        StxSectorMeta *meta = stx_meta_find(f, f->cur_drive, f->track, f->cur_side, s);
        if (ti && ti->has_descr) {
            /* synthesize only sectors that actually have a descriptor
             * (Hatari iterates the track's real sectors) */
            if (!meta || !meta->id_valid) continue;
        }
        if (meta && meta->data_size) { /* variable sector size (DEVLOG §27) */
            ssize = meta->data_size;
            data_off = (long)meta->data_off;
        }
        if (p + 102 + ssize >= total) break; /* sector would not fit: pad (Hatari) */
        if (pos < p + FDC_GAP2) return 0x00;
        p += FDC_GAP2;
        if (pos < p + 4) return (pos - p < 3) ? 0xA1 : 0xFE;
        p += 4;
        fdc_id_field(m, s, id);
        if (pos < p + 6) return id[pos - p];
        p += 6;
        if (pos < p + FDC_GAP3A) return 0x4E;
        p += FDC_GAP3A;
        if (pos < p + FDC_GAP3B) return 0x00;
        p += FDC_GAP3B;
        if (pos < p + 4) return (pos - p < 3) ? 0xA1 : 0xFB;
        p += 4;
        if (pos < p + ssize) {
            uint8_t b = 0;
            if (f->img[f->cur_drive] &&
                fseek(f->img[f->cur_drive], data_off + (long)(pos - p), SEEK_SET) == 0)
                if (fread(&b, 1, 1, f->img[f->cur_drive]) != 1) b = 0;
            return b;
        }
        p += ssize;
        if (pos < p + 2) {
            uint16_t crc = 0xFFFF;
            int i;
            for (i = 0; i < 3; i++) crc = fdc_crc16_update(crc, 0xA1);
            crc = fdc_crc16_update(crc, 0xFB);
            for (i = 0; i < (int)ssize; i++) {
                uint8_t b = 0;
                if (f->img[f->cur_drive] &&
                    fseek(f->img[f->cur_drive], data_off + i, SEEK_SET) == 0)
                    if (fread(&b, 1, 1, f->img[f->cur_drive]) != 1) b = 0;
                crc = fdc_crc16_update(crc, b);
            }
            return (pos - p == 0) ? (uint8_t)(crc >> 8) : (uint8_t)(crc & 0xFF);
        }
        p += 2;
        if (pos < p + FDC_GAP4) return 0x4E;
        p += FDC_GAP4;
    }
    return 0x4E; /* GAP5 padding */
}

/* one byte of the READ ADDRESS stream (the 6 ID-field bytes) */
static uint8_t fdc_id_byte(Machine *m, uint32_t i) {
    Fdc *f = &m->fdc;
    uint8_t id[6];
    int next = f->dma_next_sector;
    if (next < 1) {
        /* resumed from a save state: approximate the next ID field from
         * the current rotational position (documented deviation) */
        uint64_t rev = fdc_rev_cycles(m);
        int spt = f->geom_spt[f->cur_drive] ? f->geom_spt[f->cur_drive] : ST_SPT;
        uint64_t slot = rev / (uint64_t)spt;
        next = (int)((m->cycles % rev) / slot) + 1;
        if (next > spt) next = 1;
    }
    fdc_id_field(m, next, id);
    return i < 6 ? id[i] : 0;
}

/* round a / 2^shift to nearest, ties to even (C rint semantics, kept in
 * integer arithmetic so C and Pascal agree bit-for-bit) */
static uint32_t rint_shr(uint32_t a, int shift) {
    uint32_t q = a >> shift;
    uint32_t r = a & ((1u << shift) - 1);
    uint32_t half = 1u << (shift - 1);
    if (r > half) q++;
    else if (r == half) q += (q & 1);
    return q;
}

/* CPU cycles for the gap before byte idx of the current sector read:
 * per-16-byte-block timing table when the descriptor carries one
 * (Hatari: block cycles = word * 32 + 28, distributed over the block
 * with rint rounding), else the whole-sector ReadTime (us), else the
 * standard 32 us/byte */
static uint64_t fdc_sector_byte_delay(Machine *m, uint32_t idx) {
    Fdc *f = &m->fdc;
    StxSectorMeta *meta;
    uint32_t delay_fdc;
    uint64_t cpu;
    uint32_t ssize = fdc_sector_size(f, f->cur_drive);
    if (idx >= ssize) return fdc_byte_cycles(m);
    meta = stx_meta_find(f, f->cur_drive, f->track, f->cur_side, f->sector);
    if (meta && meta->timing_off != STX_NO_TIMING &&
        meta->timing_off + (idx >> 4) < f->stx_timing_size[f->cur_drive]) {
        uint32_t w = idx & 15;
        uint32_t b = (uint32_t)f->stx_timing[f->cur_drive][meta->timing_off + (idx >> 4)]
                         * 32 + 28;
        delay_fdc = rint_shr(b * (w + 1), 4) - rint_shr(b * w, 4);
    } else if (meta && meta->read_time) {
        uint32_t total = (uint32_t)meta->read_time * 8; /* us -> FDC cycles at 8 MHz */
        uint32_t shift = 0;
        while ((1u << shift) < ssize) shift++; /* sizes are powers of two */
        delay_fdc = rint_shr(total * (idx + 1), shift) -
                    rint_shr(total * idx, shift);
    } else {
        return fdc_byte_cycles(m);
    }
    /* FDC cycles at 8 MHz -> CPU cycles (1 FDC cycle = 0.125 us) */
    cpu = (uint64_t)(delay_fdc * 0.125e-6 * fdc_cpu_hz(m) + 0.5);
    return cpu ? cpu : 1;
}

static void fdc_do_write_track(Machine *m) {
    Fdc *f = &m->fdc;
    uint64_t rev, pos, lat;
    uint32_t size;
    int d = f->cur_drive;
    if (!f->img[d]) { f->status |= 0x04; fdc_complete_cmd(m); return; }
    if (!f->stx_raw[d]) {
        /* ST/MSA: write track not supported (Hatari FDC_WriteTrack_ST
         * returns lost-data) */
        f->status |= 0x04;
        fdc_complete_cmd(m);
        return;
    }
    size = fdc_track_size(m);
    free(f->wt_buf[d]);
    f->wt_buf[d] = malloc(size ? size : 1);
    if (!f->wt_buf[d]) { f->status |= 0x04; fdc_complete_cmd(m); return; }
    f->wt_size[d] = size;
    f->wt_track[d] = f->track;
    f->wt_side[d] = f->cur_side;
    f->wt_valid[d] = 0; /* valid only once the transfer completes */
    /* type III: wait for the index pulse, then stream the whole track */
    rev = fdc_rev_cycles(m);
    pos = m->cycles % rev;
    lat = (rev - pos) % rev;
    f->sector_bytes_left = (int)size;
    f->dma_active = 1;
    f->drq = 1;
    f->dma_dir = 1; /* memory -> FDC */
    f->byte_cycle = m->cycles + lat;
}

static void fdc_do_read_track(Machine *m) {
    Fdc *f = &m->fdc;
    uint64_t rev, pos, lat;
    if (!f->img[f->cur_drive]) { f->status |= 0x04; fdc_complete_cmd(m); return; }
    /* type III: wait for the index pulse, then stream the whole track */
    rev = fdc_rev_cycles(m);
    pos = m->cycles % rev;
    lat = (rev - pos) % rev;
    f->sector_bytes_left = (int)fdc_track_size(m);
    f->dma_active = 1;
    f->drq = 1;
    f->dma_dir = 0;
    f->byte_cycle = m->cycles + lat;
}

static void fdc_do_read_address(Machine *m) {
    Fdc *f = &m->fdc;
    uint64_t rev, slot, pos, lat;
    int spt, next;
    StxSectorMeta *meta;
    if (!f->img[f->cur_drive]) { f->status |= 0x04; fdc_complete_cmd(m); return; }
    /* the next ID field to rotate under the head (uniform sector model,
     * like fdc_rot_latency) */
    spt = f->geom_spt[f->cur_drive] ? f->geom_spt[f->cur_drive] : ST_SPT;
    rev = fdc_rev_cycles(m);
    slot = rev / (uint64_t)spt;
    pos = m->cycles % rev;
    next = (int)(pos / slot) + 1;
    if (next > spt) next = 1;
    {
        /* descriptor tracks: the next ID field is the next sector that
         * actually has a descriptor (absent sectors are skipped) */
        StxTrackInfo *ti = stx_raw_find(f, f->cur_drive, f->track, f->cur_side);
        if (ti && ti->has_descr) {
            int guard = 0;
            while (guard++ < spt) {
                meta = stx_meta_find(f, f->cur_drive, f->track, f->cur_side, next);
                if (meta && meta->id_valid) break;
                if (++next > spt) next = 1;
            }
        }
    }
    f->dma_next_sector = next;
    lat = ((uint64_t)(next - 1) * slot + rev - pos) % rev;
    /* Hatari: an ID field with both RNF and CRC set reports a CRC error */
    meta = stx_meta_find(f, f->cur_drive, f->track, f->cur_side, next);
    if (meta && (meta->flags & STX_SECTOR_RNF) && (meta->flags & STX_SECTOR_CRC))
        f->status |= STX_SECTOR_CRC;
    f->sector_bytes_left = 6;
    f->dma_active = 1;
    f->drq = 1;
    f->dma_dir = 0;
    f->byte_cycle = m->cycles + lat;
}

static void fdc_do_read_sector(Machine *m) {
    Fdc *f = &m->fdc;
    StxSectorMeta *meta;
    if (!f->img[f->cur_drive]) { f->status |= 0x04; fdc_complete_cmd(m); return; }
    meta = stx_meta_find(f, f->cur_drive, f->track, f->cur_side, f->sector);
    if (meta && (meta->flags & STX_SECTOR_RNF)) {
        /* record not found: no data transfer, status bit 4 + IRQ */
        f->status |= STX_SECTOR_RNF;
        fdc_complete_cmd(m);
        return;
    }
    {
        /* descriptor tracks: a sector with no descriptor is absent from
         * the image -> RNF (Hatari STX_FindSector fails). Simple tracks
         * and non-STX images keep the zero-fill behavior. */
        StxTrackInfo *ti = stx_raw_find(f, f->cur_drive, f->track, f->cur_side);
        if (ti && ti->has_descr && (!meta || !meta->id_valid)) {
            f->status |= STX_SECTOR_RNF;
            fdc_complete_cmd(m);
            return;
        }
    }
    if (meta)
        f->status |= (uint8_t)(meta->flags & (STX_SECTOR_CRC | STX_SECTOR_DELETED));
    fseek(f->img[f->cur_drive], sector_offset(f, f->cur_drive), SEEK_SET);
    f->sector_bytes_left = (int)fdc_sector_size(f, f->cur_drive);
    f->dma_active = 1;
    f->drq = 1;
    /* first byte after the rotational latency (media present) */
    f->byte_cycle = m->cycles + fdc_rot_latency(m);
    f->dma_dir = 0; /* FDC -> memory */
}

static void fdc_do_write_sector(Machine *m) {
    Fdc *f = &m->fdc;
    if (f->img_readonly[f->cur_drive]) {
        /* MSA image: write-protect error (WD1772 status bit 6) */
        f->status |= 0x40;
        fdc_complete_cmd(m);
        return;
    }
    f->sector_bytes_left = (int)fdc_sector_size(f, f->cur_drive);
    f->dma_active = 1;
    f->drq = 1;
    f->byte_cycle = m->cycles + (f->img[f->cur_drive] ? fdc_rot_latency(m)
                                                      : fdc_byte_cycles(m));
    f->dma_dir = 1; /* memory -> FDC */
}

/* type-I completion deferred by the step rate (+ verify settle): the
 * track register updates immediately (as before), the busy clear and
 * IRQ wait for the head to arrive.  Modeled only with media present;
 * empty drives keep the legacy instant completion. */
static void fdc_schedule_type1(Machine *m, uint64_t tracks) {
    Fdc *f = &m->fdc;
    uint64_t delay = tracks * fdc_step_cycles(m, f->cmd);
    if (f->cmd & 0x04) delay += fdc_ms_cycles(m, FDC_SETTLE_MS); /* v flag */
    f->cmd_done_cycle = m->cycles + delay;
    f->pending_cmd = 2; /* type-I completion pending */
}

static void fdc_command(Machine *m, uint8_t cmd) {
    Fdc *f = &m->fdc;
    f->cmd = cmd;
    /* a new command clears the status error bits (the WD1772 keeps only
       the motor-on bit); busy sets */
    f->status = (uint8_t)((f->status & 0x80) | 0x01);
    f->motor = (cmd & 0x08) ? 1 : f->motor; /* type I: bit3 = motor on (h flag) */
    uint8_t type = cmd & 0xF0;
    switch (cmd & 0xF0) {
        case 0x00: /* restore */
            if (!fdc_drive_connected(f)) break; /* no drive: never completes */
            if (f->img[f->cur_drive]) {
                uint64_t tracks = f->track;
                f->track = 0; f->data = 0;
                fdc_schedule_type1(m, tracks);
            } else {
                f->track = 0; f->data = 0;
                fdc_type1_done(m);
            }
            break;
        case 0x10: /* seek */
            if (!fdc_drive_connected(f)) break;
            if (f->img[f->cur_drive]) {
                uint64_t tracks = (f->data > f->track) ? (uint64_t)(f->data - f->track)
                                                       : (uint64_t)(f->track - f->data);
                f->track = f->data;
                fdc_schedule_type1(m, tracks);
            } else {
                f->track = f->data;
                fdc_type1_done(m);
            }
            break;
        case 0x20: case 0x30: case 0x40: case 0x50: case 0x60: case 0x70: /* step variants */
            if (!fdc_drive_connected(f)) break;
            if (cmd & 0x10) f->track += (cmd & 0x20) ? 1 : -1; /* step in/out */
            if (cmd & 0x40) { if (f->track < 255) f->track++; } /* step in */
            if (cmd & 0x20 && !(cmd & 0x40)) { if (f->track > 0) f->track--; }
            if (f->img[f->cur_drive]) fdc_schedule_type1(m, 1);
            else fdc_type1_done(m);
            break;
        case 0x80: case 0x90: /* read sector */
            fdc_do_read_sector(m);
            f->pending_cmd = 1;
            break;
        case 0xA0: case 0xB0: /* write sector */
            fdc_do_write_sector(m);
            f->pending_cmd = 1;
            break;
        case 0xD0: /* force interrupt */
            f->status &= ~0x01;
            f->dma_active = 0;
            f->pending_cmd = 0; /* aborts a pending type-I completion too */
            fdc_irq(m, (cmd & 0x08) ? 1 : 0);
            if (!(cmd & 0x08)) fdc_irq(m, 0);
            break;
        case 0xC0: /* read address */
            fdc_do_read_address(m);
            f->pending_cmd = 1;
            break;
        case 0xE0: /* read track */
            fdc_do_read_track(m);
            f->pending_cmd = 1;
            break;
        case 0xF0: /* write track */
            fdc_do_write_track(m);
            f->pending_cmd = 1;
            break;
        default:
            fdc_complete_cmd(m);
            break;
    }
    (void)type;
}

void fdc_acsi_exec(Machine *m);

/* DMA/FDC register model, matching the Atari ST hardware as accessed by
   TOS/EmuTOS (see bios/dma.h):
   - 0xFF8606.w (alias 0xFF8602.w): control/select word.
       write: select value — bit1 (0x02) A0, bit2 (0x04) A1, bit3 (0x08)
              1=ACSI 0=floppy, bit4 (0x10) sector-count access,
              bit7 (0x80) floppy DRQ gate, bit8 (0x100) write bit.
       read:  DMA status — bit0 OK, bit1 sector-count-not-zero, bit2 DRQ.
   - 0xFF8604.w (alias 0xFF8600.w): data word — sector count when the
       select word has bit4 set, otherwise the FDC register chosen by
       A1/A0 (0=command/status, 1=track, 2=sector, 3=data), or the ACSI
       device when bit3 is set.
   - 0xFF8609/0xFF860B/0xFF860D (bytes): DMA address high/mid/low.
   - 0xFF860F (byte): mode control (Falcon density) — stored, unused. */
uint16_t fdc_read(Machine *m, uint32_t a) {
    Fdc *f = &m->fdc;
    switch (a) {
    case 0xFF8600:
    case 0xFF8604:
        if (f->dma_mode & 0x10) return f->sector_count;
        if (f->dma_mode & 0x08)
            return f->acsi_buf_len ? f->acsi_buf[f->acsi_buf_pos] : 0;
        switch ((f->dma_mode >> 1) & 3) {
            case 0: return f->status;
            case 1: return f->track;
            case 2: return f->sector;
            default: return f->data;
        }
    case 0xFF8602:
    case 0xFF8606:
        return (uint16_t)(0x0001 | (f->sector_count ? 0x0002 : 0) |
                          (f->drq ? 0x0004 : 0));
    case 0xFF8609: return (f->dma_addr >> 16) & 0xFF;
    case 0xFF860B: return (f->dma_addr >> 8) & 0xFF;
    case 0xFF860D: return f->dma_addr & 0xFF;
    default: return 0xFFFF;
    }
}

void fdc_write(Machine *m, uint32_t a, uint16_t v) {
    Fdc *f = &m->fdc;
    switch (a) {
    case 0xFF8602:
    case 0xFF8606:
        f->dma_mode = v; /* control/select word */
        return;
    case 0xFF8600:
    case 0xFF8604:
        if (f->dma_mode & 0x10) { f->sector_count = v; return; }
        if (f->dma_mode & 0x08) { /* ACSI command byte */
            if (f->acsi_len < 10) f->acsi_cmd[f->acsi_len++] = v & 0xFF;
            if (f->acsi_len == 6) fdc_acsi_exec(m);
            return;
        }
        switch ((f->dma_mode >> 1) & 3) {
            case 0:
                /* type-IV (force interrupt, 0xD0) is accepted even while
                   busy: it aborts the command in progress */
                if (!(f->status & 0x01) || (v & 0xF0) == 0xD0)
                    fdc_command(m, (uint8_t)v);
                break;
            case 1: f->track = v & 0xFF; break;
            case 2: f->sector = v & 0xFF; break;
            case 3: f->data = v & 0xFF; break;
        }
        return;
    case 0xFF8609:
        f->dma_addr = (f->dma_addr & 0x00FFFF) | ((uint32_t)(v & 0xFF) << 16);
        return;
    case 0xFF860B:
        f->dma_addr = (f->dma_addr & 0xFF00FF) | ((uint32_t)(v & 0xFF) << 8);
        return;
    case 0xFF860D:
        f->dma_addr = (f->dma_addr & 0xFFFF00) | (v & 0xFF);
        return;
    default:
        return; /* 0xFF860F modectl and pads: ignored */
    }
}

void fdc_advance(Machine *m, uint64_t cpu_cycles) {
    Fdc *f = &m->fdc;
    uint64_t rev = fdc_rev_cycles(m);
    /* index pulse: once per revolution (300 RPM), free-running phase
     * from reset; the advance covers (cycles-cpu_cycles, cycles] */
    if (rev && m->cycles >= cpu_cycles &&
        (m->cycles / rev) != ((m->cycles - cpu_cycles) / rev))
        dbg_log(m, DBG_EV_FDC_INDEX, (int32_t)(m->cycles / rev));
    /* deferred type-I completion (seek/step/restore with media) */
    if (f->pending_cmd == 2 && m->cycles >= f->cmd_done_cycle) {
        f->pending_cmd = 0;
        fdc_type1_done(m);
    }
    if (!f->dma_active) return; /* fast path: nothing happening */
    while (cpu_cycles-- > 0) fdc_tick(m);
}

void fdc_tick(Machine *m) {
    Fdc *f = &m->fdc;
    if (f->dma_active && m->cycles >= f->byte_cycle) {
        uint64_t delay;
        if ((f->cmd & 0xF0) == 0x80 || (f->cmd & 0xF0) == 0x90)
            /* gap before the next byte of a sector read (variable bit
               rate when the descriptor carries timing info) */
            delay = fdc_sector_byte_delay(m,
                        (uint32_t)(fdc_sector_size(f, f->cur_drive)
                                   - f->sector_bytes_left) + 1);
        else
            delay = fdc_byte_cycles(m); /* 32 us per byte */
        f->byte_cycle = m->cycles + delay;
        if (f->dma_dir == 0) {
            uint8_t b = 0;
            StxSectorMeta *meta;
            switch (f->cmd & 0xF0) {
            case 0xC0: /* read address: 6 ID-field bytes */
                b = fdc_id_byte(m, (uint32_t)(6 - f->sector_bytes_left));
                break;
            case 0xE0: /* read track: raw image or synthesized track */
                b = fdc_track_byte(m, fdc_track_size(m) - (uint32_t)f->sector_bytes_left);
                break;
            default:
                if (f->img[f->cur_drive]) fread(&b, 1, 1, f->img[f->cur_drive]);
                /* fuzzy bits: keep the bits the mask marks stable, randomize
                   the rest (Hatari FDC_ReadSector_STX) */
                meta = stx_meta_find(f, f->cur_drive, f->track, f->cur_side, f->sector);
                if (meta && (meta->flags & STX_SECTOR_FUZZY) &&
                    meta->fuzzy_off != STX_NO_FUZZY) {
                    uint32_t i = (uint32_t)(fdc_sector_size(f, f->cur_drive)
                                            - f->sector_bytes_left);
                    if (meta->fuzzy_off + i < f->stx_fuzzy_size[f->cur_drive]) {
                        uint8_t mask = f->stx_fuzzy[f->cur_drive][meta->fuzzy_off + i];
                        b = (uint8_t)((b & mask) | (stx_fuzzy_rand(m, i) & ~mask));
                    }
                }
                break;
            }
            bus_write8(m, f->dma_addr & 0xFFFFFF, b);
        } else {
            uint8_t b = bus_read8(m, f->dma_addr & 0xFFFFFF);
            if ((f->cmd & 0xF0) == 0xF0) {
                /* write track: store into the save buffer */
                int d = f->cur_drive;
                uint32_t idx = f->wt_size[d] - (uint32_t)f->sector_bytes_left;
                if (f->wt_buf[d] && idx < f->wt_size[d])
                    f->wt_buf[d][idx] = b;
            } else if (f->img[f->cur_drive]) {
                long pos = ftell(f->img[f->cur_drive]);
                fseek(f->img[f->cur_drive], sector_offset(f, f->cur_drive) +
                      (long)(fdc_sector_size(f, f->cur_drive) - f->sector_bytes_left), SEEK_SET);
                fwrite(&b, 1, 1, f->img[f->cur_drive]);
                fseek(f->img[f->cur_drive], pos, SEEK_SET);
                fflush(f->img[f->cur_drive]);
            }
        }
        f->dma_addr++;
        if (--f->sector_bytes_left <= 0) {
            f->dma_active = 0;
            f->drq = 0;
            if (f->sector_count > 0) f->sector_count--;
            if ((f->cmd & 0xC0) == 0x80) f->sector++; /* type II only */
            if ((f->cmd & 0xF0) == 0xF0) f->wt_valid[f->cur_drive] = 1;
            fdc_complete_cmd(m);
            f->pending_cmd = 0;
        }
    }
}

/* ---- ACSI ---- */
void fdc_acsi_exec(Machine *m) {
    Fdc *f = &m->fdc;
    f->acsi_buf_len = 0; f->acsi_buf_pos = 0;
    if (!f->hd_img) { fdc_irq(m, 1); return; }
    uint8_t cmd = f->acsi_cmd[0] & 0x1F;
    uint32_t lba = ((uint32_t)f->acsi_cmd[1] << 16) | ((uint32_t)f->acsi_cmd[2] << 8) | f->acsi_cmd[3];
    uint32_t len = f->acsi_cmd[4];
    switch (cmd) {
        case 0x08: /* READ SECTOR */
        case 0x28: {
            fseek(f->hd_img, (long)lba * 512, SEEK_SET);
            f->acsi_buf_len = fread(f->acsi_buf, 1, sizeof f->acsi_buf, f->hd_img);
            if (len && f->acsi_buf_len == 0) { /* fallthrough read via dma not modeled */ }
            break;
        }
        case 0x0A: case 0x2A: fdc_irq(m, 1); return; /* write: accept */
        case 0x12: { /* INQUIRY */
            memset(f->acsi_buf, 0, 36);
            f->acsi_buf[0] = 0; f->acsi_buf[2] = 0; f->acsi_buf_len = 36;
            memcpy(&f->acsi_buf[8], "VIBE    ", 8);
            memcpy(&f->acsi_buf[16], "ATARI HD        ", 16);
            break;
        }
        case 0x00: f->acsi_buf_len = 0; break; /* TEST UNIT READY */
        case 0x1A: f->acsi_buf_len = 0; break; /* MODE SENSE */
        default: f->acsi_buf_len = 0; break;
    }
    fdc_irq(m, 1);
}
