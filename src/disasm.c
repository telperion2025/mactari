/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* disasm.c — 68000 disassembler mirroring the emulator's own decoder
 * (src/m68k_ops.c) mask-for-mask, so the displayed instruction is always
 * the one the CPU will execute.  Reads memory directly (RAM/ROM only) so
 * disassembly never triggers I/O side effects.  Unrecognized encodings
 * are emitted as dc.w $XXXX. */
#include "disasm.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

typedef struct { Machine *m; uint32_t pc; uint32_t start; } DA;

static uint16_t dread16(Machine *m, uint32_t a) {
    a &= 0xFFFFFF;
    if (a < m->ram_size - 1) return (uint16_t)((m->ram[a] << 8) | m->ram[a + 1]);
    if (m->rom_loaded && a >= m->rom_base && a + 1 < m->rom_base + m->rom_size) {
        uint32_t o = a - m->rom_base;
        return (uint16_t)((m->rom[o] << 8) | m->rom[o + 1]);
    }
    return 0x4E71; /* nop filler for unmapped */
}

static uint16_t dfetch16(DA *d) {
    uint16_t v = dread16(d->m, d->pc);
    d->pc += 2;
    return v;
}

static void app(char *out, size_t cap, const char *fmt, ...) {
    size_t n = strlen(out);
    va_list ap;
    if (n >= cap) return;
    va_start(ap, fmt);
    vsnprintf(out + n, cap - n, fmt, ap);
    va_end(ap);
}

static int sz(int s) { return s == 0 ? 1 : s == 1 ? 2 : 4; } /* matches m68k_ops.c */

static const char *sizestr(int size) {
    return size == 1 ? ".b" : size == 2 ? ".w" : ".l";
}

/* format an EA; consumes extension words; size = operand size in bytes */
static void ea_str(DA *d, int mode, int reg, int size, char *out, size_t cap) {
    switch (mode) {
    case 0: app(out, cap, "d%d", reg); return;
    case 1: app(out, cap, "a%d", reg); return;
    case 2: app(out, cap, "(a%d)", reg); return;
    case 3: app(out, cap, "(a%d)+", reg); return;
    case 4: app(out, cap, "-(a%d)", reg); return;
    case 5: {
        int16_t disp = (int16_t)dfetch16(d);
        app(out, cap, "$%X(a%d)", (uint16_t)disp, reg);
        return;
    }
    case 6: {
        uint16_t ext = dfetch16(d);
        int xn = (ext >> 12) & 7;
        const char *xreg = (ext & 0x8000) ? "a" : "d";
        app(out, cap, "$%X(a%d,%s%d.%c)", (uint8_t)ext, reg, xreg, xn,
            (ext & 0x0800) ? 'l' : 'w');
        return;
    }
    case 7:
        switch (reg) {
        case 0: { int16_t v = (int16_t)dfetch16(d); app(out, cap, "$%X.w", (uint16_t)v); return; }
        case 1: {
            uint32_t v = ((uint32_t)dfetch16(d) << 16) | dfetch16(d);
            app(out, cap, "$%X.l", v);
            return;
        }
        case 2: {
            int16_t disp = (int16_t)dfetch16(d);
            app(out, cap, "$%X(pc)", (uint16_t)disp);
            return;
        }
        case 3: {
            uint16_t ext = dfetch16(d);
            int xn = (ext >> 12) & 7;
            const char *xreg = (ext & 0x8000) ? "a" : "d";
            app(out, cap, "$%X(pc,%s%d.%c)", (uint8_t)ext, xreg, xn,
                (ext & 0x0800) ? 'l' : 'w');
            return;
        }
        case 4: {
            uint32_t v;
            if (size == 1) v = dfetch16(d) & 0xFF;
            else if (size == 2) v = dfetch16(d);
            else v = ((uint32_t)dfetch16(d) << 16) | dfetch16(d);
            app(out, cap, "#$%X", v);
            return;
        }
        }
        break;
    }
    app(out, cap, "???");
}

