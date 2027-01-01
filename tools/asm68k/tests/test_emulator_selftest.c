/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_emulator_selftest.c — integration: assemble examples/selftest.s
 * with asm68k, run it on the Atari_ST emulator, and verify the
 * milestone-2 instruction self-test: every check ran, zero failures.
 *
 * Run via `make integration` from tools/asm68k.
 */
#include "machine.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#define NUM_CHECKS 37

int main(void) {
    Machine *m = machine_create(1, 1024 * 1024);

    FILE *f = fopen("build/selftest.bin", "rb");
    if (!f) {
        perror("build/selftest.bin — run `make integration` from tools/asm68k");
        return 1;
    }
    size_t n = fread(m->ram, 1, m->ram_size, f);
    fclose(f);
    printf("loaded %zu bytes of assembled code\n", n);
    CHECK(n > 0x1000);

    machine_reset(m);
    CHECK(m->cpu.pc == 0x1000);
    CHECK(m->cpu.ssp == 0x8000);

    /* the self-test is a straight-line program ending in bra.s *;
       100k cycles is far more than enough (well under one frame) */
    machine_run(m, 100000);

    uint32_t checks = bus_read32(m, 0x3000);
    uint32_t errors = bus_read32(m, 0x3004);
    printf("checks=%u errors=%u pc=%06X\n", checks, errors, m->cpu.pc);
    CHECK(checks == NUM_CHECKS);
    CHECK(errors == 0);
    CHECK(!m->cpu.halted);
    /* ended in the spin loop at `done` (bra.s done = branch to self) */
    CHECK(m->cpu.pc >= 0x1000 && m->cpu.pc < 0x2000);

    machine_destroy(m);
    if (failures == 0) printf("test_emulator_selftest: ALL PASS\n");
    return failures ? 1 : 0;
}
