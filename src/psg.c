/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* psg.c — YM2149 PSG emulation */
#include "machine.h"
#include <string.h>

/* AY-3-8910/YM2149 logarithmic DAC table (normalized) */
static const int32_t ay_vol[16] = {
    0, 248, 348, 474, 648, 890, 1218, 1678, 2298, 3160, 4352, 5984, 8192, 11264, 15472, 21280
};

void psg_reset(Machine *m) {
    Psg *p = &m->psg;
    memset(p, 0, sizeof *p);
    p->noise_lfsr = 0x1FFFF;
    p->out_n = 0;
}

void psg_write(Machine *m, uint32_t a, uint8_t v) {
    Psg *p = &m->psg;
    if (a == 0xFF8800) { p->selected = v & 15; return; }
    if (a == 0xFF8802) {
        int r = p->selected;
        p->reg[r] = v;
        if (r == 13) psg_set_envelope_shape(m, v & 15);
        if (r == 14) fdc_set_porta(m, v); /* port A: floppy drive/side select */
        return;
    }
}

uint8_t psg_read(Machine *m, uint32_t a) {
    Psg *p = &m->psg;
    if (a == 0xFF8800) return (uint8_t)p->selected;
    if (a == 0xFF8801 || a == 0xFF8802) {
        int r = p->selected;
        if (r == 14) {
            /* port A: FDC drive/side select in low bits (active low), joystick high */
            return (uint8_t)(0xF0 | (p->reg[14] & 0x0F));
        }
        if (r == 15) return p->reg[15];
        return p->reg[r];
    }
    return 0xFF;
}

void psg_set_envelope_shape(Machine *m, int shape) {
    Psg *p = &m->psg;
    p->env_shape = shape & 15;
    p->env_pos = 0;
    p->env_holding = 0;
    p->env_dir = ((shape & 4) && !(shape & 8)) ? -1 : 1; /* rough */
    p->env_cnt = 0;
}

static int env_level(Psg *p) {
    int s = p->env_shape;
    int hold = s & 1, alt = s & 2, attack = s & 4, cont = s & 8;
    int pos = p->env_pos;
    int lvl;
    if (!cont) { /* shapes 0-3: decay once then hold 0 */
        lvl = attack ? pos : 15 - pos;
        if (pos >= 16) lvl = 0;
        return lvl;
    }
    if (!hold) {
        lvl = attack ? pos : 15 - pos;
        if (pos >= 16) {
            if (alt) lvl = attack ? 15 : 0; else lvl = attack ? 15 : 0;
            if (alt) { p->env_holding = 1; p->env_pos = 0; p->env_dir = -p->env_dir; }
            else lvl = 0;
            /* emulate: after one cycle, hold or zero */
            p->env_holding = 1;
            return alt ? (attack ? (p->env_dir > 0 ? 15 - 0 : 0) : 0) : 0;
        }
        return lvl;
    }
    /* hold shapes 8-15 */
    lvl = attack ? pos : 15 - pos;
    if (pos >= 16) lvl = alt ? (attack ? 15 : 0) : (attack ? 15 : 0);
    if (pos >= 16) lvl = alt ? (attack ? 0 : 15) : (attack ? 15 : 0);
    return lvl;
}

void psg_advance(Machine *m, uint64_t cpu_cycles) {
    /* PSG clock = CPU/4; bulk-process in chunks */
    Psg *p = &m->psg;
    p->last_tick += cpu_cycles;
    uint64_t ticks = p->last_tick / 4;
    p->last_tick %= 4;
    while (ticks-- > 0) psg_tick(m);
}

void psg_tick(Machine *m) {
    Psg *p = &m->psg;
    /* one PSG clock tick (called at CPU/4) */

    for (int ch = 0; ch < 3; ch++) {
        uint32_t period = ((uint32_t)p->reg[ch * 2 + 1] << 8) | p->reg[ch * 2];
        if (period == 0) period = 1;
        if (++p->tone_cnt[ch] >= period) {
            p->tone_cnt[ch] = 0;
            p->tone_out[ch] ^= 1;
        }
    }
    uint32_t nperiod = ((uint32_t)p->reg[6] & 31);
    if (nperiod == 0) nperiod = 1;
    if (++p->noise_cnt >= nperiod) {
        p->noise_cnt = 0;
        uint32_t bit = (p->noise_lfsr ^ (p->noise_lfsr >> 3)) & 1;
        p->noise_lfsr = (p->noise_lfsr >> 1) | (bit << 16);
        p->noise_out = p->noise_lfsr & 1;
    }
    /* envelope at 1/16 rate of tone? envelope clock = PSG/16 of tone... approximate: use env period */
    uint32_t eperiod = ((uint32_t)p->reg[12] << 8) | p->reg[11];
    if (eperiod == 0) eperiod = 1;
    if (++p->env_cnt >= eperiod) {
        p->env_cnt = 0;
        if (!p->env_holding) {
            p->env_pos += p->env_dir;
            if (p->env_pos > 16) {
                int s = p->env_shape;
                int alt = s & 2, cont = s & 8;
                if (!cont) { p->env_holding = 1; p->env_pos = 16; }
                else if (alt) { p->env_dir = -p->env_dir; p->env_pos = (p->env_dir > 0) ? 0 : 15; }
                else { p->env_holding = 1; p->env_pos = 0; }
            } else if (p->env_pos < 0) { p->env_holding = 1; p->env_pos = 0; }
        }
    }

    /* mix */
    uint8_t mixer = p->reg[7];
    int32_t sum = 0;
    for (int ch = 0; ch < 3; ch++) {
        int tone_dis = (mixer >> ch) & 1;
        int noise_dis = (mixer >> (ch + 3)) & 1;
        int gate = (!tone_dis || p->tone_out[ch]) && (!noise_dis || p->noise_out);
        if (!gate) continue;
        int amp_reg = p->reg[8 + ch];
        int lvl;
        if (amp_reg & 0x10) lvl = env_level(p);
        else lvl = amp_reg & 15;
        sum += ay_vol[lvl];
    }
    /* channel A left, C right, B both */
    int16_t sample = (int16_t)(sum / 2);
    if (p->out_n < 4096) p->out_buf[p->out_n++] = sample;
    if (p->out_n >= 2048 && m->audio_samples) {
        m->audio_samples(m, p->out_buf, p->out_n);
        p->out_n = 0;
    }
}
