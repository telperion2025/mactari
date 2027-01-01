/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_link.c — integration: assemble mod_main.s + mod_video.s with
 * asm68k -c, link them with ld68k, run the result on the Atari_ST
 * emulator, and verify the cross-module calls and data relocation.
 *
 * Run via `make integration` from tools/ld68k.
 */
#include "machine.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void check_pixel(Machine *m, int row, int col, int r, int g, int b,
                        const char *what) {
    uint8_t *p = &m->shifter.fb[(row * FB_WIDTH + col) * 4];
    if (p[0] != r || p[1] != g || p[2] != b) {
        printf("FAIL pixel %s (%d,%d): got %02X%02X%02X, expected %02X%02X%02X\n",
               what, row, col, p[0], p[1], p[2], r, g, b);
        failures++;
    }
}

int main(void) {
    /* PRG output sanity: magic + nonzero text size */
    {
        FILE *f = fopen("build/linked_demo.prg", "rb");
        CHECK(f != NULL);
        if (f) {
            uint8_t hdr[28];
            CHECK(fread(hdr, 1, 28, f) == 28);
            CHECK(hdr[0] == 0x60 && hdr[1] == 0x1A);
            uint32_t tsize = ((uint32_t)hdr[2] << 24) | ((uint32_t)hdr[3] << 16) |
                             ((uint32_t)hdr[4] << 8) | hdr[5];
            CHECK(tsize > 0);
            printf("prg: text=%u data=%u bss=%u flags=%04X\n",
                   tsize,
                   ((uint32_t)hdr[6] << 24) | ((uint32_t)hdr[7] << 16) |
                   ((uint32_t)hdr[8] << 8) | hdr[9],
                   ((uint32_t)hdr[10] << 24) | ((uint32_t)hdr[11] << 16) |
                   ((uint32_t)hdr[12] << 8) | hdr[13],
                   (unsigned)((hdr[22] << 8) | hdr[23]));
            CHECK(((hdr[22] << 8) | hdr[23]) == 0x0001); /* reloc table present */
            fclose(f);
        }
    }

    Machine *m = machine_create(1, 1024 * 1024);

    FILE *f = fopen("build/linked_demo.bin", "rb");
    if (!f) {
        perror("build/linked_demo.bin — run `make integration` from tools/ld68k");
        return 1;
    }
    size_t n = fread(m->ram, 1, m->ram_size, f);
    fclose(f);
    printf("loaded %zu bytes of linked code\n", n);
    CHECK(n > 0x100);

    machine_reset(m);
    CHECK(m->cpu.ssp == 0x8000);
    CHECK(m->cpu.pc == 0x100); /* _start: text base $0 + org $100 */

    for (int i = 0; i < 3; i++) machine_run_frame(m);

    /* fill_screen (external jsr from mod_main, code in mod_video) ran */
    CHECK(bus_read32(m, 0x10000) == 0x11111111);
    CHECK(bus_read32(m, 0x10000 + 24 * 160) == 0x11111111);
    CHECK(bus_read32(m, 0x10000 + 25 * 160) == 0);

    /* set_palette ran */
    CHECK(m->shifter.palette[0] == 0x000F);
    CHECK(m->shifter.palette[1] == 0x0F00);
    CHECK(m->shifter.base == 0x10000);

    /* move.l #msg,$4000 stored the linked data address; data section
       content must be there */
    uint32_t msg = bus_read32(m, 0x4000);
    printf("msg at $%06X\n", msg);
    CHECK(msg != 0 && msg >= 0x100);
    CHECK(bus_read8(m, msg) == 'O');
    CHECK(bus_read8(m, msg + 1) == 'K');
    CHECK(bus_read8(m, msg + 2) == 0);

    /* rendered output */
    check_pixel(m, 10, 100, 255, 0, 0, "filled row (linked code ran)");
    check_pixel(m, 70, 100, 0, 0, 255, "unfilled row");

    /* CPU alive in mod_main's spin loop */
    CHECK(m->cpu.pc >= 0x100 && m->cpu.pc < 0x200);
    CHECK(!m->cpu.halted);

    printf("pc=%06X\n", m->cpu.pc);
    machine_destroy(m);
    if (failures == 0) printf("test_link: ALL PASS\n");
    return failures ? 1 : 0;
}
