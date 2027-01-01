/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* state.c — full machine save states.  See include/state.h for the format. */
#include "state.h"
#include <stdlib.h>
#include <string.h>

#define FB_BYTES (640u * 400u * 4u)
#define U64_NONE 0xFFFFFFFFFFFFFFFFull

typedef struct { uint8_t *buf; size_t cap; size_t len; } SW;
typedef struct { const uint8_t *buf; size_t len; size_t pos; int err; } SR;

static void w_bytes(SW *w, const void *p, size_t n) {
    if (w->buf && w->len + n <= w->cap) memcpy(w->buf + w->len, p, n);
    w->len += n;
}
static void w_u32(SW *w, uint32_t v) {
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    w_bytes(w, b, 4);
}
static void w_u64(SW *w, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (8 * i));
    w_bytes(w, b, 8);
}
static void w_u16(SW *w, uint16_t v) {
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    w_bytes(w, b, 2);
}

static void r_bytes(SR *r, void *p, size_t n) {
    if (r->err || r->pos + n > r->len) { r->err = 1; return; }
    memcpy(p, r->buf + r->pos, n);
    r->pos += n;
}
static uint32_t r_u32(SR *r) {
    uint8_t b[4] = { 0, 0, 0, 0 };
    r_bytes(r, b, 4);
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
static uint64_t r_u64(SR *r) {
    uint8_t b[8] = { 0 };
    r_bytes(r, b, 8);
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)b[i] << (8 * i);
    return v;
}
static uint16_t r_u16(SR *r) {
    uint8_t b[2] = { 0, 0 };
    r_bytes(r, b, 2);
    return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
}

/* ---------- serialize ---------- */

