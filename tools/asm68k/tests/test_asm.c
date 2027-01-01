/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_asm.c — directives, symbols, fixpoint convergence, error handling */
#include "asm68k.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static Asm a;

static void setup(void) {
    asm_init(&a);
    a.diag = NULL;
}

static int assemble(const char *src) {
    return asm_source(&a, src, "test");
}

/* expect successful assembly */
static void ok(const char *name, const char *src) {
    setup();
    if (assemble(src) != 0) {
        printf("FAIL %s: unexpected assembly error: %s\n", name, a.errmsg);
        failures++;
    }
    asm_free(&a);
}

/* expect assembly to fail */
static void bad(const char *name, const char *src) {
    setup();
    if (assemble(src) == 0) {
        printf("FAIL %s: expected an error, assembly succeeded\n", name);
        failures++;
    }
    asm_free(&a);
}

int main(void) {
    /* ---- org / image layout ---- */
    setup();
    CHECK(assemble("        org     $100\n"
                   "        dc.w    $1234\n") == 0);
    CHECK(a.img.base == 0x100);
    CHECK(a.img.size == 2);
    CHECK(a.img.data[0] == 0x12 && a.img.data[1] == 0x34);
    asm_free(&a);

    /* ---- dc variants ---- */
    setup();
    CHECK(assemble("dc.b \"Hi\",0\n"
                   "dc.w $BEEF\n"
                   "dc.l $12345678\n"
                   "dc  $42\n") == 0); /* bare dc = dc.w */
    CHECK(a.img.size == 3 + 2 + 4 + 2);
    CHECK(a.img.data[0] == 'H' && a.img.data[1] == 'i' && a.img.data[2] == 0);
    CHECK(a.img.data[3] == 0xBE && a.img.data[4] == 0xEF);
    CHECK(a.img.data[5] == 0x12 && a.img.data[8] == 0x78);
    CHECK(a.img.data[9] == 0x00 && a.img.data[10] == 0x42);
    asm_free(&a);

    /* ---- ds / even ---- */
    setup();
    CHECK(assemble("dc.b 1\n"
                   "even\n"
                   "ds.w 3\n"
                   "dc.b 2\n") == 0);
    CHECK(a.img.size == 2 + 6 + 1);
    CHECK(a.img.data[0] == 1 && a.img.data[1] == 0); /* even pad */
    CHECK(a.img.data[8] == 2);
    asm_free(&a);

    /* ---- equ / = / forward equ ---- */
    setup();
    CHECK(assemble("count   equ 5\n"
                   "x       = 3\n"
                   "        moveq   #count,d0\n"
                   "        moveq   #x,d1\n"
                   "        moveq   #later,d2\n"
                   "later   equ 7\n") == 0);
    CHECK(a.img.size == 6);
    CHECK(a.img.data[0] == 0x70 && a.img.data[1] == 0x05);
    CHECK(a.img.data[2] == 0x72 && a.img.data[3] == 0x03);
    CHECK(a.img.data[4] == 0x74 && a.img.data[5] == 0x07);
    asm_free(&a);

    /* ---- labels: with colon, without colon, local dots ---- */
    setup();
    CHECK(assemble("start:  nop\n"
                   "middle\n"
                   "        nop\n"
                   ".loop:  bra.s .loop\n") == 0);
    Symbol *s = asm_symbol(&a, "start");
    CHECK(s && s->defined && s->value == 0);
    s = asm_symbol(&a, "middle");
    CHECK(s && s->defined && s->value == 2);
    s = asm_symbol(&a, ".loop");
    CHECK(s && s->defined && s->value == 4);
    CHECK(a.img.size == 2 + 2 + 2);
    CHECK(a.img.data[4] == 0x60 && a.img.data[5] == 0xFE);
    asm_free(&a);

    /* ---- '*' is the line address ---- */
    setup();
    CHECK(assemble("        org $100\n"
                   "        dc.w *\n"
                   "        dc.w *+2\n") == 0);
    CHECK(a.img.data[0] == 0x01 && a.img.data[1] == 0x00);
    CHECK(a.img.data[2] == 0x01 && a.img.data[3] == 0x04); /* *+2 at $102 */
    asm_free(&a);

    /* ---- fixpoint: forward abs reference shrinks abs.l -> abs.w ---- */
    setup();
    CHECK(assemble("        move.l  #0,target\n"
                   "        ds.w    10\n"
                   "target: nop\n") == 0);
    /* converged layout: move.l #0,abs.w = 8 bytes, ds.w 10 = 20, target at 28 */
    s = asm_symbol(&a, "target");
    CHECK(s && s->defined && s->value == 28);
    CHECK(a.img.size == 30);
    CHECK(a.img.data[0] == 0x21 && a.img.data[1] == 0xFC); /* move.l #imm,abs.w */
    CHECK(a.img.data[6] == 0x00 && a.img.data[7] == 0x1C); /* abs.w = 28 */
    CHECK(a.img.data[28] == 0x4E && a.img.data[29] == 0x71);
    asm_free(&a);

    /* ---- vectors like the demo: org gaps are zero-filled ---- */
    setup();
    CHECK(assemble("        org $0\n"
                   "        dc.l $8000\n"
                   "        dc.l start\n"
                   "        org $70\n"
                   "        dc.l handler\n"
                   "        org $1000\n"
                   "start:  nop\n"
                   "        org $2000\n"
                   "handler: rte\n") == 0);
    CHECK(a.img.base == 0);
    CHECK(a.img.size == 0x2002);
    CHECK(a.img.data[0] == 0x00 && a.img.data[3] == 0x00); /* SSP $8000 */
    CHECK(a.img.data[4] == 0x00 && a.img.data[7] == 0x00); /* PC  $1000 */
    CHECK(a.img.data[6] == 0x10);
    CHECK(a.img.data[0x70] == 0x00 && a.img.data[0x73] == 0x00);
    CHECK(a.img.data[0x72] == 0x20);                        /* handler $2000 */
    CHECK(a.img.data[0x1000] == 0x4E && a.img.data[0x1001] == 0x71);
    CHECK(a.img.data[0x2000] == 0x4E && a.img.data[0x2001] == 0x73);
    CHECK(a.img.data[0x100] == 0);                          /* gap zero-fill */
    asm_free(&a);

    /* ---- case insensitivity of mnemonics/registers ---- */
    ok("case", "        MOVEQ   #1,D0\n"
               "        Move.W  D0,A1\n"
               "        BRA.S   *\n");

    /* ---- error cases ---- */
    bad("moveq range",     "moveq #300,d0\n");
    bad("move.b from an",  "move.b a0,d0\n");
    bad("move.b to an",    "move.b d0,a0\n");
    bad("undefined",       "move.l #0,nowhere\n");
    bad("dup label",       "foo: nop\nfoo: rts\n");
    bad("unknown mnem",    "frobnicate d0\n");
    bad("bad suffix",      "move.q d0,d1\n");
    bad("missing suffix",  "move d0,d1\n");
    bad("addq #0",         "addq.l #0,d0\n");
    bad("addq #9",         "addq.l #9,d0\n");
    bad("branch range",    "        bra.s   far\n"
                           "        ds.w    200\n"
                           "far:    nop\n");
    bad("short branch 0",  "        bra.s   next\n"
                           "next:   nop\n");
    bad("bad ea dst",      "move.l d0,1(pc)\n");
    bad("lea bad mode",    "lea d0,a0\n");
    bad("jmp immediate",   "jmp #4\n");
    bad("dc undefined",    "dc.w missing\n");
    bad("org undefined",   "org somewhere\n");
    bad("trap range",      "trap #16\n");
    bad("operand count",   "nop d0\n");
    bad("move imm imm",    "move.l #1,#2\n");
    bad("eor dir",         "eor.l (a0),d0\n");
    bad("cmp dir",         "cmp.l d0,(a0)\n");

    /* ---- end directive stops assembly ---- */
    setup();
    CHECK(assemble("        nop\n"
                   "        end\n"
                   "        this is garbage\n") == 0);
    CHECK(a.img.size == 2);
    asm_free(&a);

    if (failures == 0) printf("test_asm: ALL PASS\n");
    return failures ? 1 : 0;
}
