/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* psg.h — YM2149 */
#ifndef PSG_H
#define PSG_H
#include <stdint.h>

typedef struct Psg {
    uint8_t reg[16];
    int    selected;
    /* tone generators */
    uint32_t tone_cnt[3];
    int      tone_out[3];
    uint32_t noise_cnt;
    uint32_t noise_lfsr;
    int      noise_out;
    uint32_t env_cnt;
    int      env_shape;
    int      env_pos;
    int      env_holding;
    uint32_t env_period;
    int      env_dir; /* for shapes 0-3/8-15 handled via shape table */
    /* clocking: PSG clock = 2 MHz, updated every 16 master... we tick at CPU cycles */
    uint64_t last_tick;
    int16_t  sample_acc;
    int      samples_since_host;
    int16_t  out_buf[4096];
    int      out_n;
} Psg;

struct Machine;
void psg_reset(struct Machine *m);
void psg_write(struct Machine *m, uint32_t a, uint8_t v);
uint8_t psg_read(struct Machine *m, uint32_t a);
void psg_tick(struct Machine *m);
void psg_advance(struct Machine *m, uint64_t cpu_cycles); /* bulk */
void psg_set_envelope_shape(struct Machine *m, int shape);

#endif
