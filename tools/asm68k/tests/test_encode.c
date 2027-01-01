/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_encode.c — golden instruction-encoding tests
 *
 * Expected bytes were hand-derived from the M68000 PRM and cross-checked
 * against the hand-assembled words in ../../tests/test_integration.c.
 */
#include "asm68k.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;

static void check_asm(const char *name, const char *src,
                      const uint8_t *exp, size_t expn) {
    Asm a;
    asm_init(&a);
    a.diag = NULL; /* silence expected diagnostics */
    if (asm_source(&a, src, name) != 0) {
        printf("FAIL %s: assembly failed: %s\n", name, a.errmsg);
        failures++;
        asm_free(&a);
        return;
    }
    if (a.img.base != 0 || a.img.size != expn ||
        memcmp(a.img.data, exp, expn) != 0) {
        printf("FAIL %s: got %u bytes at $%X, expected %zu at $0\n",
               name, a.img.size, a.img.base, expn);
        printf("  got:");
        for (uint32_t i = 0; i < a.img.size && i < 32; i++)
            printf(" %02X", a.img.data[i]);
        printf("\n  exp:");
        for (size_t i = 0; i < expn && i < 32; i++)
            printf(" %02X", exp[i]);
        printf("\n");
        failures++;
    }
    asm_free(&a);
}

#define CASE(name, src, ...) do { \
    static const uint8_t exp[] = { __VA_ARGS__ }; \
    check_asm(name, src, exp, sizeof exp); \
} while (0)

static void check_asm_fails(const char *name, const char *src) {
    Asm a;
    asm_init(&a);
    a.diag = NULL; /* silence expected diagnostics */
    if (asm_source(&a, src, name) == 0) {
        printf("FAIL %s: assembly unexpectedly succeeded\n", name);
        failures++;
    }
    asm_free(&a);
}

#define CASE_FAIL(name, src) check_asm_fails(name, src)

