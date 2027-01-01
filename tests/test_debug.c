/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_debug.c — debugger: breakpoints, exception break, event log,
 * machine_step equivalence, disassembler, and the scripted REPL.
 * Run from the repo root via `make test`. */
#include "machine.h"
#include "disasm.h"
#include "state.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static Machine *mk(void) { return machine_create(1, 1024 * 1024); }

static void load(Machine *m, uint32_t at, const uint16_t *code, int nwords) {
    for (int i = 0; i < nwords; i++) bus_write16(m, at + i * 2, code[i]);
}

static void boot(Machine *m, uint32_t ssp, uint32_t pc) {
    bus_write32(m, 0, ssp);
    bus_write32(m, 4, pc);
    machine_reset(m);
}

/* VBL handler at 0x2000: RTE; vector $70 -> 0x2000 */
static void setup_vbl(Machine *m) {
    uint16_t handler[] = { 0x4E73 };
    load(m, 0x2000, handler, 1);
    bus_write32(m, 0x70, 0x2000);
}

static void test_breakpoint_core(void) {
    Machine *m = mk();
    uint16_t code[] = {
        0x7001,                     /* 0x1000: MOVEQ #1,D0 */
        0x5200,                     /* 0x1002: ADDQ.B #1,D0 */
        0x5200,                     /* 0x1004: ADDQ.B #1,D0 */
        0x60FC,                     /* 0x1006: BRA.S 0x1004 (loop) */
    };
    load(m, 0x1000, code, 4);
    boot(m, 0x8000, 0x1000);

    CHECK(dbg_add_breakpoint(m, 0x1004) == 0);
    CHECK(dbg_add_breakpoint(m, 0x1004) == -1); /* duplicate */
    machine_run(m, 100000);
    CHECK(m->dbg_stop == DBG_STOP_BP);
    CHECK(m->cpu.pc == 0x1004);      /* stopped BEFORE executing */
    CHECK(m->cpu.d[0] == 2);         /* 1 + one addq */

    m->dbg_stop = 0;
    dbg_clear_breakpoints(m);
    machine_run(m, 1000);
    CHECK(m->dbg_stop == 0);         /* runs past where the bp was */
    CHECK(m->cpu.d[0] > 2);
    machine_destroy(m);
}

static void test_exception_break(void) {
    Machine *m = mk();
    uint16_t code[] = {
        0x7001,                     /* MOVEQ #1,D0 */
        0x4AFC,                     /* ILLEGAL */
        0x4E75,
    };
    uint16_t handler[] = { 0x4E73 }; /* RTE */
    load(m, 0x1000, code, 3);
    load(m, 0x3000, handler, 1);
    bus_write32(m, 0x10, 0x3000);   /* vector 4 (illegal) */
    boot(m, 0x8000, 0x1000);

    m->dbg_break_exception = 1;
    machine_run(m, 10000);
    CHECK(m->dbg_stop == DBG_STOP_EXCEPTION);
    machine_destroy(m);

    /* interrupts (vec >= 24) must NOT stop even with break_exception */
    m = mk();
    uint16_t spin[] = { 0x60FE };   /* BRA.S * */
    load(m, 0x1000, spin, 1);
    setup_vbl(m);
    boot(m, 0x8000, 0x1000);
    m->dbg_break_exception = 1;
    machine_run_frame(m);
    machine_run_frame(m);
    CHECK(m->dbg_stop == 0);
    CHECK(m->shifter.frame >= 2);
    machine_destroy(m);
}

static void test_event_log(void) {
    Machine *m = mk();
    uint16_t spin[] = { 0x60FE };
    load(m, 0x1000, spin, 1);
    setup_vbl(m);
    boot(m, 0x8000, 0x1000);
    m->dbg_log_enabled = 1;
    machine_run_frame(m);
    machine_run_frame(m);
    machine_run_frame(m);
    CHECK(m->dbg_log_count >= 3);
    /* ring order: oldest first; all entries here are VBL */
    int start = (m->dbg_log_head - m->dbg_log_count + DBG_LOG_N) % DBG_LOG_N;
    CHECK(m->dbg_log_type[start] == DBG_EV_VBL);
    /* consecutive VBL stamps are exactly one PAL frame apart (160256) */
    if (m->dbg_log_count >= 2) {
        int i1 = start, i2 = (start + 1) % DBG_LOG_N;
        CHECK(m->dbg_log_cycle[i2] - m->dbg_log_cycle[i1] == 160256);
    }
    machine_destroy(m);
}