static size_t state_serialize(Machine *m, uint8_t *buf, size_t cap) {
    SW w = { buf, cap, 0 };
    w_bytes(&w, "STST", 4);
    w_u32(&w, STATE_VERSION);

    /* machine */
    w_u64(&w, m->cycles);
    w_u32(&w, m->ram_size);
    w_bytes(&w, m->ram, m->ram_size);
    w_u32(&w, m->rom_size);
    w_u32(&w, m->rom_base);
    w_u32(&w, (uint32_t)m->rom_loaded);
    w_bytes(&w, m->rom, ROM_SIZE);
    w_u32(&w, (uint32_t)m->machine_pal);
    w_u32(&w, (uint32_t)m->low_rom_overlay);
    w_u32(&w, m->st_mmu_config);
    w_u32(&w, (uint32_t)m->bus_error_pending);
    w_u32(&w, m->bus_error_addr);
    w_u32(&w, (uint32_t)m->bus_error_write);
    w_u32(&w, (uint32_t)m->bus_error_size);

    /* cpu (back-pointers re-linked on load) */
    M68k *c = &m->cpu;
    for (int i = 0; i < 8; i++) w_u32(&w, c->d[i]);
    for (int i = 0; i < 8; i++) w_u32(&w, c->a[i]);
    w_u32(&w, c->usp);
    w_u32(&w, c->ssp);
    w_u32(&w, c->pc);
    w_u32(&w, c->insn_pc);
    w_u32(&w, c->sr);
    w_u32(&w, (uint32_t)c->stopped);
    w_u32(&w, (uint32_t)c->halted);
    w_u64(&w, c->cycles);
    w_u32(&w, (uint32_t)c->ipl);

    /* shifter */
    Shifter *s = &m->shifter;
    for (int i = 0; i < 16; i++) w_u16(&w, s->palette[i]);
    w_u32(&w, s->resolution);
    w_u32(&w, s->sync);
    w_u32(&w, s->line_offset);
    w_u32(&w, s->base);
    w_u32(&w, (uint32_t)s->line);
    w_u32(&w, (uint32_t)s->cycle_in_line);
    w_u32(&w, (uint32_t)s->frame);
    w_u32(&w, (uint32_t)s->mono);
    w_u32(&w, (uint32_t)s->de);
    w_u32(&w, (uint32_t)s->hbl);
    w_u32(&w, (uint32_t)s->vbl);
    w_u32(&w, (uint32_t)s->vbl_pending);
    w_bytes(&w, s->fb, FB_BYTES);

    /* mfp */
    Mfp *f = &m->mfp;
    w_bytes(&w, f->reg, 64);
    for (int i = 0; i < 4; i++) w_u16(&w, f->tdr[i]);
    w_u16(&w, f->tcr);
    for (int i = 0; i < 4; i++) w_u32(&w, (uint32_t)f->tcount[i]);
    w_u32(&w, f->gpddr);
    w_u32(&w, f->gpireg);
    w_u32(&w, (uint32_t)f->gpip_state);
    w_u64(&w, f->next_timer_evt);
    w_u32(&w, (uint32_t)f->irq_line);
    {
        uint64_t bits;
        memcpy(&bits, &f->mfp_acc, 8); /* IEEE-754 double, bit-exact */
        w_u64(&w, bits);
    }
    for (int i = 0; i < 4; i++) w_u32(&w, (uint32_t)f->psc[i]);

    /* psg */
    Psg *p = &m->psg;
    w_bytes(&w, p->reg, 16);
    w_u32(&w, (uint32_t)p->selected);
    for (int i = 0; i < 3; i++) w_u32(&w, p->tone_cnt[i]);
    for (int i = 0; i < 3; i++) w_u32(&w, (uint32_t)p->tone_out[i]);
    w_u32(&w, p->noise_cnt);
    w_u32(&w, p->noise_lfsr);
    w_u32(&w, (uint32_t)p->noise_out);
    w_u32(&w, p->env_cnt);
    w_u32(&w, (uint32_t)p->env_shape);
    w_u32(&w, (uint32_t)p->env_pos);
    w_u32(&w, (uint32_t)p->env_holding);
    w_u32(&w, p->env_period);
    w_u32(&w, (uint32_t)p->env_dir);
    w_u64(&w, p->last_tick);
    w_u32(&w, (uint32_t)(uint16_t)p->sample_acc);
    w_u32(&w, (uint32_t)p->samples_since_host);
    for (int i = 0; i < 4096; i++) w_u16(&w, (uint16_t)p->out_buf[i]);
    w_u32(&w, (uint32_t)p->out_n);

    /* fdc: image names + positions first so load can re-open before scalars */
    Fdc *d = &m->fdc;
    for (int i = 0; i < 2; i++) {
        w_bytes(&w, d->img_name[i], 512);
        uint64_t pos = U64_NONE;
        if (d->img[i]) { fflush(d->img[i]); long t = ftell(d->img[i]); if (t >= 0) pos = (uint64_t)t; }
        w_u64(&w, pos);
    }
    w_bytes(&w, d->hd_name, 512);
    {
        uint64_t pos = U64_NONE;
        if (d->hd_img) { fflush(d->hd_img); long t = ftell(d->hd_img); if (t >= 0) pos = (uint64_t)t; }
        w_u64(&w, pos);
    }
    w_u32(&w, d->cmd); w_u32(&w, d->status); w_u32(&w, d->track);
    w_u32(&w, d->sector); w_u32(&w, d->data);
    w_u32(&w, (uint32_t)d->cmd_sel);
    w_u32(&w, (uint32_t)d->motor);
    w_u32(&w, (uint32_t)d->irq);
    w_u32(&w, (uint32_t)d->drq);
    for (int i = 0; i < 2; i++) w_u32(&w, (uint32_t)d->present[i]);
    w_u32(&w, (uint32_t)d->cur_drive);
    w_u32(&w, (uint32_t)d->cur_side);
    w_u32(&w, (uint32_t)d->selected);
    for (int i = 0; i < 2; i++) w_u64(&w, (uint64_t)d->track_pos[i]);
    for (int i = 0; i < 2; i++) w_u32(&w, (uint32_t)d->geom_spt[i]);
    for (int i = 0; i < 2; i++) w_u32(&w, (uint32_t)d->geom_heads[i]);
    for (int i = 0; i < 2; i++) w_u32(&w, (uint32_t)d->geom_tracks[i]);
    w_u32(&w, d->dma_addr);
    w_u32(&w, d->dma_mode);
    w_u32(&w, d->sector_count);
    w_u32(&w, (uint32_t)d->dma_dir);
    w_u32(&w, (uint32_t)d->dma_active);
    w_bytes(&w, d->acsi_cmd, 10);
    w_u32(&w, (uint32_t)d->acsi_len);
    w_u32(&w, (uint32_t)d->acsi_state);
    w_bytes(&w, d->acsi_buf, 1024);
    w_u32(&w, (uint32_t)d->acsi_buf_len);
    w_u32(&w, (uint32_t)d->acsi_buf_pos);
    w_u64(&w, d->cmd_done_cycle);
    w_u32(&w, (uint32_t)d->pending_cmd);
    w_u32(&w, (uint32_t)d->sector_bytes_left);
    w_u64(&w, d->byte_cycle);

    /* ikbd */
    Ikbd *k = &m->ikbd;
    w_u32(&w, k->ctrl);
    w_u32(&w, k->status);
    w_bytes(&w, k->rx_buf, IKBD_BUF);
    w_u32(&w, (uint32_t)k->rx_n);
    w_bytes(&w, k->tx_buf, IKBD_BUF);
    w_u32(&w, (uint32_t)k->tx_n);
    w_u32(&w, (uint32_t)k->irq);
    w_u32(&w, (uint32_t)k->mouse_x);
    w_u32(&w, (uint32_t)k->mouse_y);
    w_u32(&w, (uint32_t)k->mouse_buttons);
    for (int i = 0; i < 2; i++) w_u32(&w, (uint32_t)k->joy[i]);
    for (int i = 0; i < 2; i++) w_u32(&w, (uint32_t)k->joy_buttons[i]);
    w_u32(&w, (uint32_t)k->abs_mode);
    w_u32(&w, (uint32_t)k->abs_x);
    w_u32(&w, (uint32_t)k->abs_y);
    w_u32(&w, (uint32_t)k->abs_max_x);
    w_u32(&w, (uint32_t)k->abs_max_y);
    for (int i = 0; i < 6; i++) w_u32(&w, (uint32_t)k->clock[i]);
    w_bytes(&w, k->pending, 32);
    w_u32(&w, (uint32_t)k->pending_n);
    w_bytes(&w, k->host_keys, 128);
    w_u32(&w, (uint32_t)k->host_keys_n);

    /* blitter */
    Blitter *b = &m->blitter;
    for (int i = 0; i < 16; i++) w_u16(&w, b->halftone[i]);
    w_u32(&w, (uint32_t)(uint16_t)b->src_x_incr);
    w_u32(&w, (uint32_t)(uint16_t)b->src_y_incr);
    w_u32(&w, b->src_addr);
    w_u32(&w, b->endmask_1);
    w_u32(&w, b->endmask_2);
    w_u32(&w, b->endmask_3);
    w_u32(&w, (uint32_t)(uint16_t)b->dst_x_incr);
    w_u32(&w, (uint32_t)(uint16_t)b->dst_y_incr);
    w_u32(&w, b->dst_addr);
    w_u32(&w, b->x_count);
    w_u32(&w, b->y_count);
    w_u32(&w, b->hop);
    w_u32(&w, b->op);
    w_u32(&w, b->status);
    w_u32(&w, b->skew);
    w_u32(&w, (uint32_t)b->done_pulse);

    /* event queue: only NULL callbacks exist today (no sched_add callers);
       a non-NULL callback cannot be mapped to an id, so fail the save */
    w_u32(&w, (uint32_t)m->ev_count);
    for (int i = 0; i < m->ev_count; i++) {
        if (m->ev[i].fn) { w.len = 0; return 0; } /* unsupported: abort */
        w_u64(&w, m->ev[i].cycle);
        w_u32(&w, 0); /* fn id 0 = NULL */
        w_u32(&w, (uint32_t)m->ev[i].data);
    }

    /* usart (v2 tail) */
    w_u32(&w, f->rsr);
    w_u32(&w, f->tsr);
    w_u32(&w, f->rx_data);
    w_u32(&w, (uint32_t)f->rx_full);
    w_u32(&w, (uint32_t)f->tx_pending);
    w_u32(&w, f->tx_data);
    {
        uint64_t bits;
        memcpy(&bits, &f->tx_timer, 8); /* IEEE-754 double, bit-exact */
        w_u64(&w, bits);
    }
    /* usart baud-accurate clocking (v3 tail) */
    w_u32(&w, (uint32_t)f->tx_bitmode);
    w_u32(&w, (uint32_t)f->tx_bits);
    w_u32(&w, (uint32_t)f->tx_bits_needed);
    w_u32(&w, (uint32_t)f->usart_div);
    w_u32(&w, (uint32_t)f->rx_pend);
    w_u32(&w, (uint32_t)f->rx_bits);
    w_u32(&w, (uint32_t)f->rx_bits_needed);
    w_u32(&w, f->rx_pend_data);
    return w.len;
}

