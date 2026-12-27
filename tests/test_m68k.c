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
    /* Test 7: MOVEM.L round-trips. 68000 mask: bit 0 = D0 .. bit 7 = D7,
       bit 8 = A0 .. bit 15 = A7 (D0 at the lowest address); predecrement uses the
       bit-reversed mask. Regression: non-predec reg->mem used bit15=D0 while
       mem->reg used bit0=D0, scrambling EmuTOS save/restore frames (a3=$190). */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x203C, 0x1111, 0x1111, /* MOVE.L #$11111111,D0 */
            0x223C, 0x2222, 0x2222, /* MOVE.L #$22222222,D1 */
            0x207C, 0xAAAA, 0x0000, /* MOVEA.L #$AAAA0000,A0 */
            0x227C, 0xBBBB, 0x0000, /* MOVEA.L #$BBBB0000,A1 */
            0x48E7, 0xC0C0,         /* MOVEM.L D0-D1/A0-A1,-(A7) predec: reversed mask */
            0x4CDF, 0x0C0C,         /* MOVEM.L (A7)+,D2-D3/A2-A3 mask bits 2,3,10,11 */
            0x2C7C, 0x0000, 0x3000, /* MOVEA.L #$3000,A6 */
            0x48D6, 0x0C0C,         /* MOVEM.L D2-D3/A2-A3,(A6)  same mask both dirs */
            0x4CDE, 0x3030,         /* MOVEM.L (A6)+,D4-D5/A4-A5 mask bits 4,5,12,13 */
        };
        load(m, 0x1000, code, 23);
        boot(m, 0x2000, 0x1000);
        for (int i = 0; i < 30; i++) m68k_step(&m->cpu);
        CHECK(m->cpu.d[2] == 0x11111111);
        CHECK(m->cpu.d[3] == 0x22222222);
        CHECK(m->cpu.a[2] == 0xAAAA0000);
        CHECK(m->cpu.a[3] == 0xBBBB0000);
        CHECK(m->cpu.ssp == 0x2000); /* push+pop balanced */
        CHECK(m->cpu.d[4] == 0x11111111);
        CHECK(m->cpu.d[5] == 0x22222222);
        CHECK(m->cpu.a[4] == 0xAAAA0000);
        CHECK(m->cpu.a[5] == 0xBBBB0000);
        machine_destroy(m);
    }
    /* Test 8: ORI/ANDI/EORI immediate to SR (word, ea=$7C) vs CCR (byte, ea=$3C).
       Regression: the SR form was misdecoded as CCR because the discriminator
       tested size bits 11 instead of 01, so `ANDI.W #$F8FF,SR` never lowered
       IPL and EmuTOS could never take the VBL interrupt (black screen). */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x46FC, 0x2700,             /* MOVE.W #$2700,SR (IPL 7, supervisor) */
            0x027C, 0xF8FF,             /* ANDI.W #$F8FF,SR -> IPL 0 */
            0x007C, 0x0500,             /* ORI.W  #$0500,SR -> IPL 5 */
            0x0A7C, 0x0300,             /* EORI.W #$0300,SR -> IPL 6 */
            0x023C, 0x00FF,             /* ANDI.B #$FF,CCR -> flags untouched, IPL stays */
            0x40C0,                     /* MOVE.W SR,D0 */
            0x4E75,
        };
        load(m, 0x1000, code, 11);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 20; i++) m68k_step(&m->cpu);
        CHECK((m->cpu.d[0] & 0x0700) == 0x0600); /* IPL 6 after EORI */
        CHECK((m->cpu.d[0] & 0x2000) != 0);      /* supervisor bit preserved */
        machine_destroy(m);
    }
    /* Test 9: TRAP from user mode pushes the frame on the SSP (not USP),
       and RTE back to user mode restores A7 from USP.  Regression: the frame
       went to USP and RTE clobbered USP, so the AES (user mode) panicked on
       its first GEMDOS call during EmuTOS boot. */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x027C, 0xDFFF,             /* ANDI.W #$DFFF,SR -> user mode */
            0x2E7C, 0x0000, 0x6000,     /* MOVE.L #$6000,A7 -> USP = $6000 */
            0x4E41,                     /* TRAP #1 */
            0x23CF, 0x0000, 0x4008,     /* MOVE.L A7,$4008 (user A7 = USP) */
            0x4E75,                     /* RTS */
        };
        uint16_t handler[] = {
            0x23CF, 0x0000, 0x4000,     /* MOVE.L A7,$4000 (supervisor A7 = SSP) */
            0x4E68,                     /* MOVE USP,A0 */
            0x23C8, 0x0000, 0x4004,     /* MOVE.L A0,$4004 */
            0x4E73,                     /* RTE */
        };
        load(m, 0x1000, code, 10);
        load(m, 0x2000, handler, 8);
        bus_write32(m, 33 * 4, 0x2000); /* TRAP #1 vector */
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 12; i++) m68k_step(&m->cpu);
        CHECK(bus_read32(m, 0x4000) == 0x7FFA); /* frame pushed on SSP */
        CHECK(bus_read32(m, 0x4004) == 0x6000); /* USP intact in handler */
        CHECK(bus_read32(m, 0x4008) == 0x6000); /* A7 = USP after RTE to user */
        CHECK((m->cpu.sr & 0x2000) == 0);       /* back in user mode */
        CHECK(m->cpu.usp == 0x6000);
        machine_destroy(m);
    }
    /* Test 10: MULS/MULU/DIVU with non-Dn EA must not decode as AND/OR;
       ABCD/SBCD must require bits 7-6 == 00 (else MULS Dn,Dn decodes as ABCD);
       LINK/UNLK are NOT privileged on the 68000. */
    {
        Machine *m = mk();
        uint16_t code[] = {
            0x303C, 0x0008,             /* MOVE.W #8,D0 */
            0x343C, 0x0009,             /* MOVE.W #9,D2 */
            0xC5C0,                     /* MULS.W D0,D2 -> 72 (was ABCD -> 0x17) */
            0x23C2, 0x0000, 0x4000,     /* MOVE.L D2,$4000 */
            0x303C, 0xFFF6,             /* MOVE.W #-10,D0 */
            0xC1F9, 0x0000, 0x4010,     /* MULS.W ($4010).l,D0 -> -10*3 = -30 */
            0x23C0, 0x0000, 0x4004,     /* MOVE.L D0,$4004 */
            0x303C, 0x0040,             /* MOVE.W #$40,D0 */
            0x323C, 0x0003,             /* MOVE.W #3,D1 */
            0x80C1,                     /* DIVU.W D1,D0 -> q=0x15 r=1 */
            0x23C0, 0x0000, 0x4008,     /* MOVE.L D0,$4008 */
            0x027C, 0xDFFF,             /* ANDI.W #$DFFF,SR -> user mode */
            0x4E56, 0xFFF0,             /* LINK A6,#-16 (legal in user mode) */
            0x4E58,                     /* UNLK A6 */
            0x4E75,                     /* RTS */
        };
        load(m, 0x1000, code, 30);
        bus_write16(m, 0x4010, 3);
        boot(m, 0x8000, 0x1000);
        for (int i = 0; i < 16; i++) m68k_step(&m->cpu);
        CHECK(bus_read32(m, 0x4000) == 72);          /* MULS Dn,Dn not ABCD */
        CHECK((int32_t)bus_read32(m, 0x4004) == -30); /* MULS (abs.l),D0 not AND */
        CHECK(bus_read32(m, 0x4008) == 0x00010015);   /* DIVU quotient/remainder */
        CHECK((m->cpu.sr & 0x2000) == 0);             /* LINK/UNLK ok in user mode */
        machine_destroy(m);
    }
    if (failures == 0) printf("test_m68k: ALL PASS\n");
    return failures ? 1 : 0;
}