static void test_machine_step_equivalence(void) {
    Machine *a = mk(), *b = mk();
    uint16_t code[] = {
        0x203C, 0xAA55, 0xAA55,     /* MOVE.L #$AA55AA55,D0 */
        0x7264,                     /* MOVEQ #100,D1 */
        0x20C0,                     /* loop: MOVE.L D0,(A0)+ */
        0x51C9, 0xFFFC,             /* DBRA D1,loop */
        0x60FE,                     /* BRA.S * */
    };
    uint16_t handler[] = { 0x4E73 };
    for (int i = 0; i < 7; i++) { bus_write16(a, 0x1000 + i * 2, code[i]); bus_write16(b, 0x1000 + i * 2, code[i]); }
    bus_write32(a, 0, 0x8000); bus_write32(b, 0, 0x8000);
    bus_write32(a, 4, 0x1000); bus_write32(b, 4, 0x1000);
    bus_write32(a, 0x70, 0x2000); bus_write32(b, 0x70, 0x2000);
    load(a, 0x2000, handler, 1); load(b, 0x2000, handler, 1);
    bus_write32(a, 0xFF8201, 0); bus_write32(b, 0xFF8201, 0);
    machine_reset(a); machine_reset(b);
    bus_write32(a, 0x1000 - 4, 0); /* A0 base for the fill loop */
    a->cpu.a[0] = 0x10000; b->cpu.a[0] = 0x10000;

    machine_run(a, 5000);
    while (b->cycles < a->cycles) machine_step(b);
    CHECK(a->cycles == b->cycles);
    CHECK(machine_state_hash(a) == machine_state_hash(b));
    machine_destroy(a);
    machine_destroy(b);
}

static void test_disasm(void) {
    Machine *m = mk();
    char text[128];
    int len;
    /* place encodings at 0x1000 */
    uint16_t code[] = {
        0x7005,                     /* 0x1000: MOVEQ #5,D0 */
        0x4181,                     /* 0x1002: CHK.W D1,D0 (regression) */
        0x4E71,                     /* 0x1004: NOP */
        0x60FE,                     /* 0x1006: BRA.S 0x1006 */
        0x48E7, 0xE080,             /* 0x1008: MOVEM.L D0-D2/A0,-(A7) */
        0x4CDF, 0x0107,             /* 0x100C: MOVEM.L (A7)+,D0-D2/A0 */
        0x4E75,                     /* 0x1010: RTS */
    };
    load(m, 0x1000, code, 10);

    len = disasm_one(m, 0x1000, text, sizeof text);
    CHECK(len == 2 && strstr(text, "moveq") && strstr(text, "d0"));
    len = disasm_one(m, 0x1002, text, sizeof text);
    CHECK(len == 2 && strstr(text, "chk") && strstr(text, "d1,d0"));
    len = disasm_one(m, 0x1004, text, sizeof text);
    CHECK(len == 2 && !strcmp(text, "nop"));
    len = disasm_one(m, 0x1006, text, sizeof text);
    CHECK(len == 2 && strstr(text, "bra") && strstr(text, "$1006"));
    len = disasm_one(m, 0x1008, text, sizeof text);
    CHECK(len == 4 && strstr(text, "movem.l") && strstr(text, "d0-d2/a0") && strstr(text, "-(a7)"));
    len = disasm_one(m, 0x100C, text, sizeof text);
    CHECK(len == 4 && strstr(text, "(a7)+") && strstr(text, "d0-d2/a0"));
    len = disasm_one(m, 0x1010, text, sizeof text);
    CHECK(len == 2 && !strcmp(text, "rts"));
    machine_destroy(m);
}