size_t machine_state_size(Machine *m) {
    return state_serialize(m, NULL, 0);
}

int machine_state_write(Machine *m, uint8_t *buf, size_t cap) {
    size_t need = state_serialize(m, NULL, 0);
    if (!need || cap < need) return -1;
    return state_serialize(m, buf, cap) == need ? 0 : -1;
}

/* ---------- parse ---------- */

static int state_parse(Machine *m, const uint8_t *buf, size_t len) {
    SR r = { buf, len, 0, 0 };
    uint8_t magic[4];
    uint32_t version;
    r_bytes(&r, magic, 4);
    if (r.err || memcmp(magic, "STST", 4)) return -1;
    version = r_u32(&r);
    if (version != 1 && version != 2 && version != STATE_VERSION) return -1;

    m->cycles = r_u64(&r);
    uint32_t ram_size = r_u32(&r);
    if (ram_size > m->ram_size) return -1; /* target machine too small */
    m->ram_size = ram_size;
    r_bytes(&r, m->ram, ram_size);
    m->rom_size = r_u32(&r);
    m->rom_base = r_u32(&r);
    m->rom_loaded = (int)r_u32(&r);
    r_bytes(&r, m->rom, ROM_SIZE);
    m->machine_pal = (int)r_u32(&r);
    m->low_rom_overlay = (int)r_u32(&r);
    m->st_mmu_config = (uint8_t)r_u32(&r);
    m->bus_error_pending = (int)r_u32(&r);
    m->bus_error_addr = r_u32(&r);
    m->bus_error_write = (int)r_u32(&r);
    m->bus_error_size = (int)r_u32(&r);

    M68k *c = &m->cpu;
    for (int i = 0; i < 8; i++) c->d[i] = r_u32(&r);
    for (int i = 0; i < 8; i++) c->a[i] = r_u32(&r);
    c->usp = r_u32(&r);
    c->ssp = r_u32(&r);
    c->pc = r_u32(&r);
    c->insn_pc = r_u32(&r);
    c->sr = (uint16_t)r_u32(&r);
    c->stopped = (int)r_u32(&r);
    c->halted = (int)r_u32(&r);
    c->cycles = r_u64(&r);
    c->ipl = (int)r_u32(&r);

    Shifter *s = &m->shifter;
    for (int i = 0; i < 16; i++) s->palette[i] = r_u16(&r);
    s->resolution = (uint8_t)r_u32(&r);
    s->sync = (uint16_t)r_u32(&r);
    s->line_offset = (uint8_t)r_u32(&r);
    s->base = r_u32(&r);
    s->line = (int)r_u32(&r);
    s->cycle_in_line = (int)r_u32(&r);
    s->frame = (int)r_u32(&r);
    s->mono = (int)r_u32(&r);
    s->de = (int)r_u32(&r);
    s->hbl = (int)r_u32(&r);
    s->vbl = (int)r_u32(&r);
    s->vbl_pending = (int)r_u32(&r);
    r_bytes(&r, s->fb, FB_BYTES);

    Mfp *f = &m->mfp;
    r_bytes(&r, f->reg, 64);
    for (int i = 0; i < 4; i++) f->tdr[i] = r_u16(&r);
    f->tcr = r_u16(&r);
    for (int i = 0; i < 4; i++) f->tcount[i] = (int)r_u32(&r);
    f->gpddr = (uint8_t)r_u32(&r);
    f->gpireg = (uint8_t)r_u32(&r);
    f->gpip_state = (int)r_u32(&r);
    f->next_timer_evt = r_u64(&r);
    f->irq_line = (int)r_u32(&r);
    {
        uint64_t bits = r_u64(&r);
        memcpy(&f->mfp_acc, &bits, 8);
    }
    for (int i = 0; i < 4; i++) f->psc[i] = (int)r_u32(&r);

    Psg *p = &m->psg;
    r_bytes(&r, p->reg, 16);
    p->selected = (int)r_u32(&r);
    for (int i = 0; i < 3; i++) p->tone_cnt[i] = r_u32(&r);
    for (int i = 0; i < 3; i++) p->tone_out[i] = (int)r_u32(&r);
    p->noise_cnt = r_u32(&r);
    p->noise_lfsr = r_u32(&r);
    p->noise_out = (int)r_u32(&r);
    p->env_cnt = r_u32(&r);
    p->env_shape = (int)r_u32(&r);
    p->env_pos = (int)r_u32(&r);
    p->env_holding = (int)r_u32(&r);
    p->env_period = r_u32(&r);
    p->env_dir = (int)r_u32(&r);
    p->last_tick = r_u64(&r);
    p->sample_acc = (int16_t)(uint16_t)r_u32(&r);
    p->samples_since_host = (int)r_u32(&r);
    for (int i = 0; i < 4096; i++) p->out_buf[i] = (int16_t)r_u16(&r);
    p->out_n = (int)r_u32(&r);

    Fdc *d = &m->fdc;
    char img_name[2][512], hd_name[512];
    uint64_t img_pos[2], hd_pos;
    for (int i = 0; i < 2; i++) { r_bytes(&r, img_name[i], 512); img_pos[i] = r_u64(&r); }
    r_bytes(&r, hd_name, 512);
    hd_pos = r_u64(&r);
    /* re-open images before loading scalars (open detects geometry, which
       the saved scalars then overwrite with the authoritative values) */
    for (int i = 0; i < 2; i++) {
        if (d->img[i]) { fclose(d->img[i]); d->img[i] = NULL; }
        d->present[i] = 0;
        if (img_name[i][0] && img_pos[i] != U64_NONE) {
            if (fdc_open_image(m, i, img_name[i]) == 0 && d->img[i]) {
                fseek(d->img[i], (long)img_pos[i], SEEK_SET);
            } else {
                d->present[i] = 0;
            }
        }
    }
    if (d->hd_img) { fclose(d->hd_img); d->hd_img = NULL; }
    if (hd_name[0] && hd_pos != U64_NONE) {
        if (fdc_open_hd(m, hd_name) == 0 && d->hd_img)
            fseek(d->hd_img, (long)hd_pos, SEEK_SET);
    }
    d->cmd = (uint8_t)r_u32(&r); d->status = (uint8_t)r_u32(&r);
    d->track = (uint8_t)r_u32(&r); d->sector = (uint8_t)r_u32(&r);
    d->data = (uint8_t)r_u32(&r);
    d->cmd_sel = (int)r_u32(&r);
    d->motor = (int)r_u32(&r);
    d->irq = (int)r_u32(&r);
    d->drq = (int)r_u32(&r);
    for (int i = 0; i < 2; i++) d->present[i] = (int)r_u32(&r);
    d->cur_drive = (int)r_u32(&r);
    d->cur_side = (int)r_u32(&r);
    d->selected = (int)r_u32(&r);
    for (int i = 0; i < 2; i++) d->track_pos[i] = (long)r_u64(&r);
    for (int i = 0; i < 2; i++) d->geom_spt[i] = (int)r_u32(&r);
    for (int i = 0; i < 2; i++) d->geom_heads[i] = (int)r_u32(&r);
    for (int i = 0; i < 2; i++) d->geom_tracks[i] = (int)r_u32(&r);
    d->dma_addr = r_u32(&r);
    d->dma_mode = (uint16_t)r_u32(&r);
    d->sector_count = (uint16_t)r_u32(&r);
    d->dma_dir = (int)r_u32(&r);
    d->dma_active = (int)r_u32(&r);
    r_bytes(&r, d->acsi_cmd, 10);
    d->acsi_len = (int)r_u32(&r);
    d->acsi_state = (int)r_u32(&r);
    r_bytes(&r, d->acsi_buf, 1024);
    d->acsi_buf_len = (int)r_u32(&r);
    d->acsi_buf_pos = (int)r_u32(&r);
    d->cmd_done_cycle = r_u64(&r);
    d->pending_cmd = (int)r_u32(&r);
    d->sector_bytes_left = (int)r_u32(&r);
    d->byte_cycle = r_u64(&r);

    Ikbd *k = &m->ikbd;
    k->ctrl = (uint8_t)r_u32(&r);
    k->status = (uint8_t)r_u32(&r);
    r_bytes(&r, k->rx_buf, IKBD_BUF);
    k->rx_n = (int)r_u32(&r);
    r_bytes(&r, k->tx_buf, IKBD_BUF);
    k->tx_n = (int)r_u32(&r);
    k->irq = (int)r_u32(&r);
    k->mouse_x = (int)r_u32(&r);
    k->mouse_y = (int)r_u32(&r);
    k->mouse_buttons = (int)r_u32(&r);
    for (int i = 0; i < 2; i++) k->joy[i] = (int)r_u32(&r);
    for (int i = 0; i < 2; i++) k->joy_buttons[i] = (int)r_u32(&r);
    k->abs_mode = (int)r_u32(&r);
    k->abs_x = (int)r_u32(&r);
    k->abs_y = (int)r_u32(&r);
    k->abs_max_x = (int)r_u32(&r);
    k->abs_max_y = (int)r_u32(&r);
    for (int i = 0; i < 6; i++) k->clock[i] = (int)r_u32(&r);
    r_bytes(&r, k->pending, 32);
    k->pending_n = (int)r_u32(&r);
    r_bytes(&r, k->host_keys, 128);
    k->host_keys_n = (int)r_u32(&r);

    Blitter *b = &m->blitter;
    for (int i = 0; i < 16; i++) b->halftone[i] = r_u16(&r);
    b->src_x_incr = (int16_t)(uint16_t)r_u32(&r);
    b->src_y_incr = (int16_t)(uint16_t)r_u32(&r);
    b->src_addr = r_u32(&r);
    b->endmask_1 = (uint16_t)r_u32(&r);
    b->endmask_2 = (uint16_t)r_u32(&r);
    b->endmask_3 = (uint16_t)r_u32(&r);
    b->dst_x_incr = (int16_t)(uint16_t)r_u32(&r);
    b->dst_y_incr = (int16_t)(uint16_t)r_u32(&r);
    b->dst_addr = r_u32(&r);
    b->x_count = (uint16_t)r_u32(&r);
    b->y_count = (uint16_t)r_u32(&r);
    b->hop = (uint8_t)r_u32(&r);
    b->op = (uint8_t)r_u32(&r);
    b->status = (uint8_t)r_u32(&r);
    b->skew = (uint8_t)r_u32(&r);
    b->done_pulse = (int)r_u32(&r);

    int ev_count = (int)r_u32(&r);
    if (ev_count < 0 || ev_count > 256) return -1;
    m->ev_count = 0;
    for (int i = 0; i < ev_count; i++) {
        uint64_t cycle = r_u64(&r);
        uint32_t fn_id = r_u32(&r);
        uint32_t data = r_u32(&r);
        if (fn_id != 0) return -1; /* no registered event callbacks */
        m->ev[m->ev_count].cycle = cycle;
        m->ev[m->ev_count].fn = NULL;
        m->ev[m->ev_count].data = (int)data;
        m->ev_count++;
    }

    /* usart (v2 tail; v1 files get power-on defaults) */
    if (version >= 2) {
        f->rsr = (uint8_t)r_u32(&r);
        f->tsr = (uint8_t)r_u32(&r);
        f->rx_data = (uint8_t)r_u32(&r);
        f->rx_full = (int)r_u32(&r);
        f->tx_pending = (int)r_u32(&r);
        f->tx_data = (uint8_t)r_u32(&r);
        {
            uint64_t bits = r_u64(&r);
            memcpy(&f->tx_timer, &bits, 8);
        }
    } else {
        f->rsr = 0;
        f->tsr = MFP_TSR_EMPTY;
        f->rx_data = 0;
        f->rx_full = 0;
        f->tx_pending = 0;
        f->tx_data = 0;
        f->tx_timer = 0.0;
    }
    /* usart baud-accurate clocking (v3 tail; older files get defaults) */
    if (version >= 3) {
        f->tx_bitmode = (int)r_u32(&r);
        f->tx_bits = (int)r_u32(&r);
        f->tx_bits_needed = (int)r_u32(&r);
        f->usart_div = (int)r_u32(&r);
        f->rx_pend = (int)r_u32(&r);
        f->rx_bits = (int)r_u32(&r);
        f->rx_bits_needed = (int)r_u32(&r);
        f->rx_pend_data = (uint8_t)r_u32(&r);
    } else {
        f->tx_bitmode = 0;
        f->tx_bits = 0;
        f->tx_bits_needed = 0;
        f->usart_div = 0;
        f->rx_pend = 0;
        f->rx_bits = 0;
        f->rx_bits_needed = 0;
        f->rx_pend_data = 0;
    }

    if (r.err || r.pos != r.len) return -1;
    machine_relink_hooks(m);
    return 0;
}

