/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* fdc.h — WD1772 floppy controller + DMA + ACSI */
#ifndef FDC_H
#define FDC_H
#include <stdint.h>
#include <stdio.h>

/* STX (Pasti) sector descriptor flags — bits 3/4/5 map directly onto
 * WD1772 status register bits (CRC error / record not found / deleted
 * data mark); bits 0 and 7 are format-only (timing record, fuzzy). */
#define STX_SECTOR_TIMING   0x01
#define STX_SECTOR_CRC      0x08
#define STX_SECTOR_RNF      0x10
#define STX_SECTOR_DELETED  0x20
#define STX_SECTOR_FUZZY    0x80
#define STX_NO_FUZZY        0xFFFFFFFFu
#define STX_NO_TIMING       0xFFFFFFFFu

/* STX track-record flags (header word at offset 10) */
#define STX_TRACK_SECTORS   0x01   /* sector descriptor block present */
#define STX_TRACK_IMAGE     0x40   /* raw MFM track image present */
#define STX_TRACK_IMAGE_SYNC 0x80  /* image preceded by a sync-position word */
#define STX_RAW_NONE        0xFFFFFFFFu

/* Per-sector protection metadata for STX images (host state: rebuilt
 * from img_name on state load, NOT serialized — no format change). */
typedef struct StxSectorMeta {
    uint8_t  flags;      /* STX_SECTOR_* bits */
    uint32_t fuzzy_off;  /* byte offset into Fdc.stx_fuzzy[], or STX_NO_FUZZY */
    /* ID field as mastered in the descriptor (READ ADDRESS returns these,
     * which may deliberately disagree with the physical location) */
    uint8_t  id_track, id_head, id_sector, id_size;
    uint16_t id_crc;     /* big-endian in the file */
    uint16_t bit_pos;    /* ID field bit position within the track */
    uint8_t  id_valid;   /* 1 when a descriptor carried this sector */
    /* variable bit rate (DEVLOG §25): whole-sector read time in us
     * (0 = standard 32 us/byte) and word offset into Fdc.stx_timing []
     * for the per-16-byte-block timing table, or STX_NO_TIMING */
    uint16_t read_time;
    uint32_t timing_off;
    /* variable sector sizes (DEVLOG §27): byte offset and length of this
     * slot's data in the decoded temp image. data_size = 128 << (id_size
     * & 3) for descriptor sectors, 512 for slots without one; 0 when the
     * drive has no STX layout (fixed .ST formula applies) */
    uint32_t data_off;
    uint16_t data_size;
} StxSectorMeta;

/* Per-track STX info (host state, indexed cyl*geom_heads + side) */
typedef struct StxTrackInfo {
    uint32_t raw_off;   /* raw image offset into Fdc.stx_track_blob, or STX_RAW_NONE */
    uint16_t raw_size;  /* raw image bytes */
    uint16_t sync_pos;  /* sync word position (STX_TRACK_IMAGE_SYNC), else 0 */
    uint16_t mfm_size;  /* track header MFMSize (bits for simple tracks) */
    uint8_t  is_simple; /* track record without a descriptor block */
    uint8_t  has_descr; /* track carries a sector descriptor block: sectors
                          without a descriptor are absent -> RNF on reads */
} StxTrackInfo;