static void test_repl_script(void) {
    Machine *m = mk();
    uint16_t code[] = {
        0x7001,                     /* 0x1000: MOVEQ #1,D0 */
        0x5200,                     /* 0x1002: ADDQ.B #1,D0 */
        0x5200,                     /* 0x1004: ADDQ.B #1,D0 */
        0x60FC,                     /* 0x1006: BRA.S 0x1004 */
    };
    FILE *f;
    int saved_out, saved_in;
    char buf[4096];
    size_t n;
    load(m, 0x1000, code, 4);
    boot(m, 0x8000, 0x1000);

    f = fopen("/tmp/test_debug_script.txt", "w");
    fputs("r\ns 2\nr\nb 0x1006\nc\nr\nq\n", f);
    fclose(f);

    fflush(stdout);
    saved_out = dup(1);
    saved_in = dup(0);
    f = fopen("/tmp/test_debug_out.txt", "w");
    dup2(fileno(f), 1);
    freopen("/tmp/test_debug_script.txt", "r", stdin);
    dbg_repl(m);
    fflush(stdout);
    dup2(saved_out, 1);
    dup2(saved_in, 0);
    close(saved_out);
    close(saved_in);
    fclose(f);

    f = fopen("/tmp/test_debug_out.txt", "r");
    n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);

    CHECK(strstr(buf, "pc=001000") != NULL);            /* initial r */
    CHECK(strstr(buf, "pc=001004") != NULL);            /* after s 2 */
    CHECK(strstr(buf, "breakpoint 1 at $001006") != NULL);
    CHECK(strstr(buf, "breakpoint at pc=001006") != NULL); /* c stops at bp */
    CHECK(strstr(buf, "d0=00000003") != NULL);           /* 1+2 addq before bp */
    CHECK(m->cpu.pc == 0x1006);
    machine_destroy(m);
}

static void test_repl_disk(void) {
    Machine *m = mk();
    uint16_t code[] = { 0x60FE };           /* BRA.S * */
    FILE *f;
    int saved_out, saved_in;
    char buf[4096];
    size_t n;
    uint8_t zero[512] = { 0 };
    load(m, 0x1000, code, 1);
    boot(m, 0x8000, 0x1000);

    f = fopen("/tmp/test_debug_disk.st", "wb");
    for (int i = 0; i < 80 * 1 * 9; i++) fwrite(zero, 1, 512, f);
    fclose(f);

    f = fopen("/tmp/test_debug_disk_script.txt", "w");
    fputs("disk\n"
          "disk a /tmp/test_debug_disk.st\n"
          "disk\n"
          "eject a\n"
          "disk\n"
          "disk a /nonexistent.st\n"
          "q\n", f);
    fclose(f);

    fflush(stdout);
    saved_out = dup(1);
    saved_in = dup(0);
    f = fopen("/tmp/test_debug_disk_out.txt", "w");
    dup2(fileno(f), 1);
    freopen("/tmp/test_debug_disk_script.txt", "r", stdin);
    dbg_repl(m);
    fflush(stdout);
    dup2(saved_out, 1);
    dup2(saved_in, 0);
    close(saved_out);
    close(saved_in);
    fclose(f);

    f = fopen("/tmp/test_debug_disk_out.txt", "r");
    n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);

    CHECK(strstr(buf, "drive a: (empty)") != NULL);         /* before insert */
    CHECK(strstr(buf, "hd: (none)") != NULL);
    CHECK(strstr(buf, "drive a: inserted /tmp/test_debug_disk.st") != NULL);
    CHECK(strstr(buf, "drive a: /tmp/test_debug_disk.st") != NULL); /* status */
    CHECK(strstr(buf, "drive a: ejected") != NULL);
    CHECK(strstr(buf, "drive a: cannot open /nonexistent.st") != NULL);
    CHECK(m->fdc.present[0] == 0);                          /* ejected at end */
    CHECK(m->fdc.present[1] == 0);
    machine_destroy(m);
    remove("/tmp/test_debug_disk.st");
    remove("/tmp/test_debug_disk_script.txt");
    remove("/tmp/test_debug_disk_out.txt");
}

int main(void) {
    test_breakpoint_core();
    test_exception_break();
    test_event_log();
    test_machine_step_equivalence();
    test_disasm();
    test_repl_script();
    test_repl_disk();
    if (failures == 0) printf("test_debug: ALL PASS\n");
    return failures ? 1 : 0;
}