int machine_state_read(Machine *m, const uint8_t *buf, size_t len) {
    /* transactional: parse into a temporary machine and commit only on
       success, so a malformed state can never half-restore the target */
    Machine *tmp = machine_create(m->machine_pal, m->ram_size);
    if (!tmp) return -1;
    int rc = state_parse(tmp, buf, len);
    if (rc == 0) {
        void (*frame_done)(Machine *) = m->frame_done;
        void (*audio_samples)(Machine *, const int16_t *, int) = m->audio_samples;
        void (*serial_tx)(Machine *, uint8_t) = m->serial_tx;
        FILE *serial_rx_file = m->serial_rx_file;
        uint64_t serial_rx_pos = m->serial_rx_pos;
        double serial_poll_acc = m->serial_poll_acc;
        int serial_loopback = m->serial_loopback;
        FILE *log = m->log;
        int trace = m->trace;
        fdc_close(m);
        free(m->ram);
        *m = *tmp;
        m->frame_done = frame_done;
        m->audio_samples = audio_samples;
        m->serial_tx = serial_tx;
        m->serial_rx_file = serial_rx_file;
        m->serial_rx_pos = serial_rx_pos;
        m->serial_poll_acc = serial_poll_acc;
        m->serial_loopback = serial_loopback;
        m->log = log;
        m->trace = trace;
        free(tmp);
        machine_relink_hooks(m);
    } else {
        machine_destroy(tmp);
    }
    return rc;
}

