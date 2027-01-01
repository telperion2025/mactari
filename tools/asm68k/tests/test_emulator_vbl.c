/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_emulator_vbl.c — integration: run the asm68k-assembled
 * vbl_count.bin on the Atari_ST emulator and verify VBL interrupts:
 * counter increments once per frame, RTE balances the stack (SSP),
 * and STOP is exited when the interrupt is taken.
 *
 * Run via `make integration` from tools/asm68k.
 */
#include "machine.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static int frames;
static void on_frame(Machine *m) { (void)m; frames++; }

int main(void) {
    Machine *m = machine_create(1, 1024 * 1024);
    m->frame_done = on_frame;

    FILE *f = fopen("build/vbl_count.bin", "rb");
    if (!f) {
        perror("build/vbl_count.bin — run `make integration` from tools/asm68k");
        return 1;
    }
    size_t n = fread(m->ram, 1, m->ram_size, f);
    fclose(f);
    printf("loaded %zu bytes of assembled code\n", n);
    CHECK(n == 0x2006);

    machine_reset(m);
    CHECK(m->cpu.pc == 0x1000);
    CHECK(m->cpu.ssp == 0x8000);

    for (int i = 0; i < 3; i++) machine_run_frame(m);
    machine_run(m, 4096); /* let any in-flight interrupt complete */

    CHECK(frames == 3);

    uint32_t vbl_count = bus_read32(m, 0x3000);
    printf("vbl_count=%u frames=%d pc=%06X ssp=%06X sr=%04X stopped=%d\n",
           vbl_count, frames, m->cpu.pc, m->cpu.ssp, m->cpu.sr, m->cpu.stopped);
    CHECK(vbl_count == 3);            /* one VBL per frame */
    CHECK(m->cpu.ssp == 0x8000);      /* interrupt frame (32-bit PC) balanced by RTE */
    CHECK(m->cpu.pc >= 0x1000 && m->cpu.pc < 0x1006); /* in the spin/STOP loop */
    CHECK(!m->cpu.halted);

    machine_destroy(m);
    if (failures == 0) printf("test_emulator_vbl: ALL PASS\n");
    return failures ? 1 : 0;
}
