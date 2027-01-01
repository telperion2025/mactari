/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_object.c — object mode (-c): sections, xdef/xref, relocations,
 * and the .o68 writer */
#include "asm68k.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void) {
    /* --- basic object: sections, symbols, relocs, object bytes --- */
    {
        Asm a;
        asm_init(&a);
        a.diag = NULL;
        a.object_mode = 1;
        int rc = asm_source(&a,
            "        section text\n"
            "        xdef _start\n"
            "        xref helper\n"
            "_start: move.l #msg,d0\n"     /* 20 3C + imm32 : ABS32 @2 */
            "        jsr helper\n"          /* 4E B9 + abs.l : ABS32 @8 */
            "        bra.s _start\n"        /* same section: resolved, no reloc */
            "        section data\n"
            "msg:    dc.b \"hi\",0\n", "t");
        CHECK(rc == 0);
        if (rc != 0) { printf("  error: %s\n", a.errmsg); asm_free(&a); return 1; }

        Symbol *s = asm_symbol(&a, "_start");
        CHECK(s && s->defined && s->section == O68_SEC_TEXT && s->value == 0);
        CHECK(s && (s->flags & O68_SYM_GLOBAL));
        s = asm_symbol(&a, "msg");
        CHECK(s && s->defined && s->section == O68_SEC_DATA && s->value == 0);
        CHECK(s && !(s->flags & O68_SYM_GLOBAL)); /* local */
        s = asm_symbol(&a, "helper");
        CHECK(s && !s->defined && s->section == O68_SEC_IMPORT);

        CHECK(a.nrelocs == 2);
        if (a.nrelocs == 2) {
            CHECK(a.relocs[0].section == O68_SEC_TEXT);
            CHECK(a.relocs[0].offset == 2);
            CHECK(a.relocs[0].type == R_ABS32);
            CHECK(!strcmp(a.relocs[0].sym, "msg"));
            CHECK(a.relocs[1].offset == 8);
            CHECK(a.relocs[1].type == R_ABS32);
            CHECK(!strcmp(a.relocs[1].sym, "helper"));
        }

        CHECK(a.sec_img[O68_SEC_TEXT].size == 14);
        uint8_t *t = a.sec_img[O68_SEC_TEXT].data;
        CHECK(t[0] == 0x20 && t[1] == 0x3C);         /* move.l #imm,d0 */
        CHECK(t[6] == 0x4E && t[7] == 0xB9);         /* jsr abs.l */
        CHECK(t[12] == 0x60 && t[13] == 0xF2);       /* bra.s -14 */
        CHECK(a.sec_img[O68_SEC_DATA].size == 3);
        CHECK(a.sec_img[O68_SEC_DATA].data[0] == 'h');

        /* .o68 writer: magic, version, counts */
        FILE *f = tmpfile();
        CHECK(f != NULL);
        CHECK(asm_write_obj(&a, f) == 0);
        uint8_t hdr[16];
        rewind(f);
        CHECK(fread(hdr, 1, 16, f) == 16);
        CHECK(hdr[0] == 'O' && hdr[1] == '6' && hdr[2] == '8' && hdr[3] == 0);
        CHECK(((hdr[4] << 8) | hdr[5]) == 1);        /* version */
        CHECK(((hdr[6] << 8) | hdr[7]) == 3);        /* sections */
        uint32_t nsyms = ((uint32_t)hdr[8] << 24) | ((uint32_t)hdr[9] << 16) |
                         ((uint32_t)hdr[10] << 8) | hdr[11];
        uint32_t nrels = ((uint32_t)hdr[12] << 24) | ((uint32_t)hdr[13] << 16) |
                         ((uint32_t)hdr[14] << 8) | hdr[15];
        CHECK(nsyms == 3);                            /* _start, msg, helper */
        CHECK(nrels == 2);
        fclose(f);
        asm_free(&a);
    }

    /* --- cross-section pc-relative -> PCREL16 reloc --- */
    {
        Asm a;
        asm_init(&a);
        a.diag = NULL;
        a.object_mode = 1;
        int rc = asm_source(&a,
            "        section text\n"
            "start:  move.l msg(pc),d0\n"   /* 20 3A + disp16 : PCREL16 @2 */
            "        bra.s start\n"          /* resolved locally */
            "        section data\n"
            "msg:    dc.l 0\n", "t");
        CHECK(rc == 0);
        CHECK(a.nrelocs == 1);
        if (a.nrelocs == 1) {
            CHECK(a.relocs[0].type == R_PCREL16);
            CHECK(a.relocs[0].offset == 2);
            CHECK(!strcmp(a.relocs[0].sym, "msg"));
        }
        CHECK(a.sec_img[O68_SEC_TEXT].size == 6);
        asm_free(&a);
    }

    /* --- bss reserves space but emits nothing --- */
    {
        Asm a;
        asm_init(&a);
        a.diag = NULL;
        a.object_mode = 1;
        int rc = asm_source(&a,
            "        section text\n"
            "        nop\n"
            "        section bss\n"
            "buf:    ds.w 10\n"
            "        ds.b 4\n", "t");
        CHECK(rc == 0);
        CHECK(a.sec_img[O68_SEC_TEXT].size == 2);
        CHECK(a.sec_img[O68_SEC_BSS].size == 0);
        CHECK(a.sec_pc[O68_SEC_BSS] == 24);
        asm_free(&a);
    }

    /* --- complex symbol expression is an error in object mode --- */
    {
        Asm a;
        asm_init(&a);
        a.diag = NULL;
        a.object_mode = 1;
        int rc = asm_source(&a,
            "        section text\n"
            "        section data\n"
            "m1:     dc.l 0\n"
            "m2:     dc.l 0\n"
            "        section text\n"
            "        move.l #m1+m2,d0\n", "t");
        CHECK(rc != 0);
        asm_free(&a);
    }

    /* --- section in flat mode is an error --- */
    {
        Asm a;
        asm_init(&a);
        a.diag = NULL;
        int rc = asm_source(&a, "section data\ndc.l 0\n", "t");
        CHECK(rc != 0);
        asm_free(&a);
    }

    /* --- flat mode still absolute (regression) --- */
    {
        Asm a;
        asm_init(&a);
        a.diag = NULL;
        int rc = asm_source(&a, "org $1000\nstart: nop\n", "t");
        CHECK(rc == 0);
        CHECK(a.img.base == 0x1000 && a.img.size == 2);
        Symbol *s = asm_symbol(&a, "start");
        CHECK(s && s->value == 0x1000 && s->section == O68_SEC_ABSOLUTE);
        asm_free(&a);
    }

    if (failures == 0) printf("test_object: ALL PASS\n");
    return failures ? 1 : 0;
}