typedef struct Fdc {
    /* WD1772 state */
    uint8_t cmd, status, track, sector, data;
    int cmd_sel;             /* selected FDC register via A1 */
    int motor;
    int irq;
    int drq;
    /* disk image */
    FILE *img[2];
    char  img_name[2][512];
    int   present[2];
    int   img_readonly[2]; /* 1 = MSA-decoded temp image: writes get write-protect error
                             (recomputed by fdc_open_image, e.g. on state load) */
    int   cur_drive;
    int   cur_side;
    int   selected;      /* a drive is currently selected via PSG port A */
    long  track_pos[2]; /* byte offset of track 0 per side */
    int   geom_spt[2];  /* sectors per track */
    int   geom_heads[2];
    int   geom_tracks[2];
    /* DMA */
    uint32_t dma_addr;
    uint16_t dma_mode;
    uint16_t sector_count;
    int      dma_dir;   /* 0 = FDC->mem, 1 = mem->FDC */
    int      dma_active;
    /* ACSI */
    FILE *hd_img;
    char  hd_name[512];
    uint8_t acsi_cmd[10];
    int    acsi_len;
    int    acsi_state;
    uint8_t acsi_buf[1024];
    int    acsi_buf_len;
    int    acsi_buf_pos;
    /* timing */
    uint64_t cmd_done_cycle;
    int      pending_cmd;
    int      sector_bytes_left;
    uint64_t byte_cycle;
    /* STX protection metadata per drive (NULL for plain images);
     * indexed ((cyl*geom_heads + side)*geom_spt + sector-1) */
    StxSectorMeta *stx_meta[2];
    uint32_t       stx_meta_count[2];
    uint8_t       *stx_fuzzy[2];      /* fuzzy mask blob */
    uint32_t       stx_fuzzy_size[2];
    StxTrackInfo  *stx_raw[2];        /* per-track raw image index */
    uint32_t       stx_raw_count[2];
    uint8_t       *stx_track_blob[2]; /* raw MFM track images */
    uint32_t       stx_track_blob_size[2];
    uint16_t      *stx_timing[2];     /* per-16-byte-block timing tables (host endian) */
    uint32_t       stx_timing_size[2];/* in words */
    int            dma_next_sector;   /* READ ADDRESS: ID field being streamed */
    /* WRITE TRACK save buffer (host state, Hatari STX save-track semantics:
     * written raw track bytes, served back by READ TRACK; NOT serialized) */
    uint8_t       *wt_buf[2];
    uint32_t       wt_size[2];
    int            wt_track[2];
    int            wt_side[2];
    int            wt_valid[2];
} Fdc;

#define ST_SECTOR_SIZE 512

/* ---- precise timing model (DEVLOG §20) ----
 * WD1772 at 250 kbit/s: one byte every 32 us (256.67 cycles at the PAL
 * 8.02105 MHz clock, 257.73 at NTSC) — rounded to whole cycles per
 * machine.  Disk rotation: 300 RPM = 200 ms per revolution (index pulse
 * once per rev, free-running phase from reset).  Type-I step rates per
 * the TOS seekrate encoding (atari-wiki, cross-checked against the
 * WD1772 command encoding): cmd bits 0-1 -> {6, 12, 2, 3} ms per track;
 * +15 ms head settle when the verify flag (bit 2) is set; +15 ms before
 * execution when the E flag (bit 4) is set on type II/III commands
 * (ST-specific WD1772 datasheet, info-coach WD1772-JLG.pdf).
 * Delays that depend on the disk (rotational latency, seek time) are
 * modeled only when media is present; with no media, commands keep the
 * legacy instant behavior (documented stub simplification). */
#define FDC_BYTE_US        32.0    /* 250 kbit/s / 8 bits */
#define FDC_REV_MS         200.0   /* 300 RPM */
#define FDC_SETTLE_MS      15.0    /* verify-flag head settle / E-flag delay */
#define FDC_ID_LEAD_BYTES  40      /* ID field + data mark before first DRQ */

/* standard track layout used to synthesize a track for READ TRACK when
 * the image has no raw track dump (Hatari FDC_TRACK_LAYOUT_STANDARD_*) */
#define FDC_TRACK_BYTES_STANDARD 6268
#define FDC_GAP1  60              /* 0x4E track pre-gap */
#define FDC_GAP2  12              /* 0x00 sector ID pre-gap */
#define FDC_GAP3A 22              /* 0x4E sector ID post-gap */
#define FDC_GAP3B 12              /* 0x00 sector data pre-gap */
#define FDC_GAP4  40              /* 0x4E sector data post-gap */

struct Machine;
void fdc_reset(struct Machine *m);
void fdc_write(struct Machine *m, uint32_t a, uint16_t v);
uint16_t fdc_read(struct Machine *m, uint32_t a);
void fdc_tick(struct Machine *m);
void fdc_advance(struct Machine *m, uint64_t cpu_cycles); /* bulk */
void fdc_set_porta(struct Machine *m, uint8_t porta); /* PSG port A: drive/side select */
int  fdc_open_image(struct Machine *m, int drive, const char *path);
/* Close any image on a drive and free its STX protection metadata. */
void fdc_unload_image(struct Machine *m, int drive);
int  fdc_open_hd(struct Machine *m, const char *path);
/* eject a floppy at runtime (host/disk-UI command): closes the image,
 * clears present, aborts any in-progress DMA on that drive */
int  fdc_eject_image(struct Machine *m, int drive);
void fdc_close(struct Machine *m);

#endif
