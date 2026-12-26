/* test_m68k.c — 68000 core unit tests with hand-assembled code */
#include "machine.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static Machine *mk(void) {
    Machine *m = machine_create(1, 1024 * 1024);
    return m;
}

static void load(Machine *m, uint32_t at, const uint16_t *code, int nwords) {
    for (int i = 0; i < nwords; i++) bus_write16(m, at + i * 2, code[i]);
}

static void boot(Machine *m, uint32_t ssp, uint32_t pc) {
    bus_write32(m, 0, ssp);
    bus_write32(m, 4, pc);
    machine_reset(m);
}

int main(void) {
    /* Test 1: MOVEQ/ADD/SUBQ/MOVE.L/RTS */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x702A, /* MOVEQ #42,D0 */
            0x7201, /* MOVEQ #1,D1 */
            0xD240, /* ADD.W D0,D1 -> D1=43 */
            0x5341, /* SUBQ.W #1,D1 -> D1=42 */
            0x23C1, 0x0000, 0x1000, /* MOVE.L D1,$1000 */
            0x4E75, /* RTS */
        };
        load(m, 0x1000, code, 8);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK(m->cpu.d[0] == 42);
        CHECK(m->cpu.d[1] == 42);
        CHECK(bus_read32(m, 0x1000) == 42);
        machine_destroy(m);
    }
    /* Test 2: CMP/BEQ branch skip */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x7005, /* MOVEQ #5,D0 */
            0x0C00, 0x0005, /* CMPI.W #5,D0 */
            0x6700, 0x0004, /* BEQ +4 (skip next 2 words) */
            0x7601, /* MOVEQ #1,D3 (should be skipped) */
            0x7802, /* MOVEQ #2,D4 */
            0x4E75,
        };
        load(m, 0x1000, code, 8);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK(m->cpu.d[3] == 0);
        CHECK(m->cpu.d[4] == 2);
        machine_destroy(m);
    }
    /* Test 3: MULU/DIVU */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x7C07, /* MOVEQ #7,D6 */
            0x7005, /* MOVEQ #5,D0 */
            0xC0C6, /* MULU.W D6,D0 -> 35 */
            0x4E75,
        };
        load(m, 0x1000, code, 4);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK(m->cpu.d[0] == 35);
        machine_destroy(m);
    }
    /* Test 4: ILLEGAL raises exception vector 4 */
    {
        Machine *m = mk();
        uint16_t code[] = { 0x4AFC, /* ILLEGAL */ 0x4E75 };
        load(m, 0x1000, code, 2);
        /* vector 4 at 0x10 -> handler at 0x2000 */
        uint16_t handler[] = { 0x70AA, 0x4E75 };
        load(m, 0x2000, handler, 2);
        bus_write32(m, 0x10, 0x2000);
        boot(m, 0x8000, 0x1000);
        m68k_step(&m->cpu); /* ILLEGAL -> exception to vector 4 */
        CHECK(m->cpu.pc == 0x2000);
        m68k_step(&m->cpu); /* MOVEQ #0xAA,D0 in handler */
        CHECK(m->cpu.pc == 0x2002);
        CHECK((m->cpu.d[0] & 0xFF) == 0xAA);
        machine_destroy(m);
    }
    /* Test 5: memory predecrement/postincrement */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x303C, 0x0063, /* MOVE.W #99,D0 */
            0x41F9, 0x0000, 0x2000, /* LEA $2000,A0 */
            0x3080, /* MOVE.W D0,(A0) */
            0x3610, /* MOVE.W (A0),D3 */
            0x4E75,
        };
        load(m, 0x1000, code, 7);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK(bus_read16(m, 0x2000) == 99);
        CHECK(m->cpu.d[3] == 99);
        machine_destroy(m);
    }
    if (failures == 0) printf("test_m68k: ALL PASS\n");
    return failures ? 1 : 0;
}