/* movem register list: bit i = register i, except predecrement where
 * bit i = register 15-i (same convention as the CPU and asm68k) */
static void reglist_str(uint16_t mask, int predec, char *out, size_t cap) {
    int r = 0;
    int first = 1;
    out[0] = 0;
    while (r < 16) {
        int bit = predec ? 15 - r : r;
        int r0;
        if (!(mask & (1u << bit))) { r++; continue; }
        r0 = r;
        while (r + 1 < 16) {
            int nbit;
            if (r == 7) break; /* never merge D7 with A0 into one range */
            nbit = predec ? 15 - (r + 1) : (r + 1);
            if (!(mask & (1u << nbit))) break;
            r++;
        }
        if (!first) app(out, cap, "/");
        first = 0;
        if (r == r0) app(out, cap, "%c%d", r < 8 ? 'd' : 'a', r < 8 ? r : r - 8);
        else app(out, cap, "%c%d-%c%d", r0 < 8 ? 'd' : 'a', r0 < 8 ? r0 : r0 - 8,
                 r < 8 ? 'd' : 'a', r < 8 ? r : r - 8);
        r++;
    }
}

static const char *cc_name(int cc) {
    static const char *const names[16] = {
        "ra", "sr", "hi", "ls", "cc", "cs", "ne", "eq",
        "vc", "vs", "pl", "mi", "ge", "lt", "gt", "le"
    };
    return names[cc & 15];
}

/* ---- 0x0xxx: immediate ops and bit ops (mirrors op_immediate) ---- */
static void da_immediate(DA *d, uint16_t op, char *out, size_t cap) {
    int mode = (op >> 3) & 7, reg = op & 7;
    char ea[64]; ea[0] = 0;
    if ((op & 0x0F00) == 0x0800) { /* static bit ops */
        static const char *const kn[4] = { "btst", "bchg", "bclr", "bset" };
        int kind = (op >> 6) & 3;
        int bit = dfetch16(d) & 31;
        if (mode != 0) bit &= 7;
        ea_str(d, mode, reg, mode == 0 ? 4 : 1, ea, sizeof ea);
        app(out, cap, "%s #$%d,%s", kn[kind], bit, ea);
        return;
    }
    if (op & 0x0100) { /* dynamic bit ops */
        static const char *const kn[4] = { "btst", "bchg", "bclr", "bset" };
        int kind = (op >> 6) & 3;
        int dn = (op >> 9) & 7;
        ea_str(d, mode, reg, mode == 0 ? 4 : 1, ea, sizeof ea);
        app(out, cap, "%s d%d,%s", kn[kind], dn, ea);
        return;
    }
    {
        static const char *const names[8] = {
            "ori", "andi", "subi", "addi", "???", "eori", "cmpi", "???"
        };
        int sub = (op >> 9) & 7;
        int size_code = (op >> 6) & 3;
        int size;
        uint32_t imm;
        if (size_code == 3) size_code = 2; /* emulator quirk */
        size = sz(size_code);
        if (sub == 4 || sub == 7) { app(out, cap, "dc.w $%04X", op); return; }
        /* immediate to CCR (byte) or SR (word): ea field 111100 */
        if (mode == 7 && reg == 4 && (sub == 0 || sub == 1 || sub == 5)) {
            imm = dfetch16(d);
            if ((op & 0x00C0) == 0x00C0)
                app(out, cap, "%s #$%X,sr", names[sub], imm);
            else
                app(out, cap, "%s #$%X,ccr", names[sub], imm & 0xFF);
            return;
        }
        if (size == 1) imm = dfetch16(d) & 0xFF;
        else if (size == 2) imm = dfetch16(d);
        else imm = ((uint32_t)dfetch16(d) << 16) | dfetch16(d);
        ea_str(d, mode, reg, size, ea, sizeof ea);
        app(out, cap, "%s%s #$%X,%s", names[sub], sizestr(size), imm, ea);
        return;
    }
}