int main(void) {
    /* --- data movement (cross-checked with emulator's test_integration.c) --- */
    CASE("moveq",      "moveq #100,d1\n", 0x72, 0x64);
    CASE("moveq neg",  "moveq #-1,d0\n", 0x70, 0xFF);
    CASE("move.l imm", "move.l #$AA55AA55,d0\n", 0x20, 0x3C, 0xAA, 0x55, 0xAA, 0x55);
    CASE("lea abs.l",  "lea $10000,a0\n", 0x41, 0xF9, 0x00, 0x01, 0x00, 0x00);
    CASE("move (a0)+", "move.l d0,(a0)+\n", 0x20, 0xC0);
    CASE("move.w imm abs.l", "move.w #$0F00,$FF8242\n",
         0x33, 0xFC, 0x0F, 0x00, 0x00, 0xFF, 0x82, 0x42);
    CASE("move.b imm abs.l", "move.b #$01,$FF8201\n",
         0x13, 0xFC, 0x00, 0x01, 0x00, 0xFF, 0x82, 0x01);
    CASE("move.w imm dn", "move.w #1000,d1\n", 0x32, 0x3C, 0x03, 0xE8);
    CASE("move.w dn abs.w", "move.w d0,$1234\n", 0x31, 0xC0, 0x12, 0x34);
    CASE("move.l abs.w dn", "move.l $1234,d0\n", 0x20, 0x38, 0x12, 0x34);
    CASE("move.l imm abs.w", "move.l #$12345678,$2000\n",
         0x21, 0xFC, 0x12, 0x34, 0x56, 0x78, 0x20, 0x00);
    CASE("move.d16(an)", "move.l 8(a1),d2\n", 0x24, 0x29, 0x00, 0x08);
    CASE("move indexed", "move.l 4(a0,d1.w),d0\n", 0x20, 0x30, 0x10, 0x04);
    CASE("move indexed a", "move.w 2(a2,a3.l),d4\n", 0x38, 0x32, 0xB8, 0x02);
    CASE("move from sr", "move.w sr,d0\n", 0x40, 0xC0);
    CASE("move to sr",   "move.w #$2000,sr\n", 0x46, 0xFC, 0x20, 0x00);
    CASE("move to ccr",  "move.w #$12,ccr\n", 0x44, 0xFC, 0x00, 0x12);
    CASE("movea.w",      "move.w d0,a1\n", 0x32, 0x40);
    CASE("movea.l",      "move.l #$1234,a2\n", 0x24, 0x7C, 0x00, 0x00, 0x12, 0x34);

    /* --- pc-relative --- */
    CASE("move pc-rel",
         "        move.l  target(pc),d0\n"
         "        nop\n"
         "target: rts\n",
         0x20, 0x3A, 0x00, 0x04, 0x4E, 0x71, 0x4E, 0x75);
    CASE("lea pc-rel",
         "        lea     target(pc),a0\n"
         "target: nop\n",
         0x41, 0xFA, 0x00, 0x02, 0x4E, 0x71);

    /* --- branches --- */
    CASE("bra.s *",   "bra.s *\n", 0x60, 0xFE);
    CASE("bne.s *",   "bne.s *\n", 0x66, 0xFE);
    CASE("beq.w *",   "beq.w *\n", 0x67, 0x00, 0xFF, 0xFE);
    CASE("bra.s fwd",
         "        bra.s   skip\n"
         "        nop\n"
         "skip:   rts\n",
         0x60, 0x02, 0x4E, 0x71, 0x4E, 0x75);
    CASE("bra.w fwd",
         "        bra     skip\n"
         "        nop\n"
         "skip:   rts\n",
         0x60, 0x00, 0x00, 0x04, 0x4E, 0x71, 0x4E, 0x75);
    CASE("bsr.s *",   "bsr.s *\n", 0x61, 0xFE);
    CASE("dbra",
         "loop:   nop\n"
         "        dbra    d1,loop\n",
         0x4E, 0x71, 0x51, 0xC9, 0xFF, 0xFC);
    CASE("dbne",
         "loop:   nop\n"
         "        dbne    d3,loop\n",
         0x4E, 0x71, 0x56, 0xCB, 0xFF, 0xFC);

    /* --- quick ops --- */
    CASE("addq.l abs.w", "addq.l #1,$3000\n", 0x52, 0xB8, 0x30, 0x00);
    CASE("addq.l abs.l", "addq.l #1,$FF8240\n", 0x52, 0xB9, 0x00, 0xFF, 0x82, 0x40);
    CASE("subq.w #8",    "subq.w #8,d0\n", 0x51, 0x40);
    CASE("addq.b (a0)",  "addq.b #3,(a0)\n", 0x56, 0x10);
    CASE("subq.l -(a7)", "subq.l #2,-(a7)\n", 0x55, 0xA7);

    /* --- immediate group --- */
    CASE("addi.l",  "addi.l #1,d0\n", 0x06, 0x80, 0x00, 0x00, 0x00, 0x01);
    CASE("cmpi.w",  "cmpi.w #$1234,d3\n", 0x0C, 0x43, 0x12, 0x34);
    CASE("ori.b",   "ori.b #$FF,d0\n", 0x00, 0x00, 0x00, 0xFF);
    CASE("andi.w abs.l", "andi.w #$0F00,$FF8240\n",
         0x02, 0x79, 0x0F, 0x00, 0x00, 0xFF, 0x82, 0x40);
    CASE("eori.l",  "eori.l #$FF,d2\n", 0x0A, 0x82, 0x00, 0x00, 0x00, 0xFF);
    CASE("subi.w",  "subi.w #4,(a1)\n", 0x04, 0x51, 0x00, 0x04);

    /* --- register binary ops --- */
    CASE("cmp.w",  "cmp.w d0,d1\n", 0xB2, 0x40);
    CASE("add.l",  "add.l d0,d1\n", 0xD2, 0x80);
    CASE("sub.w",  "sub.w d0,d1\n", 0x92, 0x40);
    CASE("and.l",  "and.l d0,d1\n", 0xC2, 0x80);
    CASE("or.w",   "or.w d0,d1\n", 0x82, 0x40);
    CASE("eor.l",  "eor.l d0,d1\n", 0xB1, 0x81);
    CASE("add mem",  "add.w (a0),d2\n", 0xD4, 0x50);
    CASE("sub mem2", "sub.l d3,(a1)\n", 0x97, 0x91);
    CASE("adda.w", "adda.w d0,a1\n", 0xD2, 0xC0);
    CASE("adda.l", "adda.l d0,a1\n", 0xD3, 0xC0);
    CASE("suba.l", "suba.l #4,a0\n", 0x91, 0xFC, 0x00, 0x00, 0x00, 0x04);
    CASE("cmpa.w", "cmpa.w (a0),a2\n", 0xB4, 0xD0);

    /* --- unary / misc --- */
    CASE("clr.l",  "clr.l d0\n", 0x42, 0x80);
    CASE("not.w",  "not.w d1\n", 0x46, 0x41);
    CASE("neg.l",  "neg.l d2\n", 0x44, 0x82);
    CASE("negx.b", "negx.b d3\n", 0x40, 0x03);
    CASE("tst.b",  "tst.b d3\n", 0x4A, 0x03);
    CASE("tst.w a", "tst.w a0\n", 0x4A, 0x48);
    CASE("swap",   "swap d0\n", 0x48, 0x40);
    CASE("ext.w",  "ext.w d0\n", 0x48, 0x80);
    CASE("ext.l",  "ext.l d1\n", 0x48, 0xC1);
    CASE("jmp abs.w", "jmp $1234\n", 0x4E, 0xF8, 0x12, 0x34);
    CASE("jmp (a0)",  "jmp (a0)\n", 0x4E, 0xD0);
    CASE("jsr (a0)",  "jsr (a0)\n", 0x4E, 0x90);
    CASE("jsr abs.l", "jsr $FF8240\n", 0x4E, 0xB9, 0x00, 0xFF, 0x82, 0x40);
    CASE("trap",   "trap #5\n", 0x4E, 0x45);
    CASE("stop",   "stop #$2000\n", 0x4E, 0x72, 0x20, 0x00);
    CASE("system", "rte\nrts\nnop\nreset\nrtr\ntrapv\nillegal\n",
         0x4E, 0x73, 0x4E, 0x75, 0x4E, 0x71, 0x4E, 0x70,
         0x4E, 0x77, 0x4E, 0x76, 0x4A, 0xFC);

    /* --- scc --- */
    CASE("sne",   "sne d0\n", 0x56, 0xC0);
    CASE("seq",   "seq (a0)\n", 0x57, 0xD0);
    CASE("st",    "st d7\n", 0x50, 0xC7);
    CASE("scc",   "scc $1234\n", 0x54, 0xF8, 0x12, 0x34);

    /* --- milestone 2: shifts / rotates --- */
    CASE("asl.w d1,d0",  "asl.w d1,d0\n", 0xE3, 0x60);
    CASE("asl #3,d2",    "asl #3,d2\n", 0xE7, 0x42);
    CASE("lsr.l #4,d2",  "lsr.l #4,d2\n", 0xE8, 0x8A);
    CASE("asr.b #8,d0",  "asr.b #8,d0\n", 0xE0, 0x00);
    CASE("rol.w d0,d1",  "rol.w d0,d1\n", 0xE1, 0x79);
    CASE("asl (a1)",     "asl (a1)\n", 0xE1, 0xD1);
    CASE("roxr (a0)",    "roxr (a0)\n", 0xE4, 0xD0);

    /* --- movem --- */
    CASE("movem.l all -(sp)", "movem.l d0-d7/a0-a7,-(sp)\n",
         0x48, 0xE7, 0xFF, 0xFF);
    CASE("movem.l d0 -(sp)",  "movem.l d0,-(sp)\n", 0x48, 0xE7, 0x80, 0x00);
    CASE("movem.l (sp)+ all", "movem.l (sp)+,d0-d7/a0-a7\n",
         0x4C, 0xDF, 0xFF, 0xFF);
    CASE("movem.w d0-d1,(a0)", "movem.w d0-d1,(a0)\n", 0x48, 0x90, 0x00, 0x03);
    CASE("movem.l d0-d2/a0,(a0)", "movem.l d0-d2/a0,(a0)\n", 0x48, 0xD0, 0x01, 0x07);
    CASE("movem.l d0-d2/a0,-(sp)", "movem.l d0-d2/a0,-(sp)\n", 0x48, 0xE7, 0xE0, 0x80);

    /* --- bit ops --- */
    CASE("btst d0,d1",   "btst d0,d1\n", 0x01, 0x01);
    CASE("bchg d2,d3",   "bchg d2,d3\n", 0x05, 0x43);
    CASE("bclr d1,(a1)", "bclr d1,(a1)\n", 0x03, 0x91);
    CASE("bset #5,(a0)", "bset #5,(a0)\n", 0x08, 0xD0, 0x00, 0x05);
    CASE("btst #3,d0",   "btst #3,d0\n", 0x08, 0x00, 0x00, 0x03);
    CASE("btst #7,(a0)+", "btst #7,(a0)+\n", 0x08, 0x18, 0x00, 0x07);

    /* --- BCD / addx / subx / cmpm / chk / mul / div --- */
    CASE("abcd d0,d1",      "abcd d0,d1\n", 0xC3, 0x00);
    CASE("abcd -(a0),-(a1)", "abcd -(a0),-(a1)\n", 0xC3, 0x08);
    CASE("sbcd d2,d3",      "sbcd d2,d3\n", 0x87, 0x02);
    CASE("nbcd d0",         "nbcd d0\n", 0x48, 0x00);
    CASE("addx.w d0,d1",    "addx.w d0,d1\n", 0xD3, 0x40);
    CASE("subx.l -(a0),-(a1)", "subx.l -(a0),-(a1)\n", 0x93, 0x88);
    CASE("cmpm.b (a0)+,(a1)+", "cmpm.b (a0)+,(a1)+\n", 0xB3, 0x08);
    CASE("cmpm.l (a2)+,(a3)+", "cmpm.l (a2)+,(a3)+\n", 0xB7, 0x8A);
    CASE("chk d0,d1",       "chk d0,d1\n", 0x43, 0x80);
    CASE("chk.w d2,d0",     "chk.w d2,d0\n", 0x41, 0x82);
    CASE_FAIL("chk.l rejected (68020+)", "chk.l d2,d0\n");
    CASE("mulu d0,d1",      "mulu d0,d1\n", 0xC2, 0xC0);
    CASE("muls (a0),d3",    "muls (a0),d3\n", 0xC7, 0xD0);
    CASE("divu d1,d2",      "divu d1,d2\n", 0x84, 0xC1);
    CASE("divs (a0),d0",    "divs (a0),d0\n", 0x81, 0xD0);

    /* --- exg / link / unlk / pea / tas / move usp / ccr-sr --- */
    CASE("exg d0,d1",  "exg d0,d1\n", 0xC1, 0x41);
    CASE("exg a0,a1",  "exg a0,a1\n", 0xC1, 0x49);
    CASE("exg d0,a1",  "exg d0,a1\n", 0xC1, 0x89);
    CASE("link a6,#-8", "link a6,#-8\n", 0x4E, 0x56, 0xFF, 0xF8);
    CASE("unlk a6",    "unlk a6\n", 0x4E, 0x5E);
    CASE("pea (a0)",   "pea (a0)\n", 0x48, 0x50);
    CASE("tas d0",     "tas d0\n", 0x4A, 0xC0);
    CASE("move.l usp,a0", "move.l usp,a0\n", 0x4E, 0x68);
    CASE("move.l a0,usp", "move.l a0,usp\n", 0x4E, 0x60);
    CASE("ori #7,ccr", "ori #7,ccr\n", 0x00, 0x3C, 0x00, 0x07);
    CASE("andi #255,sr", "andi #255,sr\n", 0x02, 0x7C, 0x00, 0xFF);
    CASE("eori #1,ccr", "eori #1,ccr\n", 0x0A, 0x3C, 0x00, 0x01);

    /* --- directives: dcb / align / cnop --- */
    CASE("dcb.b 4,$FF", "dcb.b 4,$FF\n", 0xFF, 0xFF, 0xFF, 0xFF);
    CASE("dcb.w 2,$1234", "dcb.w 2,$1234\n", 0x12, 0x34, 0x12, 0x34);
    CASE("align 4", "dc.w 1\nalign 4\ndc.w 2\n", 0x00, 0x01, 0x00, 0x00, 0x00, 0x02);
    CASE("cnop 0,4", "dc.w 1\ncnop 0,4\n", 0x00, 0x01, 0x4E, 0x71);

    /* --- -O branch relaxation: unsuffixed bra becomes .s --- */
    {
        Asm a;
        asm_init(&a);
        a.diag = NULL;
        a.optimize = 1;
        if (asm_source(&a, "nop\nbra next\nnop\nnext: nop\n", "relax") != 0) {
            printf("FAIL relax: %s\n", a.errmsg);
            failures++;
        } else {
            /* nop(2) bra.s(2) nop(2) next: -> 60 02 */
            static const uint8_t exp[] = { 0x4E, 0x71, 0x60, 0x02, 0x4E, 0x71, 0x4E, 0x71 };
            if (a.img.size != sizeof exp || memcmp(a.img.data, exp, sizeof exp) != 0) {
                printf("FAIL relax: got %u bytes:", a.img.size);
                for (uint32_t i = 0; i < a.img.size && i < 16; i++) printf(" %02X", a.img.data[i]);
                printf("\n");
                failures++;
            }
        }
        asm_free(&a);
    }

    if (failures == 0) printf("test_encode: ALL PASS\n");
    return failures ? 1 : 0;
}
