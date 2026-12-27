/* fdc.c — WD1772 floppy controller + DMA + ACSI hard disk (functional model) */
#include "machine.h"
#include <string.h>
#include <stdlib.h>

#define ST_SPT 9
#define ST_TRACKS 80
#define ST_SECTOR 512

void fdc_reset(Machine *m) {
    Fdc *f = &m->fdc;
    f->status = 0x00; /* bit0 (busy) clear at reset */
    f->track = 0; f->sector = 1; f->data = 0;
    f->cmd = 0;
    f->irq = 0; f->drq = 0;
    f->cmd_sel = 0;
    f->dma_addr = 0; f->dma_mode = 0; f->sector_count = 0;
    f->dma_active = 0; f->pending_cmd = 0; f->sector_bytes_left = 0;
    f->cur_drive = 0; f->cur_side = 0;
    for (int i = 0; i < 2; i++) { f->geom_spt[i] = ST_SPT; f->geom_heads[i] = 1; f->geom_tracks[i] = ST_TRACKS; }
}

void fdc_close(Machine *m) {
    Fdc *f = &m->fdc;
    for (int i = 0; i < 2; i++) if (f->img[i]) { fclose(f->img[i]); f->img[i] = NULL; f->present[i] = 0; }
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

int fdc_open_image(Machine *m, int drive, const char *path) {
    Fdc *f = &m->fdc;
    if (drive < 0 || drive > 1) return -1;
    if (f->img[drive]) fclose(f->img[drive]);
    f->img[drive] = fopen(path, "r+b");
    if (!f->img[drive]) f->img[drive] = fopen(path, "rb");
    if (!f->img[drive]) return -1;
    strncpy(f->img_name[drive], path, 511);
    detect_geom(f, drive);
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

static void fdc_complete_cmd(Machine *m) {
    Fdc *f = &m->fdc;
    f->status &= ~0x01; /* not busy */
    fdc_irq(m, 1);
}

static long sector_offset(Fdc *f, int drive) {
    long off = ((long)f->track * f->geom_heads[drive] + f->cur_side) * f->geom_spt[drive] + (f->sector - 1);
    return off * ST_SECTOR;
}

static void fdc_do_read_sector(Machine *m) {
    Fdc *f = &m->fdc;
    if (!f->img[f->cur_drive]) { f->status |= 0x04; fdc_complete_cmd(m); return; }
    fseek(f->img[f->cur_drive], sector_offset(f, f->cur_drive), SEEK_SET);
    f->sector_bytes_left = ST_SECTOR;
    f->dma_active = 1;
    f->drq = 1;
    f->byte_cycle = m->cycles + 16;
    f->dma_dir = 0; /* FDC -> memory */
}

static void fdc_do_write_sector(Machine *m) {
    Fdc *f = &m->fdc;
    f->sector_bytes_left = ST_SECTOR;
    f->dma_active = 1;
    f->drq = 1;
    f->byte_cycle = m->cycles + 16;
    f->dma_dir = 1; /* memory -> FDC */
}

static void fdc_command(Machine *m, uint8_t cmd) {
    Fdc *f = &m->fdc;
    f->cmd = cmd;
    f->status |= 0x01; /* busy */
    f->motor = (cmd & 0x08) ? 1 : f->motor; /* type I: bit3 = motor on (h flag) */
    uint8_t type = cmd & 0xF0;
    switch (cmd & 0xF0) {
        case 0x00: /* restore */
            f->track = 0; f->data = 0;
            f->status &= ~0x10;
            f->status |= 0x04; /* track-0 indicator */
            fdc_complete_cmd(m);
            break;
        case 0x10: /* seek */
            f->track = f->data;
            f->status &= ~0x10;
            if (f->track == 0) f->status |= 0x04; else f->status &= ~0x04;
            fdc_complete_cmd(m);
            break;
        case 0x20: case 0x30: case 0x40: case 0x50: case 0x60: case 0x70: /* step variants */
            if (cmd & 0x10) f->track += (cmd & 0x20) ? 1 : -1; /* step in/out */
            if (cmd & 0x40) { if (f->track < 255) f->track++; } /* step in */
            if (cmd & 0x20 && !(cmd & 0x40)) { if (f->track > 0) f->track--; }
            fdc_complete_cmd(m);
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
            fdc_irq(m, (cmd & 0x08) ? 1 : 0);
            if (!(cmd & 0x08)) fdc_irq(m, 0);
            break;
        case 0xC0: /* read address */
            fdc_complete_cmd(m);
            break;
        case 0xE0: /* read track */
        case 0xF0: /* write track */
            fdc_complete_cmd(m);
            break;
        default:
            fdc_complete_cmd(m);
            break;
    }
    (void)type;
}

void fdc_acsi_exec(Machine *m);

/* ST DMA/FDC register model:
 * $FF8604.w write = DMA mode (bit 8 0x100: $FF8606 maps to DMA status,
 *                   bit 7 0x80: $FF8606 maps to ACSI/HDC, else FDC).
 * $FF8606.w write = if FDC selected: bit 7 set -> select register (bits 2:1),
 *                   bit 7 clear -> data write to selected register.
 * $FF8609/0B/0D = DMA address high/mid/low bytes. */
static uint16_t dma_status(Fdc *f) {
    return (f->sector_count == 0 ? 0x01 : 0x00);
}

uint16_t fdc_read(Machine *m, uint32_t a) {
    Fdc *f = &m->fdc;
    if (a == 0xFF8604) return dma_status(f);
    if (a == 0xFF8606) {
        if (f->dma_mode & 0x100) return dma_status(f);
        if (f->dma_mode & 0x80) {
            uint8_t b = f->acsi_buf_len > f->acsi_buf_pos ? f->acsi_buf[f->acsi_buf_pos++] : 0;
            return b;
        }
        switch (f->cmd_sel) {
            case 1: return f->track;
            case 2: return f->sector;
            case 3: return f->data;
            default: return f->status;
        }
    }
    return 0xFFFF;
}

void fdc_write(Machine *m, uint32_t a, uint16_t v) {
    Fdc *f = &m->fdc;
    if (a == 0xFF8604) { f->dma_mode = v & 0x1FF; return; }
    if (a == 0xFF8606) {
        if (f->dma_mode & 0x100) { f->sector_count = v & 0xFF; return; }
        if (f->dma_mode & 0x80) {
            if (f->acsi_len < 10) f->acsi_cmd[f->acsi_len++] = v & 0xFF;
            if (f->acsi_len == 6) fdc_acsi_exec(m);
            return;
        }
        if (v & 0x80) {
            f->cmd_sel = (v >> 1) & 3;
            /* type II/III commands (0x80-0xBF) select reg 0 and are commands */
            if (f->cmd_sel == 0 && !(f->status & 0x01))
                fdc_command(m, (uint8_t)v);
            return;
        }
        switch (f->cmd_sel) {
            case 0:
                if (!(f->status & 0x01)) fdc_command(m, (uint8_t)v);
                break;
            case 1: f->track = v & 0xFF; break;
            case 2: f->sector = v & 0xFF; break;
            case 3: f->data = v & 0xFF; break;
        }
        return;
    }
    if (a == 0xFF8609) f->dma_addr = (f->dma_addr & 0x00FFFF) | ((uint32_t)(v & 0xFF) << 16);
    if (a == 0xFF860B) f->dma_addr = (f->dma_addr & 0xFF00FF) | ((uint32_t)(v & 0xFF) << 8);
    if (a == 0xFF860D) f->dma_addr = (f->dma_addr & 0xFFFF00) | (v & 0xFF);
}

void fdc_advance(Machine *m, uint64_t cpu_cycles) {
    Fdc *f = &m->fdc;
    if (!f->dma_active) return; /* fast path: nothing happening */
    while (cpu_cycles-- > 0) fdc_tick(m);
}

void fdc_tick(Machine *m) {
    Fdc *f = &m->fdc;
    if (f->dma_active && m->cycles >= f->byte_cycle) {
        f->byte_cycle = m->cycles + 8;
        if (f->dma_dir == 0) {
            uint8_t b = 0;
            if (f->img[f->cur_drive]) fread(&b, 1, 1, f->img[f->cur_drive]);
            bus_write8(m, f->dma_addr & 0xFFFFFF, b);
        } else {
            uint8_t b = bus_read8(m, f->dma_addr & 0xFFFFFF);
            if (f->img[f->cur_drive]) {
                long pos = ftell(f->img[f->cur_drive]);
                fseek(f->img[f->cur_drive], sector_offset(f, f->cur_drive) + (ST_SECTOR - f->sector_bytes_left), SEEK_SET);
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
            f->sector++;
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