/* ---- 0x1/2/3: MOVE (mirrors move_generic) ---- */
static void da_move(DA *d, uint16_t op, int size, char *out, size_t cap) {
    int dst_reg = (op >> 9) & 7;
    int dst_mode = (op >> 6) & 7;
    int src_mode = (op >> 3) & 7, src_reg = op & 7;
    char src[64], dst[64];
    src[0] = dst[0] = 0;
    ea_str(d, src_mode, src_reg, size, src, sizeof src);
    ea_str(d, dst_mode, dst_reg, size, dst, sizeof dst);
    if (dst_mode == 1)
        app(out, cap, "movea%s %s,a%d", sizestr(size), src, dst_reg);
    else
        app(out, cap, "move%s %s,%s", sizestr(size), src, dst);
}

/* ---- 0x4xxx: misc (mirrors op_misc order exactly) ---- */
static void da_misc(DA *d, uint16_t op, char *out, size_t cap) {
    int mode = (op >> 3) & 7, reg = op & 7;
    char ea[64]; ea[0] = 0;

    if ((op & 0xFFC0) == 0x4EC0) { /* JMP */
        ea_str(d, mode, reg, 4, ea, sizeof ea);
        app(out, cap, "jmp %s", ea);
        return;
    }
    if ((op & 0xFFC0) == 0x4E80) { /* JSR */
        ea_str(d, mode, reg, 4, ea, sizeof ea);
        app(out, cap, "jsr %s", ea);
        return;
    }
    if ((op & 0xF1C0) == 0x4180) { /* CHK.W <ea>,Dn (68000 encoding) */
        ea_str(d, mode, reg, 2, ea, sizeof ea);
        app(out, cap, "chk %s,d%d", ea, (op >> 9) & 7);
        return;
    }
    if ((op & 0x01C0) == 0x01C0) { /* LEA */
        ea_str(d, mode, reg, 4, ea, sizeof ea);
        app(out, cap, "lea %s,a%d", ea, (op >> 9) & 7);
        return;
    }
    if ((op & 0xFFF0) == 0x4E40) { app(out, cap, "trap #$%X", op & 15); return; }
    switch (op & 0xFFF8) {
    case 0x4E50: { /* LINK */
        int16_t disp = (int16_t)dfetch16(d);
        app(out, cap, "link a%d,#$%X", reg, (uint16_t)disp);
        return;
    }
    case 0x4E58: app(out, cap, "unlk a%d", reg); return;
    case 0x4E60: app(out, cap, "move.l a%d,usp", reg); return;
    case 0x4E68: app(out, cap, "move.l usp,a%d", reg); return;
    }
    switch (op) {
    case 0x4E70: app(out, cap, "reset"); return;
    case 0x4E71: app(out, cap, "nop"); return;
    case 0x4E72: { int v = dfetch16(d); app(out, cap, "stop #$%X", v); return; }
    case 0x4E73: app(out, cap, "rte"); return;
    case 0x4E75: app(out, cap, "rts"); return;
    case 0x4E76: app(out, cap, "trapv"); return;
    case 0x4E77: app(out, cap, "rtr"); return;
    }
    if ((op & 0xFFC0) == 0x40C0) { /* MOVE from SR */
        ea_str(d, mode, reg, 2, ea, sizeof ea);
        app(out, cap, "move.w sr,%s", ea);
        return;
    }
    if ((op & 0xFFC0) == 0x44C0) { /* MOVE to CCR */
        ea_str(d, mode, reg, 2, ea, sizeof ea);
        app(out, cap, "move.w %s,ccr", ea);
        return;
    }
    if ((op & 0xFFC0) == 0x46C0) { /* MOVE to SR */
        ea_str(d, mode, reg, 2, ea, sizeof ea);
        app(out, cap, "move.w %s,sr", ea);
        return;
    }
    if ((op & 0xFFC0) == 0x42C0) { app(out, cap, "dc.w $%04X", op); return; }
    if ((op & 0xFFC0) == 0x4800) { /* NBCD */
        ea_str(d, mode, reg, 1, ea, sizeof ea);
        app(out, cap, "nbcd %s", ea);
        return;
    }
    if ((op & 0xFFF8) == 0x4840) { app(out, cap, "swap d%d", reg); return; }
    if ((op & 0xFFC0) == 0x4840 && (op & 0x38) != 0) { /* PEA */
        ea_str(d, mode, reg, 4, ea, sizeof ea);
        app(out, cap, "pea %s", ea);
        return;
    }
    if (((op & 0xFFF8) == 0x4880 || (op & 0xFFF8) == 0x48C0) && mode == 0) { /* EXT */
        app(out, cap, "ext%s d%d", (op & 0x0040) ? ".l" : ".w", reg);
        return;
    }
    if ((op & 0x4B80) == 0x4880 && mode != 0) { /* MOVEM */
        int dir = (op >> 10) & 1;
        int size = (op & 0x40) ? 4 : 2;
        uint16_t mask = dfetch16(d);
        char list[96], eas[64];
        list[0] = eas[0] = 0;
        reglist_str(mask, mode == 4, list, sizeof list);
        ea_str(d, mode, reg, size, eas, sizeof eas);
        if (dir) app(out, cap, "movem%s %s,%s", sizestr(size), eas, list);
        else     app(out, cap, "movem%s %s,%s", sizestr(size), list, eas);
        return;
    }
    if (op == 0x4AFC) { app(out, cap, "illegal"); return; }
    if ((op & 0xFF00) == 0x4A00) { /* TST / TAS */
        int szc = (op >> 6) & 3;
        if (szc == 3) {
            ea_str(d, mode, reg, 1, ea, sizeof ea);
            app(out, cap, "tas %s", ea);
        } else {
            ea_str(d, mode, reg, sz(szc), ea, sizeof ea);
            app(out, cap, "tst%s %s", sizestr(sz(szc)), ea);
        }
        return;
    }
    if ((op & 0xFE00) == 0x4000 || (op & 0xFE00) == 0x4200 ||
        (op & 0xFE00) == 0x4400 || (op & 0xFE00) == 0x4600) { /* NEGX/CLR/NEG/NOT */
        static const char *const kn[4] = { "negx", "clr", "neg", "not" };
        int kind = (op >> 9) & 3;
        int szc = (op >> 6) & 3;
        if (szc == 3) { app(out, cap, "dc.w $%04X", op); return; }
        ea_str(d, mode, reg, sz(szc), ea, sizeof ea);
        app(out, cap, "%s%s %s", kn[kind], sizestr(sz(szc)), ea);
        return;
    }
    app(out, cap, "dc.w $%04X", op);
}

