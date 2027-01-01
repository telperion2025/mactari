/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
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
    /* Test 6: CMP/ADDI must not consume the X flag (regression: EmuTOS boot
       loop spun forever because CMPA.L with X=1 never set Z) */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x207C, 0x0000, 0x0200,     /* MOVE.L #$200,A0 */
            0x303C, 0xFFFF,             /* MOVE.W #$FFFF,D0 */
            0x0640, 0x0001,             /* ADDI.W #1,D0 -> D0=0, X=1 (carry) */
            0xB1FC, 0x0000, 0x0200,     /* CMPA.L #$200,A0 -> Z must be 1 despite X */
            0x40C0,                     /* MOVE.W SR,D0 */
            0x7200,                     /* MOVEQ #0,D1 */
            0x0641, 0x0000,             /* ADDI.W #0,D1 -> Z must be 1 despite X */
            0x40C2,                     /* MOVE.W SR,D2 */
            0x4E75,
        };
        load(m, 0x1000, code, 16);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK((m->cpu.d[0] & 0x04) != 0); /* Z set by CMPA.L with X=1 */
        CHECK((m->cpu.d[2] & 0x04) != 0); /* Z set by ADDI.W with X=1 */
        machine_destroy(m);
    }
    /* Test 7: MOVEM.L push/pop round-trip (predecrement mask is reversed:
       bit15=D0..bit0=A7; postincrement mask is normal: bit0=D0..bit15=A7) */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x203C, 0x1111, 0x1111, /* MOVE.L #$11111111,D0 */
            0x223C, 0x2222, 0x2222, /* MOVE.L #$22222222,D1 */
            0x207C, 0xAAAA, 0x0000, /* MOVEA.L #$AAAA0000,A0 */
            0x227C, 0xBBBB, 0x0000, /* MOVEA.L #$BBBB0000,A1 */
            0x48E7, 0xC0C0,         /* MOVEM.L D0-D1/A0-A1,-(A7) */
            0x4CDF, 0x0C0C,         /* MOVEM.L (A7)+,D2-D3/A2-A3 */
        };
        load(m, 0x1000, code, 16);
        boot(m, 0x2000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK(m->cpu.d[2] == 0x11111111);
        CHECK(m->cpu.d[3] == 0x22222222);
        CHECK(m->cpu.a[2] == 0xAAAA0000);
        CHECK(m->cpu.a[3] == 0xBBBB0000);
        CHECK(m->cpu.ssp == 0x2000); /* push+pop balanced */
        machine_destroy(m);
    }
    /* Test 8: LSR.W memory sets X — the lsr+addx idiom EmuTOS's text blit
       (vdi_tblit.S plane_loop) uses to pick per-plane logic-op stubs.
       Regression: missing glyphs when X was left stale by memory shifts. */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x303C, 0x0001,             /* MOVE.W #1,D0 */
            0x41F9, 0x0000, 0x2000,     /* LEA $2000,A0 */
            0x30BC, 0x000F,             /* MOVE.W #$F,(A0) */
            0xE2D0,                     /* LSR.W (A0) -> mem=7, X=1, C=1 */
            0x40C1,                     /* MOVE.W SR,D1 */
            0xD140,                     /* ADDX.W D0,D0 -> D0=3, X=0 */
            0xE2D0,                     /* LSR.W (A0) -> mem=3, X=1 */
            0x40C2,                     /* MOVE.W SR,D2 */
            0xD140,                     /* ADDX.W D0,D0 -> D0=7 */
            0x33C0, 0x0000, 0x2002,     /* MOVE.W D0,$2002 */
            0x4E75,                     /* RTS */
        };
        load(m, 0x1000, code, 17);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK((m->cpu.d[1] & SR_X) != 0); /* LSR.W mem set X */
        CHECK((m->cpu.d[1] & SR_C) != 0); /* LSR.W mem set C */
        CHECK((m->cpu.d[2] & SR_X) != 0);
        CHECK(m->cpu.d[0] == 7);          /* addx chain accumulated X bits */
        CHECK(bus_read16(m, 0x2000) == 3);
        CHECK(bus_read16(m, 0x2002) == 7);
        machine_destroy(m);
    }
    /* Test 9: register shifts set X; rotates preserve it */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x303C, 0x8000,             /* MOVE.W #$8000,D0 */
            0xE348,                     /* LSL.W #1,D0 -> D0=0, X=1, C=1 */
            0xE358,                     /* ROL.W #1,D0 -> D0=0, C=0, X kept */
            0x40C1,                     /* MOVE.W SR,D1 */
            0x303C, 0x0003,             /* MOVE.W #3,D0 (X untouched) */
            0xE240,                     /* ASR.W #1,D0 -> D0=1, X=1, C=1 */
            0x40C2,                     /* MOVE.W SR,D2 */
            0x4E75,                     /* RTS */
        };
        load(m, 0x1000, code, 10);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK(m->cpu.d[0] == 1);
        CHECK((m->cpu.d[1] & SR_X) != 0); /* ROL preserved X from LSL */
        CHECK((m->cpu.d[1] & SR_C) == 0); /* ROL set C from rotated-out bit */
        CHECK((m->cpu.d[2] & SR_X) != 0); /* ASR set X */
        CHECK((m->cpu.d[2] & SR_C) != 0);
        machine_destroy(m);
    }
    /* Test 10: DIVU/DIVS with absolute-long operands, 32-bit dividends,
       overflow and divide-by-zero (vector 5) */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x203C, 0x0000, 0x0100,     /* MOVE.L #$100,D0 (256) */
            0x80F9, 0x0000, 0x2000,     /* DIVU.W $2000,D0; mem=16 -> 16 */
            0x23C0, 0x0000, 0x2002,     /* MOVE.L D0,$2002 */
            0x203C, 0x0000, 0x8000,     /* MOVE.L #$8000,D0 (32768) */
            0x81F9, 0x0000, 0x2010,     /* DIVS.W $2010,D0; mem=2 -> 16384 */
            0x23C0, 0x0000, 0x2006,     /* MOVE.L D0,$2006 */
            0x203C, 0x0001, 0x0000,     /* MOVE.L #$10000,D0 (65536) */
            0x81F9, 0x0000, 0x2010,     /* DIVS.W $2010,D0 -> q=32768: V, keep */
            0x40C1,                     /* MOVE.W SR,D1 */
            0x23C0, 0x0000, 0x200A,     /* MOVE.L D0,$200A */
            0x4E75,                     /* RTS */
        };
        load(m, 0x1000, code, 29);
        bus_write16(m, 0x2000, 16);
        bus_write16(m, 0x2010, 2);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK(bus_read32(m, 0x2002) == 0x00000010); /* DIVU 256/16 */
        CHECK(bus_read32(m, 0x2006) == 0x00004000); /* DIVS 32-bit dividend */
        CHECK(bus_read32(m, 0x200A) == 0x00010000); /* overflow: unchanged */
        CHECK((m->cpu.d[1] & SR_V) != 0);
        machine_destroy(m);

        /* divide by zero raises vector 5 */
        m = mk();
        uint16_t code2[] = {
            0x203C, 0x0000, 0x000A,     /* MOVE.L #10,D0 */
            0x80F9, 0x0000, 0x2000,     /* DIVU.W $2000,D0; mem=0 */
            0x4E75,
        };
        uint16_t handler[] = { 0x7055, 0x4E75 }; /* MOVEQ #$55,D0; RTS */
        load(m, 0x1000, code2, 7);
        load(m, 0x3000, handler, 2);
        bus_write32(m, 0x14, 0x3000);    /* vector 5 */
        bus_write16(m, 0x2000, 0);
        boot(m, 0x8000, 0x1000);
        m68k_step(&m->cpu);
        m68k_step(&m->cpu);              /* DIVU -> exception */
        CHECK(m->cpu.pc == 0x3000);
        m68k_step(&m->cpu);
        CHECK((m->cpu.d[0] & 0xFF) == 0x55);
        machine_destroy(m);
    }
    /* Test 11: MOVEA does not affect flags (regression: EmuTOS AES queue
       read/write selector branched on Z across a MOVEA) */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x7001,                     /* MOVEQ #1,D0 */
            0x303C, 0xFFFF,             /* MOVE.W #$FFFF,D0 -> N=1, Z=0 */
            0x3040,                     /* MOVEA.W D0,A0 -> A0=$FFFFFFFF */
            0x40C1,                     /* MOVE.W SR,D1 */
            0x2008,                     /* MOVE.L A0,D0 */
            0x23C0, 0x0000, 0x2000,     /* MOVE.L D0,$2000 */
            0x7000,                     /* MOVEQ #0,D0 -> Z=1, N=0 */
            0x2040,                     /* MOVEA.L D0,A0 -> flags unchanged */
            0x40C2,                     /* MOVE.W SR,D2 */
            0x4E75,                     /* RTS */
        };
        load(m, 0x1000, code, 13);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK(bus_read32(m, 0x2000) == 0xFFFFFFFF); /* MOVEA.W sign-extends */
        CHECK((m->cpu.d[1] & SR_N) != 0); /* N preserved across MOVEA.W */
        CHECK((m->cpu.d[1] & SR_Z) == 0); /* Z preserved across MOVEA.W */
        CHECK((m->cpu.d[2] & SR_Z) != 0); /* Z preserved across MOVEA.L */
        CHECK((m->cpu.d[2] & SR_N) == 0); /* N preserved across MOVEA.L */
        machine_destroy(m);
    }
    /* Test 12: CHK.W uses the real 68000 encoding (base $4180, bits 8-6=110;
       verified against Musashi). Regression: the decoder masked $4100
       (68020+ CHK.L), so real CHK.W opcodes executed as NEGX.L. Found by
       disassembler round-trip validation against asm68k listings. */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x7005,                     /* MOVEQ #5,D0 */
            0x720A,                     /* MOVEQ #10,D1 */
            0x4181,                     /* CHK.W D1,D0 (in range: no exception) */
            0x4E75,                     /* RTS */
        };
        load(m, 0x1000, code, 4);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 10; i++) m68k_step(&m->cpu);
        CHECK(m->cpu.d[0] == 5);       /* D0 unchanged */
        CHECK(m->cpu.d[1] == 10);      /* D1 unchanged (old bug: NEGX.L D1) */
        machine_destroy(m);

        /* out of range (D0 > D1) raises vector 6 */
        m = mk();
        uint16_t code2[] = {
            0x7014,                     /* MOVEQ #20,D0 */
            0x720A,                     /* MOVEQ #10,D1 */
            0x4181,                     /* CHK.W D1,D0 -> 20 > 10: exception */
            0x4E75,
        };
        uint16_t handler[] = { 0x7055, 0x4E75 }; /* MOVEQ #$55,D0; RTS */
        load(m, 0x1000, code2, 4);
        load(m, 0x3000, handler, 2);
        bus_write32(m, 0x18, 0x3000);   /* vector 6 */
        boot(m, 0x8000, 0x1000);
        m68k_step(&m->cpu);
        m68k_step(&m->cpu);
        m68k_step(&m->cpu);             /* CHK -> exception */
        CHECK(m->cpu.pc == 0x3000);
        m68k_step(&m->cpu);
        CHECK((m->cpu.d[0] & 0xFF) == 0x55);
        machine_destroy(m);

        /* negative D0 also raises vector 6 */
        m = mk();
        uint16_t code3[] = {
            0x70FF,                     /* MOVEQ #-1,D0 */
            0x720A,                     /* MOVEQ #10,D1 */
            0x4181,                     /* CHK.W D1,D0 -> -1 < 0: exception */
            0x4E75,
        };
        load(m, 0x1000, code3, 4);
        load(m, 0x3000, handler, 2);
        bus_write32(m, 0x18, 0x3000);
        boot(m, 0x8000, 0x1000);
        m68k_step(&m->cpu);
        m68k_step(&m->cpu);
        m68k_step(&m->cpu);
        CHECK(m->cpu.pc == 0x3000);
        machine_destroy(m);
    }
    /* Test 13: brief-format indexed EA (d8,An,Xn) sign-extends the 8-bit
       displacement. Regression (Pascal mirror): the displacement byte was
       widened unsigned, so -66 became +190 and every indexed access with
       displacement >= $80 hit the wrong address. Found by C-vs-Pascal
       EmuTOS desktop lockstep: move.b $BE(a6,d0.w),d0 read a different
       byte on each implementation. */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x207C, 0x0000, 0x2000, /* MOVEA.L #$2000,A0 */
            0x7000,                 /* MOVEQ #0,D0 (index) */
            0x1030, 0x00BE,         /* MOVE.B -66(A0,D0.W),D0 */
            0x4E75,                 /* RTS */
        };
        load(m, 0x1000, code, 7);
        bus_write8(m, 0x2000 - 66, 0x5A);   /* byte at A0-66 (correct target) */
        bus_write8(m, 0x2000 + 190, 0xA5);  /* byte at A0+190 (unsigned bug target) */
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 10; i++) m68k_step(&m->cpu);
        CHECK((m->cpu.d[0] & 0xFF) == 0x5A);
        machine_destroy(m);

        /* PC-indexed form (d8,PC,Xn) sign-extends too */
        m = mk();
        uint16_t code2[] = {
            0x7000,                 /* MOVEQ #0,D0 (index) */
            0x103B, 0x00BE,         /* MOVE.B -66(PC,D0.W),D0 */
            0x4E75,                 /* RTS */
        };
        load(m, 0x1000, code2, 4);
        /* PC base = address of the extension word = 0x1004; target 0x1004-66 */
        bus_write8(m, 0x1004 - 66, 0x3C);
        bus_write8(m, 0x1004 + 190, 0xC3);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 10; i++) m68k_step(&m->cpu);
        CHECK((m->cpu.d[0] & 0xFF) == 0x3C);
        machine_destroy(m);
    }
    if (failures == 0) printf("test_m68k: ALL PASS\n");
    return failures ? 1 : 0;
}
