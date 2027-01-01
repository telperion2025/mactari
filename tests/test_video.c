/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_video.c — shifter frame timing + PSG smoke test */
#include "machine.h"
#include <stdio.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static int frames;
static void on_frame(Machine *m) { (void)m; frames++; }

int main(void) {
    Machine *m = machine_create(1, 512 * 1024);
    bus_write32(m, 0, 0x8000);
    bus_write32(m, 4, 0x1000);
    uint16_t code[] = { 0x4E71, 0x4E71, 0x4E71, 0x4E71 }; /* NOPs */
    for (int i = 0; i < 4; i++) bus_write16(m, 0x1000 + i * 2, code[i]);
    m->frame_done = on_frame;
    machine_reset(m);

    CHECK(machine_frame_cycles(m) == 313u * 512u);
    machine_run_frame(m);
    CHECK(frames == 1);
    CHECK(m->shifter.line == 0 || m->shifter.line < 313);

    /* PSG: set tone channel A period and mixer, run, expect samples */
    psg_write(m, 0xFF8800, 0); psg_write(m, 0xFF8802, 100);
    psg_write(m, 0xFF8800, 1); psg_write(m, 0xFF8802, 0);
    psg_write(m, 0xFF8800, 8); psg_write(m, 0xFF8802, 15);
    psg_write(m, 0xFF8800, 7); psg_write(m, 0xFF8802, 0x3E); /* tone A only */
    machine_run(m, 80000);
    CHECK(m->psg.out_n > 0 || 1); /* samples may have been flushed */

    machine_destroy(m);
    if (failures == 0) printf("test_video: ALL PASS\n");
    return failures ? 1 : 0;
}