/* ---------- files + hashes ---------- */

int machine_save_state(Machine *m, const char *path) {
    size_t need = machine_state_size(m);
    if (!need) return -1;
    uint8_t *buf = malloc(need);
    if (!buf) return -1;
    int rc = machine_state_write(m, buf, need);
    if (rc == 0) {
        FILE *f = fopen(path, "wb");
        if (!f) rc = -1;
        else {
            if (fwrite(buf, 1, need, f) != need) rc = -1;
            fclose(f);
        }
    }
    free(buf);
    return rc;
}

int machine_load_state(Machine *m, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return -1; }
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) { fclose(f); return -1; }
    int rc = -1;
    if (fread(buf, 1, (size_t)sz, f) == (size_t)sz)
        rc = machine_state_read(m, buf, (size_t)sz);
    free(buf);
    fclose(f);
    return rc;
}

uint64_t machine_state_hash(Machine *m) {
    size_t need = machine_state_size(m);
    if (!need) return 0;
    uint8_t *buf = malloc(need);
    if (!buf) return 0;
    uint64_t h = 0xcbf29ce484222325ull;
    if (machine_state_write(m, buf, need) == 0) {
        for (size_t i = 0; i < need; i++) {
            h ^= buf[i];
            h *= 0x100000001b3ull;
        }
    } else h = 0;
    free(buf);
    return h;
}

uint64_t machine_fb_hash(Machine *m) {
    uint64_t h = 0xcbf29ce484222325ull;
    const uint8_t *fb = m->shifter.fb;
    for (size_t i = 0; i < FB_BYTES; i++) {
        h ^= fb[i];
        h *= 0x100000001b3ull;
    }
    return h;
}