/* ---- 0x5xxx: ADDQ/SUBQ/Scc/DBcc (mirrors op_addq_subq_scc_dbcc) ---- */
static void da_quick(DA *d, uint16_t op, char *out, size_t cap) {
    int mode = (op >> 3) & 7, reg = op & 7;
    int data = (op >> 9) & 7;
    char ea[64]; ea[0] = 0;
    if (data == 0) data = 8;
    if ((op & 0x00C0) == 0x00C0) {
        int cc = (op >> 8) & 15;
        if (mode == 1) { /* DBcc Dn,disp */
            int16_t disp = (int16_t)dfetch16(d);
            uint32_t target = d->pc - 2 + disp; /* base = address of ext word */
            app(out, cap, "db%s d%d,$%X", cc_name(cc), reg, target);
            return;
        }
        ea_str(d, mode, reg, 1, ea, sizeof ea);
        app(out, cap, "s%s %s", cc_name(cc), ea);
        return;
    }
    if (mode == 1) { /* ADDQ/SUBQ to An (always long) */
        app(out, cap, "%sq.l #$%d,a%d", (op & 0x0100) ? "sub" : "add", data, reg);
        return;
    }
    ea_str(d, mode, reg, sz((op >> 6) & 3), ea, sizeof ea);
    app(out, cap, "%sq%s #$%d,%s", (op & 0x0100) ? "sub" : "add",
        sizestr(sz((op >> 6) & 3)), data, ea);
}

