/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* machine.c — machine lifecycle, scheduler, run loop */
#include "machine.h"
#include <stdlib.h>
#include <string.h>

/* CPU interrupt acknowledge: MFP supplies the vector for level 6,
   other levels use the autovector */
static int machine_iack(Machine *m, int level) {
    if (level == 6) return mfp_iack(m);
    return 24 + level;
}

Machine *machine_create(int pal, uint32_t ram_size) {
    Machine *m = calloc(1, sizeof(Machine));
    if (ram_size > RAM_MAX) ram_size = RAM_MAX;
    m->ram = calloc(1, ram_size);
    m->ram_size = ram_size;
    m->machine_pal = pal;
    m->low_rom_overlay = 1;
    m->rom_base = 0xFC0000;
    m->rom_size = 0;
    m->log = stderr;
    m->cpu.m = m;
    m->cpu.iack = machine_iack;
    return m;
}

void machine_destroy(Machine *m) {
    if (!m) return;
    fdc_close(m);
    if (m->serial_rx_file) fclose(m->serial_rx_file);
    free(m->ram);
    free(m);
}

/* re-link CPU back-pointers after a state load (they are not serialized) */
void machine_relink_hooks(Machine *m) {
    m->cpu.m = m;
    m->cpu.iack = machine_iack;
}

/* ---------- scheduler ---------- */
void sched_reset(Machine *m) { m->ev_count = 0; }

void sched_add(Machine *m, uint64_t cycle, event_fn fn, int data) {
    if (m->ev_count >= 256) return; /* drop; should not happen */
    m->ev[m->ev_count].cycle = cycle;
    m->ev[m->ev_count].fn = fn;
    m->ev[m->ev_count].data = data;
    m->ev_count++;
}

void sched_run_due(Machine *m) {
    /* simple insertion: run all events with cycle <= now, repeatedly */
    int again = 1;
    while (again) {
        again = 0;
        for (int i = 0; i < m->ev_count; i++) {
            if (m->ev[i].fn && m->ev[i].cycle <= m->cycles) {
                event_fn fn = m->ev[i].fn;
                int data = m->ev[i].data;
                m->ev[i].fn = NULL;
                fn(m, data);
                again = 1;
            }
        }
    }
    /* compact */
    int w = 0;
    for (int i = 0; i < m->ev_count; i++)
        if (m->ev[i].fn) m->ev[w++] = m->ev[i];
    m->ev_count = w;
}

/* ---------- timing constants ---------- */
uint32_t machine_frame_cycles(const Machine *m) {
    /* PAL: 313 lines * 512 cycles = 160256; NTSC: 263*512 = 134656 */
    return shifter_frame_cycles(m);
}

/* ---------- IPL aggregation ---------- */
void machine_update_ipl(Machine *m) {
    int ipl = m->mfp.irq_line;                 /* MFP = level 6 */
    if (m->shifter.vbl_pending && ipl < 4) ipl = 4; /* VBL autovector */
    m68k_set_ipl(&m->cpu, ipl);
}

/* ---------- reset / run ---------- */
void machine_reset(Machine *m) {
    sched_reset(m);
    shifter_reset(m);
    mfp_reset(m);
    psg_reset(m);
    fdc_reset(m);
    ikbd_reset(m);
    blitter_reset(m);
    /* CPU reset reads SSP/PC from RAM 0/4 */
    m68k_reset(&m->cpu, m);
    m->cycles = 0;
}

/* execute exactly one instruction plus the peripheral bulk advance */
void machine_step(Machine *m) {
    uint64_t before = m->cycles;
    m68k_step(&m->cpu);
    uint64_t used = m->cycles - before;
    if (used == 0) used = 4;
    sched_run_due(m);
    /* bulk-advance peripherals once per instruction (not per cycle) */
    shifter_advance(m, used);
    mfp_advance(m, (double)used * MFP_CYCLES_PER_CPU(m));
    psg_advance(m, used);
    fdc_advance(m, used);
    ikbd_advance(m, used);
    blitter_advance(m, used);
}

void machine_run(Machine *m, uint64_t cycles) {
    uint64_t target = m->cycles + cycles;
    while (m->cycles < target) {
        if (m->dbg_bp_count && dbg_is_breakpoint(m, m->cpu.pc)) {
            m->dbg_stop = DBG_STOP_BP;
            dbg_log(m, DBG_EV_BREAKPOINT, (int32_t)m->cpu.pc);
            break;
        }
        machine_step(m);
        if (m->dbg_stop) break;
    }
}

int machine_run_frame(Machine *m) {
    uint64_t start_frame = (uint64_t)m->shifter.frame;
    uint64_t target = m->cycles + machine_frame_cycles(m);
    /* run in chunks but never past the frame boundary, so the last line
       rendered is the final line of this frame (no spill into the next
       frame's border lines) */
    while (m->cycles < target && (uint64_t)m->shifter.frame == start_frame) {
        uint64_t chunk = target - m->cycles;
        if (chunk > 1024) chunk = 1024;
        machine_run(m, chunk);
    }
    return (uint64_t)m->shifter.frame != start_frame;
}
