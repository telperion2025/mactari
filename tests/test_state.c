/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_state.c — save states: memory + file round-trip, deterministic
 * re-run after restore, and the spec's golden regression test
 * (snapshot at EmuTOS desktop, restore, verify identical state hash).
 *
 * Run from the repo root via `make test` (needs build/emutos.img).
 */
#include "machine.h"
#include "state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void load_rom(Machine *m, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    m->rom_size = (uint32_t)fread(m->rom, 1, ROM_SIZE, f);
    fclose(f);
    m->rom_loaded = 1;
    m->rom_base = (m->rom_size > 200000) ? 0xE00000 : 0xFC0000;
}

/* small hand-assembled program: video fill + VBL counter (no ROM needed) */
static void load_demo(Machine *m) {
    uint16_t prog[] = {
        0x46FC, 0x2000,             /* MOVE.W #$2000,SR */
        0x41F9, 0x0001, 0x0000,     /* LEA $10000,A0 */
        0x203C, 0xAA55, 0xAA55,     /* MOVE.L #$AA55AA55,D0 */
        0x7264,                     /* MOVEQ #100,D1 */
        0x20C0,                     /* loop: MOVE.L D0,(A0)+ */
        0x51C9, 0xFFFC,             /* DBRA D1,loop */
        0x33FC, 0x0F00, 0x00FF, 0x8242, /* palette[1]=red */
        0x13FC, 0x01, 0x00, 0x00FF, 0x8201, /* video base hi */
        0x13FC, 0x00, 0x00, 0x00FF, 0x8203, /* video base mid */
        0x60FE,                     /* bra.s * */
    };
    for (int i = 0; i < (int)(sizeof prog / 2); i++)
        bus_write16(m, 0x1000 + i * 2, prog[i]);
    uint16_t handler[] = { 0x52B9, 0x0000, 0x3000, 0x4E73 }; /* ADDQ.L #1,$3000; RTE */
    for (int i = 0; i < 4; i++) bus_write16(m, 0x2000 + i * 2, handler[i]);
    bus_write32(m, 0x00, 0x8000);
    bus_write32(m, 0x04, 0x1000);
    bus_write32(m, 0x70, 0x2000);
}

static void test_small_roundtrip(void) {
    Machine *m = machine_create(1, 1024 * 1024);
    load_demo(m);
    machine_reset(m);
    for (int i = 0; i < 3; i++) machine_run_frame(m);
    machine_run(m, 1024);

    size_t need = machine_state_size(m);
    CHECK(need > 1000000); /* 1 MB RAM + 1 MB framebuffer + ROM image */
    uint8_t *buf = malloc(need);
    CHECK(buf != NULL);
    CHECK(machine_state_write(m, buf, need) == 0);
    CHECK(machine_state_write(m, buf, need - 1) == -1); /* too small */

    uint64_t h1 = machine_state_hash(m);
    uint64_t f1 = machine_fb_hash(m);
    CHECK(h1 != 0);

    /* run on: state must change */
    for (int i = 0; i < 2; i++) machine_run_frame(m);
    uint64_t h2 = machine_state_hash(m);
    uint64_t f2 = machine_fb_hash(m);
    uint32_t c2 = bus_read32(m, 0x3000);
    CHECK(h2 != h1);

    /* restore: hash and framebuffer must match the snapshot exactly */
    CHECK(machine_state_read(m, buf, need) == 0);
    CHECK(machine_state_hash(m) == h1);
    CHECK(machine_fb_hash(m) == f1);
    CHECK(bus_read32(m, 0x3000) == 3); /* VBL counter back at 3 */

    /* re-run must be deterministic: same hashes as the first pass */
    for (int i = 0; i < 2; i++) machine_run_frame(m);
    CHECK(machine_state_hash(m) == h2);
    CHECK(machine_fb_hash(m) == f2);
    CHECK(bus_read32(m, 0x3000) == c2);

    /* file round-trip into a fresh machine (m is at h2 now) */
    CHECK(machine_save_state(m, "/tmp/test_state_small.stst") == 0);
    Machine *fresh = machine_create(1, 1024 * 1024);
    CHECK(machine_load_state(fresh, "/tmp/test_state_small.stst") == 0);
    CHECK(machine_state_hash(fresh) == h2);
    CHECK(machine_fb_hash(fresh) == f2);
    CHECK(fresh->cpu.m == fresh); /* back-pointers re-linked */
    /* and it runs identically from there */
    machine_run_frame(fresh);
    machine_run_frame(m);
    CHECK(machine_state_hash(fresh) == machine_state_hash(m));
    machine_destroy(fresh);

    /* malformed input must be rejected without touching the machine */
    uint64_t h_before = machine_state_hash(m);
    uint8_t saved0 = buf[0];
    buf[0] = 'X'; /* bad magic */
    CHECK(machine_state_read(m, buf, need) == -1);
    buf[0] = saved0;
    CHECK(machine_state_read(m, buf, need - 1) == -1); /* truncated */
    CHECK(machine_state_hash(m) == h_before); /* transactional: untouched */

    free(buf);
    machine_destroy(m);
    printf("small round-trip ok (state %zu bytes)\n", need);
}

static void test_emutos_desktop_golden(void) {
    Machine *m = machine_create(1, 1024 * 1024);
    load_rom(m, "build/emutos.img");
    machine_reset(m);
    for (int i = 0; i < 1500; i++) machine_run_frame(m);

    /* desktop must be up: video base set by EmuTOS, non-blank framebuffer */
    uint32_t base = bus_read32(m, 0x44e) & 0xFFFFFF;
    CHECK(base == 0x0F8000);
    uint64_t fb_desktop = machine_fb_hash(m);
    CHECK(fb_desktop != 0);

    /* golden regression test (spec section 15): snapshot at desktop,
       restore, verify identical state hash */
    CHECK(machine_save_state(m, "/tmp/test_state_desktop.stst") == 0);
    uint64_t h1 = machine_state_hash(m);
    uint64_t f1 = machine_fb_hash(m);
    CHECK(f1 == fb_desktop);

    for (int i = 0; i < 60; i++) machine_run_frame(m);
    uint64_t h2 = machine_state_hash(m);
    uint64_t f2 = machine_fb_hash(m);
    CHECK(h2 != h1);

    CHECK(machine_load_state(m, "/tmp/test_state_desktop.stst") == 0);
    CHECK(machine_state_hash(m) == h1);
    CHECK(machine_fb_hash(m) == f1);

    for (int i = 0; i < 60; i++) machine_run_frame(m);
    CHECK(machine_state_hash(m) == h2);
    CHECK(machine_fb_hash(m) == f2);

    /* restore into a fresh machine also reproduces the desktop exactly */
    Machine *fresh = machine_create(1, 1024 * 1024);
    CHECK(machine_load_state(fresh, "/tmp/test_state_desktop.stst") == 0);
    CHECK(machine_state_hash(fresh) == h1);
    CHECK(machine_fb_hash(fresh) == f1);
    machine_destroy(fresh);

    printf("emutos desktop golden ok: state=%016llX fb=%016llX (f1500), +60f state=%016llX fb=%016llX\n",
           (unsigned long long)h1, (unsigned long long)f1,
           (unsigned long long)h2, (unsigned long long)f2);
    machine_destroy(m);
}

int main(void) {
    test_small_roundtrip();
    test_emutos_desktop_golden();
    if (failures == 0) printf("test_state: ALL PASS\n");
    return failures ? 1 : 0;
}
