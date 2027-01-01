/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_emulator.c — integration: run the asm68k-assembled vbl_demo.bin
 * on the Atari_ST emulator and verify the resulting machine state.
 *
 * Built and run by `make integration` from tools/asm68k; links against
 * the emulator's object files like the emulator's own tests do.
 *
 * The demo runs at the reset IPL (7), so no interrupts fire and every
 * assertion below is deterministic.
 *
 * Framebuffer mapping in the emulator (PAL, low res):
 *   visible lines 63..262  -> fb rows 0..199  (screen rows 0..199)
 *   border lines 0..62     -> fb rows 0..62   (overwritten later in the
 *                                           frame by visible lines)
 *   border lines 263..312  -> fb rows 263..312
 *   fb rows 200..262, 313..399 are never written (stay black)
 */
#include "machine.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static int frames;
static void on_frame(Machine *m) { (void)m; frames++; }

static void check_pixel(Machine *m, int row, int col,
                        int r, int g, int b, const char *what) {
    uint8_t *p = &m->shifter.fb[(row * FB_WIDTH + col) * 4];
    if (p[0] != r || p[1] != g || p[2] != b) {
        printf("FAIL pixel %s (%d,%d): got %02X%02X%02X, expected %02X%02X%02X\n",
               what, row, col, p[0], p[1], p[2], r, g, b);
        failures++;
    }
}

int main(void) {
    Machine *m = machine_create(1, 1024 * 1024);
    m->frame_done = on_frame;

    FILE *f = fopen("build/vbl_demo.bin", "rb");
    if (!f) {
        perror("build/vbl_demo.bin — run `make integration` from tools/asm68k");
        return 1;
    }
    size_t n = fread(m->ram, 1, m->ram_size, f);
    fclose(f);
    printf("loaded %zu bytes of assembled code\n", n);
    CHECK(n == 0x1040);

    machine_reset(m);
    CHECK(m->cpu.pc == 0x1000);   /* reset PC from the assembled vector */
    CHECK(m->cpu.ssp == 0x8000);  /* reset SSP from the assembled vector */

    for (int i = 0; i < 3; i++) machine_run_frame(m);
    CHECK(frames == 3);

    /* screen buffer: rows 0..24 filled by the assembled dbra loop */
    CHECK(bus_read32(m, 0x10000) == 0x11111111);          /* row 0 */
    CHECK(bus_read32(m, 0x10000 + 24 * 160) == 0x11111111); /* row 24 */
    CHECK(bus_read32(m, 0x10000 + 25 * 160) == 0);          /* row 25 untouched */

    /* video registers written by the assembled code */
    CHECK(m->shifter.base == 0x10000);
    CHECK(m->shifter.palette[0] == 0x000F); /* blue */
    CHECK(m->shifter.palette[1] == 0x0F00); /* red */

    /* rendered framebuffer */
    check_pixel(m, 10, 100, 255, 0, 0, "filled screen row 10");
    check_pixel(m, 24, 100, 255, 0, 0, "filled screen row 24");
    check_pixel(m, 25, 100, 0, 0, 255, "unfilled screen row 25 (palette 0)");
    check_pixel(m, 70, 100, 0, 0, 255, "unfilled screen row 70");
    check_pixel(m, 70, 400, 0, 0, 255, "right border");
    check_pixel(m, 300, 100, 0, 0, 255, "bottom border line 300");
    check_pixel(m, 250, 100, 0, 0, 0, "never-rendered row 250");

    /* CPU is alive in the spin loop, not crashed */
    CHECK(m->cpu.pc >= 0x1000 && m->cpu.pc < 0x1040);
    CHECK(!m->cpu.halted);

    printf("pc=%06X frames=%d\n", m->cpu.pc, frames);
    machine_destroy(m);
    if (failures == 0) printf("test_emulator: ALL PASS\n");
    return failures ? 1 : 0;
}
