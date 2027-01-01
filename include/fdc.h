/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* fdc.h — WD1772 floppy controller + DMA + ACSI */
#ifndef FDC_H
#define FDC_H
#include <stdint.h>
#include <stdio.h>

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
} Fdc;

struct Machine;
void fdc_reset(struct Machine *m);
void fdc_write(struct Machine *m, uint32_t a, uint16_t v);
uint16_t fdc_read(struct Machine *m, uint32_t a);
void fdc_tick(struct Machine *m);
void fdc_advance(struct Machine *m, uint64_t cpu_cycles); /* bulk */
void fdc_set_porta(struct Machine *m, uint8_t porta); /* PSG port A: drive/side select */
int  fdc_open_image(struct Machine *m, int drive, const char *path);
int  fdc_open_hd(struct Machine *m, const char *path);
/* eject a floppy at runtime (host/disk-UI command): closes the image,
 * clears present, aborts any in-progress DMA on that drive */
int  fdc_eject_image(struct Machine *m, int drive);
void fdc_close(struct Machine *m);

#endif
