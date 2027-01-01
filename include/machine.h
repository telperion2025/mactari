/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* machine.h — central machine state for the Atari ST emulator */
#ifndef MACHINE_H
#define MACHINE_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

#define RAM_MAX   (4u * 1024u * 1024u)
#define ROM_SIZE  (256u * 1024u)
#define FB_WIDTH  640
#define FB_HEIGHT 400

typedef struct Machine Machine;

/* ---- bus interface (implemented in bus.c) ---- */
uint8_t  bus_read8 (Machine *m, uint32_t addr);
uint16_t bus_read16(Machine *m, uint32_t addr);
uint32_t bus_read32(Machine *m, uint32_t addr);
void bus_write8 (Machine *m, uint32_t addr, uint8_t v);
void bus_write16(Machine *m, uint32_t addr, uint16_t v);
void bus_write32(Machine *m, uint32_t addr, uint32_t v);

/* ---- I/O page (io.c) ---- */
uint8_t  io_read8(Machine *m, uint32_t addr);
uint16_t io_read16(Machine *m, uint32_t addr);
void io_write8(Machine *m, uint32_t addr, uint8_t v);
void io_write16(Machine *m, uint32_t addr, uint16_t v);

/* ---- scheduler: events keyed in CPU cycles ---- */
typedef void (*event_fn)(Machine *m, int data);
void sched_reset(Machine *m);
void sched_add(Machine *m, uint64_t cycle, event_fn fn, int data);
void sched_run_due(Machine *m); /* run events due at m->cycles */

/* ---- devices ---- */
#include "m68k.h"
#include "shifter.h"
#include "mfp.h"
#include "psg.h"
#include "fdc.h"
#include "ikbd.h"
#include "blitter.h"

struct Machine {
    uint64_t cycles;          /* total CPU cycles elapsed */
    uint8_t *ram;             /* RAM_MAX bytes */
    uint32_t ram_size;
    uint8_t  rom[ROM_SIZE];   /* TOS image */
    uint32_t rom_size;        /* actual image size */
    uint32_t rom_base;        /* 0xFC0000 (192K) or 0xE00000 (256K) */
    int      rom_loaded;
    int      machine_pal;     /* 1 = PAL 50Hz, 0 = NTSC 60Hz */
    int      machine_mono;    /* 1 = mono monitor attached (71 Hz high-res
                                 video mode; host config, applied at reset —
                                 runtime state lives in shifter.mono/GPIP7
                                 which ARE serialized) */
    int      low_rom_overlay; /* 1 until first write to 0x000000-0x000007 */
    uint8_t  st_mmu_config;   /* ST MMU memory config register at 0xFF8001 */

    M68k     cpu;
    Shifter  shifter;
    Mfp      mfp;
    Psg      psg;
    Fdc      fdc;
    Ikbd     ikbd;
    Blitter  blitter;

    /* event queue */
    struct { uint64_t cycle; event_fn fn; int data; } ev[256];
    int ev_count;

    /* host hooks */
    void (*frame_done)(Machine *m);     /* called at end of video frame */
    void (*audio_samples)(Machine *m, const int16_t *buf, int n);
    /* RS-232 host bridge (host state; NOT part of save states) */
    void (*serial_tx)(Machine *m, uint8_t byte); /* ST -> host, per tx byte */
    FILE *serial_rx_file;     /* host -> ST: polled for appended bytes */
    uint64_t serial_rx_pos;   /* read offset within serial_rx_file */
    double serial_poll_acc;   /* MFP-clock accumulator for rx file polling */
    int serial_loopback;      /* 1 = tx bytes loop back into the receiver */
    FILE *log;
    int trace;

    /* bus error state: set by the bus layer on unmapped access, raised by
       the CPU at the next instruction boundary (68000 vector 2) */
    int      bus_error_pending;
    uint32_t bus_error_addr;
    int      bus_error_write;
    int      bus_error_size;

    /* ---- debugger support (host state; NOT part of save states) ---- */
#define DBG_MAX_BP   16
#define DBG_LOG_N    256
#define DBG_STOP_BP        1   /* address breakpoint hit */
#define DBG_STOP_EXCEPTION 2   /* exception breakpoint hit */
    uint32_t dbg_bp[DBG_MAX_BP];
    int      dbg_bp_count;
    int      dbg_break_exception;
    int      dbg_stop;         /* 0 = running, else DBG_STOP_* reason */
    /* cycle-stamped event log (ring buffer) */
    uint64_t dbg_log_cycle[DBG_LOG_N];
    uint16_t dbg_log_type[DBG_LOG_N];
    int32_t  dbg_log_data[DBG_LOG_N];
    int      dbg_log_head;     /* next write position */
    int      dbg_log_count;    /* valid entries (<= DBG_LOG_N) */
    int      dbg_log_enabled;
};

/* ---- debugger API (src/debug.c) ---- */
/* event types for the cycle-stamped log */
enum {
    DBG_EV_VBL = 1, DBG_EV_HBL, DBG_EV_MFP_TIMER, DBG_EV_FDC_CMD,
    DBG_EV_EXCEPTION, DBG_EV_BUS_ERROR, DBG_EV_BREAKPOINT, DBG_EV_IKBD_IRQ,
    DBG_EV_FDC_INDEX
};
void dbg_log(Machine *m, int type, int32_t data);
int  dbg_add_breakpoint(Machine *m, uint32_t addr); /* 0 ok, -1 full/dup */
void dbg_clear_breakpoints(Machine *m);
int  dbg_is_breakpoint(const Machine *m, uint32_t addr);
/* symbol table (host-side): "ADDR NAME" lines, e.g. from asm68k --sym */
int  dbg_sym_load(Machine *m, const char *path);
/* nearest symbol at or below addr; returns name or NULL, sets *offset */
const char *dbg_sym_nearest(Machine *m, uint32_t addr, uint32_t *offset);
/* scriptable headless debugger REPL on stdin (src/debug.c) */
void dbg_repl(Machine *m);
/* execute exactly one instruction + peripheral advance */
void machine_step(Machine *m);

Machine *machine_create(int pal, uint32_t ram_size);
void     machine_destroy(Machine *m);
void     machine_relink_hooks(Machine *m); /* re-link cpu.m/iack after state load */
void     machine_reset(Machine *m);
/* run until at least `cycles` CPU cycles have elapsed */
void     machine_run(Machine *m, uint64_t cycles);
/* run one video frame worth of cycles */
int      machine_run_frame(Machine *m);

uint32_t machine_frame_cycles(const Machine *m); /* CPU cycles per frame */
void machine_update_ipl(Machine *m); /* recompute IPL lines from all sources */

#endif