/* ---- 0x6xxx: branches (mirrors op_branch: 8/16-bit only) ---- */
static void da_branch(DA *d, uint16_t op, char *out, size_t cap) {
    int cc = (op >> 8) & 15;
    int8_t d8 = (int8_t)(op & 0xFF);
    uint32_t target;
    if (d8 == 0) {
        int16_t d16 = (int16_t)dfetch16(d);
        target = d->pc - 2 + d16; /* base = address of ext word */
    } else {
        target = d->pc + d8; /* base = after opcode word */
    }
    if (cc == 0) app(out, cap, "bra.s $%X", target);
    else if (cc == 1) app(out, cap, "bsr.s $%X", target);
    else app(out, cap, "b%s.s $%X", cc_name(cc), target);
}

/* ---- 0x8xxx: OR/DIVU/DIVS/SBCD (mirrors op_or_div_addx) ---- */
static void da_or_div(DA *d, uint16_t op, char *out, size_t cap) {
    int reg = (op >> 9) & 7, mode = (op >> 3) & 7, sreg = op & 7;
    char ea[64]; ea[0] = 0;
    if ((op & 0x01C0) == 0x00C0) { /* DIVU */
        ea_str(d, mode, sreg, 2, ea, sizeof ea);
        app(out, cap, "divu %s,d%d", ea, reg);
        return;
    }
    if ((op & 0x01C0) == 0x01C0) { /* DIVS */
        ea_str(d, mode, sreg, 2, ea, sizeof ea);
        app(out, cap, "divs %s,d%d", ea, reg);
        return;
    }
    if ((op & 0x0130) == 0x0100 || (op & 0x0138) == 0x0108) { /* SBCD */
        if (mode == 0) app(out, cap, "sbcd d%d,d%d", sreg, reg);
        else app(out, cap, "sbcd -(a%d),-(a%d)", sreg, reg);
        return;
    }
    {
        int size = sz((op >> 6) & 3);
        int dir = (op >> 8) & 1;
        ea_str(d, mode, sreg, size, ea, sizeof ea);
        if (dir == 0) app(out, cap, "or%s %s,d%d", sizestr(size), ea, reg);
        else app(out, cap, "or%s d%d,%s", sizestr(size), reg, ea);
        return;
    }
}

/* ---- 0x9xxx: SUB/SUBA/SUBX (mirrors op_sub) ---- */
static void da_sub(DA *d, uint16_t op, char *out, size_t cap) {
    int reg = (op >> 9) & 7, mode = (op >> 3) & 7, sreg = op & 7;
    char ea[64]; ea[0] = 0;
    if ((op & 0x00C0) == 0x00C0) { /* SUBA */
        int size = (op & 0x0100) ? 4 : 2;
        ea_str(d, mode, sreg, size, ea, sizeof ea);
        app(out, cap, "suba%s %s,a%d", sizestr(size), ea, reg);
        return;
    }
    if ((op & 0x0130) == 0x0100) { /* SUBX */
        int size = sz((op >> 6) & 3);
        if (mode == 0) app(out, cap, "subx%s d%d,d%d", sizestr(size), sreg, reg);
        else app(out, cap, "subx%s -(a%d),-(a%d)", sizestr(size), sreg, reg);
        return;
    }
    {
        int size = sz((op >> 6) & 3);
        int dir = (op >> 8) & 1;
        ea_str(d, mode, sreg, size, ea, sizeof ea);
        if (dir == 0) app(out, cap, "sub%s %s,d%d", sizestr(size), ea, reg);
        else app(out, cap, "sub%s d%d,%s", sizestr(size), reg, ea);
        return;
    }
}

/* ---- 0xBxxx: CMP/EOR/CMPA/CMPM (mirrors op_eor_cmp_chk) ---- */
static void da_eor_cmp(DA *d, uint16_t op, char *out, size_t cap) {
    int reg = (op >> 9) & 7, mode = (op >> 3) & 7, sreg = op & 7;
    char ea[64]; ea[0] = 0;
    if ((op & 0x00C0) == 0x00C0) { /* CMPA */
        int size = (op & 0x0100) ? 4 : 2;
        ea_str(d, mode, sreg, size, ea, sizeof ea);
        app(out, cap, "cmpa%s %s,a%d", sizestr(size), ea, reg);
        return;
    }
    if ((op & 0x0100) && mode == 1) { /* CMPM (Ay)+,(Ax)+ */
        int size = sz((op >> 6) & 3);
        app(out, cap, "cmpm%s (a%d)+,(a%d)+", sizestr(size), sreg, reg);
        return;
    }
    if (op & 0x0100) { /* EOR Dn,<ea> */
        int size = sz((op >> 6) & 3);
        ea_str(d, mode, sreg, size, ea, sizeof ea);
        app(out, cap, "eor%s d%d,%s", sizestr(size), reg, ea);
        return;
    }
    {
        int size = sz((op >> 6) & 3);
        ea_str(d, mode, sreg, size, ea, sizeof ea);
        app(out, cap, "cmp%s %s,d%d", sizestr(size), ea, reg);
        return;
    }
}

/* ---- 0xCxxx: AND/MULU/MULS/ABCD/EXG (mirrors op_and_mul_eor) ---- */
static void da_and_mul(DA *d, uint16_t op, char *out, size_t cap) {
    int reg = (op >> 9) & 7, mode = (op >> 3) & 7, sreg = op & 7;
    int opmode = (op >> 6) & 7;
    char ea[64]; ea[0] = 0;
    if (opmode == 3 || opmode == 7) { /* MULU / MULS */
        ea_str(d, mode, sreg, 2, ea, sizeof ea);
        app(out, cap, "%s %s,d%d", opmode == 7 ? "muls" : "mulu", ea, reg);
        return;
    }
    if (opmode == 4 && mode <= 1) { /* ABCD */
        if (mode == 0) app(out, cap, "abcd d%d,d%d", sreg, reg);
        else app(out, cap, "abcd -(a%d),-(a%d)", sreg, reg);
        return;
    }
    if (opmode == 5 && mode == 0) { app(out, cap, "exg d%d,d%d", reg, sreg); return; }
    if (opmode == 5 && mode == 1) { app(out, cap, "exg a%d,a%d", reg, sreg); return; }
    if (opmode == 6 && mode == 1) { app(out, cap, "exg d%d,a%d", reg, sreg); return; }
    if (mode == 1 || (opmode == 6 && mode == 0)) { app(out, cap, "dc.w $%04X", op); return; }
    {
        int size = sz(opmode & 3);
        ea_str(d, mode, sreg, size, ea, sizeof ea);
        if (opmode < 4) app(out, cap, "and%s %s,d%d", sizestr(size), ea, reg);
        else app(out, cap, "and%s d%d,%s", sizestr(size), reg, ea);
        return;
    }
}

/* ---- 0xDxxx: ADD/ADDA/ADDX (mirrors op_add) ---- */
static void da_add(DA *d, uint16_t op, char *out, size_t cap) {
    int reg = (op >> 9) & 7, mode = (op >> 3) & 7, sreg = op & 7;
    char ea[64]; ea[0] = 0;
    if ((op & 0x00C0) == 0x00C0) { /* ADDA */
        int size = (op & 0x0100) ? 4 : 2;
        ea_str(d, mode, sreg, size, ea, sizeof ea);
        app(out, cap, "adda%s %s,a%d", sizestr(size), ea, reg);
        return;
    }
    if ((op & 0x0130) == 0x0100) { /* ADDX */
        int size = sz((op >> 6) & 3);
        if (mode == 0) app(out, cap, "addx%s d%d,d%d", sizestr(size), sreg, reg);
        else app(out, cap, "addx%s -(a%d),-(a%d)", sizestr(size), sreg, reg);
        return;
    }
    {
        int size = sz((op >> 6) & 3);
        int dir = (op >> 8) & 1;
        ea_str(d, mode, sreg, size, ea, sizeof ea);
        if (dir == 0) app(out, cap, "add%s %s,d%d", sizestr(size), ea, reg);
        else app(out, cap, "add%s d%d,%s", sizestr(size), reg, ea);
        return;
    }
}

/* ---- 0xExxx: shifts/rotates (mirrors op_shift) ---- */
static void da_shift(DA *d, uint16_t op, char *out, size_t cap) {
    int reg = op & 7;
    char ea[64]; ea[0] = 0;
    if ((op & 0x00C0) == 0x00C0) { /* memory shift: one bit, word */
        static const char *const kn[4] = { "as", "ls", "rox", "ro" };
        int real_type = (op >> 9) & 3;
        int dr = (op >> 8) & 1;
        int mode = (op >> 3) & 7, sreg = op & 7;
        ea_str(d, mode, sreg, 2, ea, sizeof ea);
        app(out, cap, "%s%c.w %s", kn[real_type], dr ? 'l' : 'r', ea);
        return;
    }
    {
        static const char *const kn[4] = { "as", "ls", "rox", "ro" };
        int type = (op >> 3) & 3;
        int dr = (op >> 8) & 1;
        int ir = (op >> 5) & 1;
        int size = sz((op >> 6) & 3);
        int count = (op >> 9) & 7;
        if (ir)
            app(out, cap, "%s%c%s d%d,d%d", kn[type], dr ? 'l' : 'r',
                sizestr(size), count, reg);
        else {
            if (count == 0) count = 8;
            app(out, cap, "%s%c%s #$%d,d%d", kn[type], dr ? 'l' : 'r',
                sizestr(size), count, reg);
        }
        return;
    }
}

int disasm_one(Machine *m, uint32_t pc, char *out, size_t cap) {
    DA d;
    uint16_t op;
    if (cap == 0) return 0;
    out[0] = 0;
    d.m = m; d.pc = pc & 0xFFFFFF; d.start = d.pc;
    op = dfetch16(&d);
    switch (op >> 12) {
    case 0x0: da_immediate(&d, op, out, cap); break;
    case 0x1: da_move(&d, op, 1, out, cap); break;
    case 0x2: da_move(&d, op, 4, out, cap); break;
    case 0x3: da_move(&d, op, 2, out, cap); break;
    case 0x4: da_misc(&d, op, out, cap); break;
    case 0x5: da_quick(&d, op, out, cap); break;
    case 0x6: da_branch(&d, op, out, cap); break;
    case 0x7: {
        if (op & 0x0100) { app(out, cap, "dc.w $%04X", op); break; }
        app(out, cap, "moveq #$%d,d%d", (int8_t)(op & 0xFF), (op >> 9) & 7);
        break;
    }
    case 0x8: da_or_div(&d, op, out, cap); break;
    case 0x9: da_sub(&d, op, out, cap); break;
    case 0xB: da_eor_cmp(&d, op, out, cap); break;
    case 0xC: da_and_mul(&d, op, out, cap); break;
    case 0xD: da_add(&d, op, out, cap); break;
    case 0xE: da_shift(&d, op, out, cap); break;
    default: app(out, cap, "dc.w $%04X", op); break;
    }
    return (int)(d.pc - d.start);
}
