/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* m68k_ops.c — 68000 instruction decoder */
#include "machine.h"
#include <string.h>

static int sz(int s) { return s == 0 ? 1 : s == 1 ? 2 : 4; } /* encoding -> bytes */
static int is_supervisor(M68k *c);
static uint32_t smask(int size) { return size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu; }

#define EA(m, r, s) m68k_decode_ea_pub(c, m, r, s)

/* ---------- generic binary op helpers ---------- */
static uint32_t do_add(M68k *c, uint32_t s, uint32_t d, int size, int set_x) {
    uint32_t m = smask(size);
    if (set_x) {
        uint32_t r;
        /* emulate addx via flag-aware add */
        uint64_t full = (uint64_t)(s & m) + (uint64_t)(d & m) + (m68k_get_flag(c, SR_X) ? 1 : 0);
        r = (uint32_t)full & m;
        m68k_set_nzxc_add(c, s, d, r, size, 1);
        return r;
    }
    uint64_t full = (uint64_t)(s & m) + (uint64_t)(d & m);
    uint32_t r = (uint32_t)full & m;
    m68k_set_nzxc_add(c, s, d, r, size, 0);
    return r;
}
static uint32_t do_sub(M68k *c, uint32_t s, uint32_t d, int size, int set_x) {
    uint32_t m = smask(size);
    uint64_t full = (uint64_t)(d & m) - (uint64_t)(s & m) - ((m68k_get_flag(c, SR_X) && set_x) ? 1 : 0);
    uint32_t r = (uint32_t)full & m;
    m68k_set_nzxc_sub(c, s, d, r, size, set_x);
    return r;
}
static uint32_t do_logic(M68k *c, uint32_t r, int size) {
    m68k_set_flag(c, SR_V, 0); m68k_set_flag(c, SR_C, 0);
    m68k_set_nz(c, r, size);
    return r;
}

/* forward decls (static so LTO can inline them into the dispatcher) */
static void op_immediate(M68k *c, uint16_t op);
static void op_move_byte(M68k *c, uint16_t op);
static void op_move_long_word(M68k *c, uint16_t op, int top);
static void op_misc(M68k *c, uint16_t op);
static void op_addq_subq_scc_dbcc(M68k *c, uint16_t op);
static void op_branch(M68k *c, uint16_t op);
static void op_moveq(M68k *c, uint16_t op);
static void op_or_div_addx(M68k *c, uint16_t op);
static void op_sub(M68k *c, uint16_t op);
static void op_eor_cmp_chk(M68k *c, uint16_t op);
static void op_and_mul_eor(M68k *c, uint16_t op);
static void op_add(M68k *c, uint16_t op);
static void op_shift(M68k *c, uint16_t op);
static void move_generic(M68k *c, uint16_t op, int size);

/* ============================================================
   Main decoder — computed-goto dispatch on Apple Silicon/GCC
   ============================================================ */
void m68k_decode_ops(M68k *c, uint16_t op) {
    int top = op >> 12;

#if defined(__GNUC__) || defined(__clang__)
    static void *const dispatch[16] = {
        &&L0, &&L1, &&L2, &&L3, &&L4, &&L5, &&L6, &&L7,
        &&L8, &&L9, &&LA, &&LB, &&LC, &&LD, &&LE, &&LF
    };
    goto *dispatch[top];
L0: op_immediate(c, op); return;
L1: op_move_byte(c, op); return;
L2: op_move_long_word(c, op, 2); return;
L3: op_move_long_word(c, op, 3); return;
L4: op_misc(c, op); return;
L5: op_addq_subq_scc_dbcc(c, op); return;
L6: op_branch(c, op); return;
L7: op_moveq(c, op); return;
L8: op_or_div_addx(c, op); return;
L9: op_sub(c, op); return;
LA: m68k_raise_exception(c, 10); return; /* Line 1010 */
LB: op_eor_cmp_chk(c, op); return;
LC: op_and_mul_eor(c, op); return;
LD: op_add(c, op); return;
LE: op_shift(c, op); return;
LF: m68k_raise_exception(c, 11); return; /* Line 1111 */
#else
    if (top == 0xA) { m68k_raise_exception(c, 10); return; }
    if (top == 0xF) { m68k_raise_exception(c, 11); return; }
    switch (top) {
    case 0x0: op_immediate(c, op); return;
    case 0x1: op_move_byte(c, op); return;
    case 0x2: case 0x3: op_move_long_word(c, op, top); return;
    case 0x4: op_misc(c, op); return;
    case 0x5: op_addq_subq_scc_dbcc(c, op); return;
    case 0x6: op_branch(c, op); return;
    case 0x7: op_moveq(c, op); return;
    case 0x8: op_or_div_addx(c, op); return;
    case 0x9: op_sub(c, op); return;
    case 0xB: op_eor_cmp_chk(c, op); return;
    case 0xC: op_and_mul_eor(c, op); return;
    case 0xD: op_add(c, op); return;
    case 0xE: op_shift(c, op); return;
    }
#endif
}

/* ============================================================
   0x0xxx — immediate ops and static bit ops
   ============================================================ */
static void op_immediate(M68k *c, uint16_t op) {
    /* static bit ops: 0000 1000 kk.. (bits 11-8 = 1000) — bit number in next word */
    if ((op & 0x0F00) == 0x0800) {
        int kind = (op >> 6) & 3; /* 0=BTST 1=BCHG 2=BCLR 3=BSET */
        int mode = (op >> 3) & 7, reg = op & 7;
        uint16_t iw = m68k_fetch16(c);
        int bit = iw & 31;
        int esz = (mode == 0) ? 4 : 1; /* register direct -> long, else byte */
        if (mode != 0) bit &= 7; /* memory bit ops are byte-sized: bit number mod 8 */
        Ea e = EA(mode, reg, esz);
        uint32_t v = m68k_ea_read(c, &e, esz);
        int b = (int)((v >> bit) & 1);
        m68k_set_flag(c, SR_Z, !b);
        if (kind == 1) m68k_ea_write(c, &e, v ^ (1u << bit), esz);
        else if (kind == 2) m68k_ea_write(c, &e, v & ~(1u << bit), esz);
        else if (kind == 3) m68k_ea_write(c, &e, v | (1u << bit), esz);
        return;
    }
    /* dynamic bit ops: 0000 ddd 1 kk mmm rrr (bit 8 set, bit 11 clear) */
    if (op & 0x0100) {
        int kind = (op >> 6) & 3;
        int dn = (op >> 9) & 7;
        int mode = (op >> 3) & 7, reg = op & 7;
        int bit = (int)(c->d[dn] & 31);
        int esz = (mode == 0) ? 4 : 1;
        if (mode != 0) bit &= 7;
        Ea e = EA(mode, reg, esz);
        uint32_t v = m68k_ea_read(c, &e, esz);
        int b = (int)((v >> bit) & 1);
        m68k_set_flag(c, SR_Z, !b);
        if (kind == 1) m68k_ea_write(c, &e, v ^ (1u << bit), esz);
        else if (kind == 2) m68k_ea_write(c, &e, v & ~(1u << bit), esz);
        else if (kind == 3) m68k_ea_write(c, &e, v | (1u << bit), esz);
        return;
    }
    int sub = (op >> 9) & 7; /* 0=ORI 1=ANDI 2=SUBI 3=ADDI 5=EORI 6=CMPI */
    int size_code = (op >> 6) & 3;
    if (size_code == 3) size_code = 2;
    int size = sz(size_code);
    int mode = (op >> 3) & 7, reg = op & 7;

    /* immediate to CCR (0x003C/0x023C/0x0A3C) or SR (0x007C/0x027C/0x0A7C):
       ea field 111100 with size bits 00 = CCR (byte), 11 = SR (word, privileged) */
    if (mode == 7 && reg == 4 && (sub == 0 || sub == 1 || sub == 5)) {
        uint16_t imm = m68k_fetch16(c);
        if ((op & 0x00C0) == 0x00C0) {
            if (!is_supervisor(c)) { m68k_raise_exception(c, 8); return; }
            switch (sub) {
                case 0: c->sr |= imm; break;
                case 1: c->sr &= imm; break;
                default: c->sr ^= imm; break;
            }
        } else {
            uint8_t v = (uint8_t)imm;
            switch (sub) {
                case 0: c->sr = (c->sr & 0xFF00) | ((c->sr | v) & 0xFF); break;
                case 1: c->sr = (c->sr & 0xFF00) | ((c->sr & v) & 0xFF); break;
                default: c->sr = (c->sr & 0xFF00) | ((c->sr ^ v) & 0xFF); break;
            }
        }
        return;
    }

    uint32_t imm;
    if (size == 1) imm = m68k_fetch16(c) & 0xFF;
    else if (size == 2) imm = m68k_fetch16(c);
    else imm = m68k_fetch32(c);
    Ea e = EA(mode, reg, size);
    uint32_t old = m68k_ea_read(c, &e, size);
    uint32_t r = old;
    switch (sub) {
        case 0: r = do_logic(c, (old | imm) & smask(size), size); break; /* ORI */
        case 1: r = do_logic(c, (old & imm) & smask(size), size); break; /* ANDI */
        case 2: r = do_sub(c, imm, old, size, 0); break;                 /* SUBI */
        case 3: r = do_add(c, imm, old, size, 0); break;                 /* ADDI */
        case 6: (void)do_sub(c, imm, old, size, 0); break;               /* CMPI: flags only */
        case 5: r = do_logic(c, (old ^ imm) & smask(size), size); break; /* EORI */
        default: m68k_raise_exception(c, 4); return;                     /* illegal */
    }
    if (sub != 6) m68k_ea_write(c, &e, r, size);
}
/* ============================================================
   MOVE (byte/word/long)
   ============================================================ */
static void op_move_byte(M68k *c, uint16_t op) { move_generic(c, op, 1); }
static void op_move_long_word(M68k *c, uint16_t op, int top) { move_generic(c, op, top == 2 ? 4 : 2); }

/* ============================================================
   0x8xxx — OR / SBCD / DIVU / DIVS
   ============================================================ */
static void op_or_div_addx(M68k *c, uint16_t op) {
    int reg = (op >> 9) & 7;
    int mode = (op >> 3) & 7, sreg = op & 7;
    if ((op & 0x01C0) == 0x00C0) { /* DIVU.W <ea>,Dn — opmode 011 */
        Ea e = EA(mode, sreg, 2);
        uint32_t s = m68k_ea_read(c, &e, 2) & 0xFFFFu;
        if (s == 0) { m68k_raise_exception(c, 5); return; }
        uint32_t d = c->d[reg];
        uint32_t q = d / s, r = d % s;
        m68k_set_flag(c, SR_C, 0);
        if (q > 0xFFFFu) {
            m68k_set_flag(c, SR_V, 1); /* overflow: destination unchanged */
        } else {
            uint32_t res = (r << 16) | q;
            c->d[reg] = res;
            m68k_set_flag(c, SR_V, 0);
            m68k_set_flag(c, SR_N, (q & 0x8000u) != 0);
            m68k_set_flag(c, SR_Z, res == 0);
        }
        return;
    }
    if ((op & 0x01C0) == 0x01C0) { /* DIVS.W <ea>,Dn — opmode 111 */
        Ea e = EA(mode, sreg, 2);
        int32_t s = (int16_t)m68k_ea_read(c, &e, 2);
        if (s == 0) { m68k_raise_exception(c, 5); return; }
        int32_t d = (int32_t)c->d[reg]; /* full 32-bit signed dividend */
        m68k_set_flag(c, SR_C, 0);
        if (d == INT32_MIN && s == -1) { /* quotient 2^31 overflows 16 bits */
            m68k_set_flag(c, SR_V, 1);
            return;
        }
        int32_t q = d / s, r = d % s;
        if (q > 32767 || q < -32768) {
            m68k_set_flag(c, SR_V, 1); /* overflow: destination unchanged */
        } else {
            uint32_t res = ((uint32_t)(r & 0xFFFF) << 16) | (uint32_t)(q & 0xFFFF);
            c->d[reg] = res;
            m68k_set_flag(c, SR_V, 0);
            m68k_set_flag(c, SR_N, q < 0);
            m68k_set_flag(c, SR_Z, res == 0);
        }
        return;
    }
    if ((op & 0x0130) == 0x0100 || (op & 0x0138) == 0x0108) { /* SBCD */
        int dst = reg, srcr = sreg;
        if (mode == 0) {
            uint32_t a = c->d[srcr] & 0xFF, b = c->d[dst] & 0xFF;
            uint32_t r = b - a - (m68k_get_flag(c, SR_X) ? 1 : 0);
            uint8_t res = (uint8_t)r;
            /* BCD adjust */
            uint32_t lo = (b & 0xF) - (a & 0xF) - (m68k_get_flag(c, SR_X)?1:0);
            uint32_t x = 0;
            if ((int32_t)lo < 0) x = 6;
            uint32_t hi = (b >> 4) - (a >> 4) - ((int32_t)lo < 0 ? 1 : 0);
            if ((int32_t)hi < 0) { hi += 0xA0 >> 4; x += 0x60; }
            res = (uint8_t)((((b >> 4) - (a >> 4) - ((int32_t)lo<0?1:0) + 0x10) & 0xF) << 4 | (((b & 0xF) - (a & 0xF) - (m68k_get_flag(c,SR_X)?1:0) + 0x10) & 0xF));
            m68k_set_flag(c, SR_X, ((int32_t)r < 0));
            m68k_set_flag(c, SR_C, ((int32_t)r < 0));
            c->d[dst] = (c->d[dst] & 0xFFFFFF00u) | res;
            m68k_set_nz(c, res, 1);
            (void)x;
        }
        return;
    }
    /* OR */
    int size = sz((op >> 6) & 3);
    int dir = (op >> 8) & 1; /* 0: <ea>,Dn  1: Dn,<ea> */
    if (dir == 0) {
        Ea e = EA(mode, sreg, size);
        uint32_t s = m68k_ea_read(c, &e, size);
        uint32_t r = do_logic(c, (c->d[reg] | s) & smask(size), size);
        c->d[reg] = (c->d[reg] & ~smask(size)) | r;
    } else {
        Ea e = EA(mode, sreg, size);
        uint32_t s = c->d[reg] & smask(size);
        uint32_t old = m68k_ea_read(c, &e, size);
        uint32_t r = do_logic(c, (old | s) & smask(size), size);
        m68k_ea_write(c, &e, r, size);
    }
}

/* ============================================================
   0x9xxx — SUB / SUBA / SUBX
   ============================================================ */
static void op_sub(M68k *c, uint16_t op) {
    int reg = (op >> 9) & 7;
    int mode = (op >> 3) & 7, sreg = op & 7;
    if ((op & 0x00C0) == 0x00C0) { /* SUBA: opmode bits 8-6 = x11 (011 word / 111 long) */
        int size = (op & 0x0100) ? 4 : 2;
        Ea e = EA(mode, sreg, size);
        uint32_t v = m68k_ea_read(c, &e, size);
        if (size == 2) v = (uint32_t)(int32_t)(int16_t)v;
        c->a[reg] -= v;
        return;
    }
    if ((op & 0x0130) == 0x0100) { /* SUBX */
        int size = sz((op >> 6) & 3);
        uint32_t s, d;
        if (mode == 0) { s = c->d[sreg] & smask(size); d = c->d[reg] & smask(size); }
        else {
            c->a[sreg] -= size; c->a[reg] -= size;
            s = (size==1)?m68k_read8(c, c->a[sreg]):(size==2)?m68k_read16(c, c->a[sreg]):m68k_read32(c, c->a[sreg]);
            d = (size==1)?m68k_read8(c, c->a[reg]):(size==2)?m68k_read16(c, c->a[reg]):m68k_read32(c, c->a[reg]);
        }
        uint32_t r = do_sub(c, s, d, size, 1);
        if (mode == 0) { uint32_t m = smask(size); c->d[reg] = (c->d[reg] & ~m) | r; }
        else { if (size==1) m68k_write8(c, c->a[reg], r); else if (size==2) m68k_write16(c, c->a[reg], r); else m68k_write32(c, c->a[reg], r); }
        return;
    }
    int size = sz((op >> 6) & 3);
    int dir = (op >> 8) & 1;
    if (dir == 0) {
        Ea e = EA(mode, sreg, size);
        uint32_t s = m68k_ea_read(c, &e, size);
        uint32_t d = c->d[reg] & smask(size);
        uint32_t r = do_sub(c, s, d, size, 0);
        c->d[reg] = (c->d[reg] & ~smask(size)) | r;
    } else {
        Ea e = EA(mode, sreg, size);
        uint32_t s = c->d[reg] & smask(size);
        uint32_t old = m68k_ea_read(c, &e, size);
        uint32_t r = do_sub(c, s, old, size, 0);
        m68k_ea_write(c, &e, r, size);
    }
}

/* ============================================================
   0xBxxx — EOR / CMP / CMPA / CMPM / CHK
   ============================================================ */
static void op_eor_cmp_chk(M68k *c, uint16_t op) {
    int reg = (op >> 9) & 7;
    int mode = (op >> 3) & 7, sreg = op & 7;
    /* NB: CHK is a 0x4xxx opcode (handled in op_misc); nothing here matches
       (op & 0x0180) == 0x0180 except CMPA/EOR/CMPM long forms, which have
       their own paths below. */
    if ((op & 0x00C0) == 0x00C0) { /* CMPA: opmode bits 8-6 = x11 */
        int size = (op & 0x0100) ? 4 : 2;
        Ea e = EA(mode, sreg, size);
        uint32_t v = m68k_ea_read(c, &e, size);
        if (size == 2) v = (uint32_t)(int32_t)(int16_t)v;
        (void)do_sub(c, v, c->a[reg], 4, 0);
        return;
    }
    if ((op & 0x0100) && mode == 1) { /* CMPM (Ay)+,(Ax)+: mode field is 001 */
        int size = sz((op >> 6) & 3);
        uint32_t s = (size==1)?m68k_read8(c, c->a[sreg]):(size==2)?m68k_read16(c, c->a[sreg]):m68k_read32(c, c->a[sreg]);
        c->a[sreg] += (sreg==7)?(size==1?2:size):size;
        uint32_t d = (size==1)?m68k_read8(c, c->a[reg]):(size==2)?m68k_read16(c, c->a[reg]):m68k_read32(c, c->a[reg]);
        c->a[reg] += (reg==7)?(size==1?2:size):size;
        (void)do_sub(c, s, d, size, 0);
        return;
    }
    if (op & 0x0100) { /* EOR Dn,<ea> */
        int size = sz((op >> 6) & 3);
        Ea e = EA(mode, sreg, size);
        uint32_t s = c->d[reg] & smask(size);
        uint32_t old = m68k_ea_read(c, &e, size);
        uint32_t r = do_logic(c, (old ^ s) & smask(size), size);
        m68k_ea_write(c, &e, r, size);
        return;
    }
    /* CMP <ea>,Dn */
    int size = sz((op >> 6) & 3);
    Ea e = EA(mode, sreg, size);
    uint32_t s = m68k_ea_read(c, &e, size);
    (void)do_sub(c, s, c->d[reg] & smask(size), size, 0);
}

/* ============================================================
   0xCxxx — AND / MULU / MULS / ABCD / EXG
   ============================================================ */
static void op_and_mul_eor(M68k *c, uint16_t op) {
    int reg = (op >> 9) & 7;
    int mode = (op >> 3) & 7, sreg = op & 7;
    int opmode = (op >> 6) & 7;
    if (opmode == 3 || opmode == 7) { /* MULU (011) / MULS (111) */
        if (mode == 1) { m68k_raise_exception(c, 4); return; } /* An direct illegal */
        Ea e = EA(mode, sreg, 2);
        uint32_t s = m68k_ea_read(c, &e, 2);
        if (opmode == 7) c->d[reg] = (uint32_t)((int32_t)(int16_t)s * (int32_t)(int16_t)c->d[reg]);
        else             c->d[reg] = (uint32_t)((uint32_t)(uint16_t)s * (uint32_t)(uint16_t)c->d[reg]);
        m68k_set_flag(c, SR_V, 0); m68k_set_flag(c, SR_C, 0);
        m68k_set_nz(c, c->d[reg], 4);
        return;
    }
    if (opmode == 4 && mode <= 1) { /* ABCD (opmode 100, mode 000=Dn / 001=-(An)) */
        uint32_t x = m68k_get_flag(c, SR_X) ? 1 : 0;
        uint32_t a, b;
        if (mode == 0) { a = c->d[sreg] & 0xFF; b = c->d[reg] & 0xFF; }
        else {
            c->a[sreg]--; c->a[reg]--;
            a = m68k_read8(c, c->a[sreg]);
            b = m68k_read8(c, c->a[reg]);
        }
        uint32_t lo = (b & 0xF) + (a & 0xF) + x;
        uint32_t carry = 0;
        if (lo > 9) { lo += 6; }
        uint32_t hi = (b >> 4) + (a >> 4) + (lo > 0xF ? 1 : 0);
        if (hi > 9) { hi += 6; carry = 1; }
        uint8_t res = (uint8_t)(((hi & 0xF) << 4) | (lo & 0xF));
        m68k_set_flag(c, SR_X, carry); m68k_set_flag(c, SR_C, carry);
        if (mode == 0) c->d[reg] = (c->d[reg] & 0xFFFFFF00u) | res;
        else           m68k_write8(c, c->a[reg], res);
        m68k_set_flag(c, SR_Z, res == 0 && m68k_get_flag(c, SR_Z));
        return;
    }
    if (opmode == 5 && mode == 0) { /* EXG Dn,Dm */
        uint32_t t = c->d[reg]; c->d[reg] = c->d[sreg]; c->d[sreg] = t;
        return;
    }
    if (opmode == 5 && mode == 1) { /* EXG An,Am */
        uint32_t t = c->a[reg]; c->a[reg] = c->a[sreg]; c->a[sreg] = t;
        return;
    }
    if (opmode == 6 && mode == 1) { /* EXG Dn,An */
        uint32_t t = c->d[reg]; c->d[reg] = c->a[sreg]; c->a[sreg] = t;
        return;
    }
    if (mode == 1 || (opmode == 6 && mode == 0)) { /* An direct / 0xC180: illegal */
        m68k_raise_exception(c, 4);
        return;
    }
    /* AND: opmode 000/001/010 = <ea>->Dn, 100/101/110 = Dn-><ea> */
    int size = sz(opmode & 3);
    int dir = opmode >> 2;
    if (dir == 0) {
        Ea e = EA(mode, sreg, size);
        uint32_t s = m68k_ea_read(c, &e, size);
        uint32_t r = do_logic(c, (c->d[reg] & s) & smask(size), size);
        c->d[reg] = (c->d[reg] & ~smask(size)) | r;
    } else {
        Ea e = EA(mode, sreg, size);
        uint32_t s = c->d[reg] & smask(size);
        uint32_t old = m68k_ea_read(c, &e, size);
        uint32_t r = do_logic(c, (old & s) & smask(size), size);
        m68k_ea_write(c, &e, r, size);
    }
}

/* ============================================================
   0xDxxx — ADD / ADDA / ADDX
   ============================================================ */
static void op_add(M68k *c, uint16_t op) {
    int reg = (op >> 9) & 7;
    int mode = (op >> 3) & 7, sreg = op & 7;
    if ((op & 0x00C0) == 0x00C0) { /* ADDA: opmode bits 8-6 = x11 */
        int size = (op & 0x0100) ? 4 : 2;
        Ea e = EA(mode, sreg, size);
        uint32_t v = m68k_ea_read(c, &e, size);
        if (size == 2) v = (uint32_t)(int32_t)(int16_t)v;
        c->a[reg] += v;
        return;
    }
    if ((op & 0x0130) == 0x0100) { /* ADDX */
        int size = sz((op >> 6) & 3);
        uint32_t s, d;
        if (mode == 0) { s = c->d[sreg] & smask(size); d = c->d[reg] & smask(size); }
        else {
            c->a[sreg] -= size; c->a[reg] -= size;
            s = (size==1)?m68k_read8(c, c->a[sreg]):(size==2)?m68k_read16(c, c->a[sreg]):m68k_read32(c, c->a[sreg]);
            d = (size==1)?m68k_read8(c, c->a[reg]):(size==2)?m68k_read16(c, c->a[reg]):m68k_read32(c, c->a[reg]);
        }
        uint32_t r = do_add(c, s, d, size, 1);
        if (mode == 0) { uint32_t m = smask(size); c->d[reg] = (c->d[reg] & ~m) | r; }
        else { if (size==1) m68k_write8(c, c->a[reg], r); else if (size==2) m68k_write16(c, c->a[reg], r); else m68k_write32(c, c->a[reg], r); }
        return;
    }
    int size = sz((op >> 6) & 3);
    int dir = (op >> 8) & 1;
    if (dir == 0) {
        Ea e = EA(mode, sreg, size);
        uint32_t s = m68k_ea_read(c, &e, size);
        uint32_t d = c->d[reg] & smask(size);
        uint32_t r = do_add(c, s, d, size, 0);
        c->d[reg] = (c->d[reg] & ~smask(size)) | r;
    } else {
        Ea e = EA(mode, sreg, size);
        uint32_t s = c->d[reg] & smask(size);
        uint32_t old = m68k_ea_read(c, &e, size);
        uint32_t r = do_add(c, s, old, size, 0);
        m68k_ea_write(c, &e, r, size);
    }
}

/* ============================================================
   0xExxx — shifts and rotates
   ============================================================ */
static void op_shift(M68k *c, uint16_t op) {
    int reg = op & 7;
    int size_code = (op >> 6) & 3;
    int size = sz(size_code);
    int type = (op >> 3) & 3; /* 0=AS 1=LS 2=ROX 3=RO */
    int dr = (op >> 8) & 1;   /* 0=right 1=left */
    int ir = (op >> 5) & 1;   /* 0=immediate count 1=register count */

    if ((op & 0x00C0) == 0x00C0) { /* memory shift: one bit only; type in bits 11-9 */
        int mode = (op >> 3) & 7, sreg = op & 7;
        Ea e = EA(mode, sreg, 2);
        uint32_t v = m68k_ea_read(c, &e, 2);
        uint32_t r;
        int real_type = (op >> 9) & 3;
        uint32_t m = 0xFFFF;
        if (dr) { /* left */
            if (real_type == 0) { /* ASL */
                m68k_set_flag(c, SR_C, (v & 0x8000) != 0);
                m68k_set_flag(c, SR_X, (v & 0x8000) != 0);
                r = (v << 1) & m;
                m68k_set_flag(c, SR_V, ((v ^ r) & 0x8000) != 0);
            } else if (real_type == 1) { /* LSL */
                m68k_set_flag(c, SR_C, (v & 0x8000) != 0); r = (v << 1) & m;
                m68k_set_flag(c, SR_X, (v & 0x8000) != 0);
                m68k_set_flag(c, SR_V, 0);
            } else if (real_type == 2) { /* ROXL */
                int x = m68k_get_flag(c, SR_X);
                m68k_set_flag(c, SR_C, (v & 0x8000) != 0);
                m68k_set_flag(c, SR_X, (v & 0x8000) != 0);
                r = ((v << 1) | x) & m;
            } else { /* ROL */
                int b = (v >> 15) & 1;
                m68k_set_flag(c, SR_C, b);
                r = ((v << 1) | b) & m;
            }
        } else {
            if (real_type == 0) { /* ASR */
                m68k_set_flag(c, SR_C, v & 1);
                m68k_set_flag(c, SR_X, v & 1);
                r = (v >> 1) | (v & 0x8000);
                m68k_set_flag(c, SR_V, 0);
            } else if (real_type == 1) { /* LSR */
                m68k_set_flag(c, SR_C, v & 1);
                m68k_set_flag(c, SR_X, v & 1);
                r = v >> 1;
                m68k_set_flag(c, SR_V, 0);
            } else if (real_type == 2) { /* ROXR */
                int x = m68k_get_flag(c, SR_X);
                m68k_set_flag(c, SR_C, v & 1);
                m68k_set_flag(c, SR_X, v & 1);
                r = (v >> 1) | (x ? 0x8000 : 0);
            } else { /* ROR */
                int b = v & 1;
                m68k_set_flag(c, SR_C, b);
                r = (v >> 1) | (b ? 0x8000 : 0);
            }
        }
        m68k_set_nz(c, r, 2);
        m68k_ea_write(c, &e, r, 2);
        return;
    }

    /* register shift/rotate */
    int count = ir ? (c->d[(op >> 9) & 7] & 63) : (((op >> 9) & 7) ? ((op >> 9) & 7) : 8);
    uint32_t v = c->d[reg] & smask(size);
    uint32_t r = v;
    int i;
    int real_type = type; /* 0=AS 1=LS 2=ROX 3=RO */
    uint32_t m = smask(size), sb = (size==1)?0x80u:(size==2)?0x8000u:0x80000000u;
    for (i = 0; i < count; i++) {
        int new_c = 0, x = m68k_get_flag(c, SR_X);
        if (dr) { /* left */
            if (real_type == 0) { /* ASL */
                new_c = (r & sb) != 0;
                r = (r << 1) & m;
                m68k_set_flag(c, SR_V, m68k_get_flag(c, SR_V) || (new_c != ((r & sb)!=0)));
            } else if (real_type == 1) { /* LSL */
                new_c = (r & sb) != 0; r = (r << 1) & m; m68k_set_flag(c, SR_V, 0);
            } else if (real_type == 2) { /* ROXL */
                new_c = (r & sb) != 0; r = ((r << 1) | x) & m;
                m68k_set_flag(c, SR_X, new_c);
            } else { /* ROL */
                new_c = (r & sb) != 0; r = ((r << 1) | new_c) & m;
            }
        } else { /* right */
            if (real_type == 0) { /* ASR */
                new_c = r & 1; r = (r >> 1) | (r & sb); m68k_set_flag(c, SR_V, 0);
            } else if (real_type == 1) { /* LSR */
                new_c = r & 1; r = r >> 1; m68k_set_flag(c, SR_V, 0);
            } else if (real_type == 2) { /* ROXR */
                new_c = r & 1; r = (r >> 1) | (x ? sb : 0);
                m68k_set_flag(c, SR_X, new_c);
            } else { /* ROR */
                new_c = r & 1; r = (r >> 1) | (new_c ? sb : 0);
            }
        }
        m68k_set_flag(c, SR_C, new_c);
        if (real_type != 3) /* AS/LS/ROX set X to the last bit shifted out; RO leaves X alone */
            m68k_set_flag(c, SR_X, new_c);
    }
    if (count == 0) m68k_set_flag(c, SR_V, 0);
    else if (real_type != 2) m68k_set_flag(c, SR_V, 0);
    m68k_set_nz(c, r, size);
    c->d[reg] = (c->d[reg] & ~m) | r;
}
/* ============================================================
   0x4xxx — misc: NEGX/CLR/NEG/NOT, MOVE SR/CCR, NBCD, SWAP,
             PEA, EXT, MOVEM, TST, TAS, LEA, JMP/JSR, LINK, TRAP,
             RTE/RTS/RTR/STOP/RESET/NOP, MOVE USP
   ============================================================ */
static int is_supervisor(M68k *c) { return (c->sr & SR_S) != 0; }

static void ea_unary(M68k *c, uint16_t op, int kind) {
    /* kind: 0=NEGX 1=CLR 2=NEG 3=NOT */
    int size = sz((op >> 6) & 3);
    int mode = (op >> 3) & 7, reg = op & 7;
    Ea e = EA(mode, reg, size);
    uint32_t old = m68k_ea_read(c, &e, size);
    uint32_t r;
    switch (kind) {
        case 0: r = do_sub(c, old, 0, size, 1); break; /* NEGX: 0 - old - X */
        case 1: r = 0; m68k_set_flag(c, SR_V,0); m68k_set_flag(c, SR_C,0); m68k_set_nz(c, 0, size); break;
        case 2: r = do_sub(c, old, 0, size, 0); break; /* NEG */
        case 3: r = do_logic(c, (~old) & smask(size), size); break; /* NOT */
        default: r = old;
    }
    m68k_ea_write(c, &e, r, size);
}

static void op_misc(M68k *c, uint16_t op) {
    int mode = (op >> 3) & 7, reg = op & 7;

    /* JMP / JSR */
    if ((op & 0xFFC0) == 0x4EC0) { Ea e = EA(mode, reg, 4); c->pc = e.is_reg ? c->a[reg] : e.addr; return; }
    if ((op & 0xFFC0) == 0x4E80) {
        Ea e = EA(mode, reg, 4);
        uint32_t target = e.is_reg ? c->a[reg] : e.addr;
        c->a[7] -= 4; /* a[7] is the live SP within a step */
        m68k_write32(c, c->a[7], c->pc);
        c->pc = target;
        return;
    }
    /* CHK.W <ea>,Dn : 0100 ddd 110 mmm rrr (bits 8-6 = 110, base $4180 —
       verified against Musashi; $4100-base is 68020+ CHK.L, not 68000).
       Previously masked at $4100, which made real CHK.W opcodes fall
       through to NEGX.L — found by disassembler round-trip validation. */
    {
        int m7 = (op >> 3) & 7, r7 = op & 7;
        if ((op & 0xF1C0) == 0x4180) {
            int dn = (op >> 9) & 7;
            Ea e = EA(m7, r7, 2);
            int32_t sv = (int32_t)(int16_t)m68k_ea_read(c, &e, 2);
            int32_t dv = (int32_t)(int16_t)c->d[dn];
            if (dv < 0 || dv > sv) { m68k_raise_exception(c, 6); return; }
            m68k_set_flag(c, SR_N, dv < 0);
            m68k_set_flag(c, SR_Z, dv == 0);
            m68k_set_flag(c, SR_V, 0); m68k_set_flag(c, SR_C, 0);
            return;
        }
    }
    /* LEA */
    if ((op & 0x01C0) == 0x01C0) {
        int areg = (op >> 9) & 7;
        Ea e = EA(mode, reg, 4);
        c->a[areg] = e.is_reg ? c->a[reg] : e.addr;
        return;
    }
    /* system: 0x4E7x / 0x4E5x / 0x4E4x */
    if ((op & 0xFFF0) == 0x4E40) { m68k_raise_exception(c, 32 + (op & 15)); return; } /* TRAP #n */
    switch (op & 0xFFF8) {
        case 0x4E50: { /* LINK An,#d (not privileged on 68000) */
            int16_t d = (int16_t)m68k_fetch16(c);
            uint32_t sp = c->a[7]; /* LINK: current sp (synced at step start) */
            m68k_write32(c, sp - 4, c->a[reg]);
            c->a[reg] = sp - 4;
            c->a[7] = sp - 4 + d;
            return;
        }
        case 0x4E58: { /* UNLK An (not privileged on 68000) */
            c->a[7] = c->a[reg];
            c->a[reg] = m68k_read32(c, c->a[7]);
            c->a[7] += 4;
            return;
        }
        case 0x4E60: { if (!is_supervisor(c)) { m68k_raise_exception(c, 8); return; } c->usp = c->a[reg]; return; }
        case 0x4E68: { if (!is_supervisor(c)) { m68k_raise_exception(c, 8); return; } c->a[reg] = c->usp; return; }
    }
    switch (op) {
        case 0x4E70: if (!is_supervisor(c)) { m68k_raise_exception(c, 8); return; } return; /* RESET */
        case 0x4E71: return; /* NOP */
        case 0x4E72: { /* STOP */
            if (!is_supervisor(c)) { m68k_raise_exception(c, 8); return; }
            uint16_t v = m68k_fetch16(c);
            c->sr = v;
            c->stopped = 1;
            return;
        }
        case 0x4E73: { /* RTE */
            if (!is_supervisor(c)) { m68k_raise_exception(c, 8); return; }
            uint32_t sp = c->a[7];
            uint16_t nsr = m68k_read16(c, sp); sp += 2;
            uint32_t npc = m68k_read32(c, sp); sp += 4;
            c->ssp = sp; /* SSP advances past the frame */
            c->sr = nsr;
            c->pc = npc;
            /* Returning to user mode: a7 comes from the preserved USP.
               Set it here so sync_a7_out does not clobber usp with the SSP. */
            c->a[7] = (nsr & SR_S) ? sp : c->usp;
            return;
        }
        case 0x4E75: { /* RTS */
            c->pc = m68k_read32(c, c->a[7]);
            c->a[7] += 4;
            return;
        }
        case 0x4E76: { /* TRAPV */
            if (m68k_get_flag(c, SR_V)) m68k_raise_exception(c, 7);
            return;
        }
        case 0x4E77: { /* RTR */
            uint16_t ccr = m68k_read16(c, c->a[7]);
            c->a[7] += 2;
            c->pc = m68k_read32(c, c->a[7]);
            c->a[7] += 4;
            c->sr = (c->sr & 0xFF00) | (ccr & 0xFF);
            return;
        }
    }
    /* MOVE from SR / to CCR / to SR (standard 68000 encodings:
       $40C0 from SR, $44C0 to CCR, $46C0 to SR; $42C0 is illegal on 68000) */
    if ((op & 0xFFC0) == 0x40C0) { Ea e = EA(mode, reg, 2); m68k_ea_write(c, &e, c->sr, 2); return; }
    if ((op & 0xFFC0) == 0x44C0) {
        /* MOVE to CCR: touches only the user byte, not privileged on 68000 */
        Ea e = EA(mode, reg, 2); uint16_t v = m68k_ea_read(c, &e, 2);
        c->sr = (c->sr & 0xFF00) | (v & 0xFF); return;
    }
    if ((op & 0xFFC0) == 0x46C0) {
        if (!is_supervisor(c)) { m68k_raise_exception(c, 8); return; }
        Ea e = EA(mode, reg, 2); c->sr = m68k_ea_read(c, &e, 2); return;
    }
    if ((op & 0xFFC0) == 0x42C0) { m68k_raise_exception(c, 4); return; } /* not on 68000 */
    /* NBCD / SWAP / PEA / EXT / MOVEM */
    if ((op & 0xFFC0) == 0x4800) { /* NBCD */
        Ea e = EA(mode, reg, 1);
        uint32_t old = m68k_ea_read(c, &e, 1);
        uint32_t x = m68k_get_flag(c, SR_X) ? 1 : 0;
        uint32_t lo = (0x9 - (old & 0xF) - (x && ((old & 0xF) == 0) ? 1 : 0));
        uint32_t r = 0x99 - old - x;
        uint8_t res = (uint8_t)r;
        m68k_set_flag(c, SR_X, r > 0xFF); m68k_set_flag(c, SR_C, r > 0xFF);
        (void)lo;
        m68k_ea_write(c, &e, res, 1);
        m68k_set_nz(c, res, 1);
        return;
    }
    if ((op & 0xFFF8) == 0x4840) { /* SWAP Dn */
        uint32_t v = c->d[reg];
        c->d[reg] = (v << 16) | (v >> 16);
        m68k_set_flag(c, SR_V, 0); m68k_set_flag(c, SR_C, 0);
        m68k_set_nz(c, c->d[reg], 4);
        return;
    }
    if ((op & 0xFFC0) == 0x4840 && (op & 0x38) != 0) { /* PEA (SWAP handled above) */
        Ea e = EA(mode, reg, 4);
        c->a[7] -= 4;
        m68k_write32(c, c->a[7], e.is_reg ? c->a[reg] : e.addr);
        return;
    }
    if ((op & 0xFFF8) == 0x4880 || (op & 0xFFF8) == 0x48C0) { /* EXT */
        if (((op >> 3) & 7) == 0) {
            if ((op & 0x0040)) c->d[reg] = (uint32_t)(int32_t)(int16_t)(c->d[reg] & 0xFFFF);
            else c->d[reg] = (uint32_t)(int8_t)(c->d[reg] & 0xFF);
            m68k_set_flag(c, SR_V, 0); m68k_set_flag(c, SR_C, 0);
            m68k_set_nz(c, c->d[reg], 4);
            return;
        }
        /* else MOVEM reg->mem */
    }
    if ((op & 0x4B80) == 0x4880 && mode != 0) {
        /* MOVEM: 0100 1 dr 1 ss mmm rrr — bit 7 always 1, size = bit 6 (0=.w, 1=.l).
           (mode 0 with these opcodes is EXT, handled above).
           Mask word: predecrement reverses the bit order (bit 15 = D0 .. bit 0 = A7);
           all other modes use bit 0 = D0 .. bit 7 = D7, bit 8 = A0 .. bit 15 = A7. */
        int dir = (op >> 10) & 1;      /* 1 = mem->reg */
        int size = (op & 0x40) ? 4 : 2;
        uint16_t mask = m68k_fetch16(c);
        if (!dir && mode == 4) {
            /* predecrement: A7 (bit 0) at the highest address, D0 (bit 15) at the lowest */
            for (int b = 0; b < 16; b++) {
                if (!(mask & (1u << b))) continue;
                c->a[reg] -= size;
                int r = 15 - b;
                uint32_t v = (r < 8) ? c->d[r] : c->a[r - 8];
                if (size == 2) m68k_write16(c, c->a[reg], (uint16_t)v);
                else           m68k_write32(c, c->a[reg], v);
            }
            return;
        }
        /* NB: do not use EA() here — mode 3 postincrement would advance An
           by one element at decode time; MOVEM advances by the total */
        uint32_t addr = c->a[reg];
        if (mode != 3 && mode != 4) {
            Ea e = EA(mode, reg, size);
            addr = e.addr;
        }
        if (!dir) {                    /* reg -> mem: D0 (bit 0) at the lowest address */
            for (int r = 0; r < 16; r++) {
                if (!(mask & (1u << r))) continue;
                uint32_t v = (r < 8) ? c->d[r] : c->a[r - 8];
                if (size == 2) m68k_write16(c, addr, (uint16_t)v);
                else           m68k_write32(c, addr, v);
                addr += size;
            }
        } else {                       /* mem -> reg: D0 (bit 0) from the lowest address */
            for (int r = 0; r < 16; r++) {
                if (!(mask & (1u << r))) continue;
                uint32_t v = (size == 2) ? m68k_read16(c, addr) : m68k_read32(c, addr);
                addr += size;
                if (size == 2) v = (uint32_t)(int32_t)(int16_t)v; /* word sign-extends */
                if (r < 8) c->d[r] = v; else c->a[r - 8] = v;
            }
        }
        if (mode == 3) c->a[reg] = addr; /* postincrement: total advance */
        return;
    }
    /* ILLEGAL */
    if (op == 0x4AFC) { m68k_raise_exception(c, 4); return; }
    /* TST / TAS */
    if ((op & 0xFF00) == 0x4A00) {
        if ((op & 0x00C0) == 0x00C0) { /* TAS */
            Ea e = EA(mode, reg, 1);
            uint32_t v = m68k_ea_read(c, &e, 1);
            m68k_set_flag(c, SR_V, 0); m68k_set_flag(c, SR_C, 0);
            m68k_set_nz(c, v, 1);
            m68k_ea_write(c, &e, v | 0x80, 1);
            return;
        }
        int size = sz((op >> 6) & 3);
        Ea e = EA(mode, reg, size);
        uint32_t v = m68k_ea_read(c, &e, size);
        m68k_set_flag(c, SR_V, 0); m68k_set_flag(c, SR_C, 0);
        m68k_set_nz(c, v, size);
        return;
    }
    /* NEGX/CLR/NEG/NOT */
    if ((op & 0xFE00) == 0x4000 || (op & 0xFE00) == 0x4200 || (op & 0xFE00) == 0x4400 || (op & 0xFE00) == 0x4600) {
        int kind = (op >> 9) & 3; /* 0=NEGX 1=CLR 2=NEG 3=NOT */
        ea_unary(c, op, kind);
        return;
    }
    /* ILLEGAL */
    m68k_raise_exception(c, 4);
}

static void move_generic(M68k *c, uint16_t op, int size) {
    int dst_reg = (op >> 9) & 7;
    int dst_mode = (op >> 6) & 7;
    /* source EA is encoded in low 6 bits: src mode = bits 5-3, src reg = bits 2-0 */
    int src_mode = (op >> 3) & 7, src_reg = op & 7;
    /* MOVE encoding: destination is (mode,reg) swapped: dst mode in bits 8-6, dst reg in bits 11-9 */
    Ea src = EA(src_mode, src_reg, size);
    uint32_t v = m68k_ea_read(c, &src, size);
    /* An destination (mode 1) is MOVEA: word sign-extends */
    Ea dst = EA(dst_mode, dst_reg, dst_mode == 1 ? 4 : size);
    if (dst_mode == 1 && size == 1) size = 2; /* MOVEA.B not valid; treat as word */
    m68k_ea_write(c, &dst, v, (dst_mode == 1) ? (size == 1 ? 2 : size) : size);
    /* flags: MOVE sets N/Z, clears V/C; MOVEA (An destination) affects no flags */
    if (dst_mode != 1) {
        m68k_set_flag(c, SR_V, 0); m68k_set_flag(c, SR_C, 0);
        m68k_set_nz(c, v, size);
    }
}

static void op_moveq(M68k *c, uint16_t op) {
    if (op & 0x0100) { m68k_raise_exception(c, 4); return; }
    int reg = (op >> 9) & 7;
    int8_t v = (int8_t)(op & 0xFF);
    c->d[reg] = (uint32_t)(int32_t)v;
    m68k_set_flag(c, SR_V, 0); m68k_set_flag(c, SR_C, 0);
    m68k_set_nz(c, c->d[reg], 4);
}

/* ============================================================
   0x5xxx — ADDQ/SUBQ/Scc/DBcc
   ============================================================ */
static void op_addq_subq_scc_dbcc(M68k *c, uint16_t op) {
    int mode = (op >> 3) & 7, reg = op & 7;
    int size = sz((op >> 6) & 3) ; if (((op >> 6) & 3) == 3) size = 4;
    int data = ((op >> 9) & 7); if (data == 0) data = 8;
    /* Scc: 0101 cccc 11 mmm rrr (mode != 1 or reg != 1); DBcc: mode bits == 001 */
    if ((op & 0x00C0) == 0x00C0) {
        int cc = (op >> 8) & 15;
        if (mode == 1) { /* DBcc Dn,disp */
            int16_t d = (int16_t)m68k_fetch16(c);
            if (!m68k_check_cc(c, cc)) {
                uint32_t v = (c->d[reg] & 0xFFFF) - 1;
                c->d[reg] = (c->d[reg] & 0xFFFF0000u) | (v & 0xFFFF);
                if ((int16_t)v != -1) c->pc = c->pc - 2 + d; /* loop */
                /* else fall through */
            }
            /* condition true: fall through, displacement consumed */
            return;
        }
        /* Scc */
        int val = m68k_check_cc(c, cc) ? 1 : 0;
        Ea e = EA(mode, reg, 1);
        m68k_ea_write(c, &e, val ? 0xFF : 0x00, 1);
        return;
    }
    /* ADDQ / SUBQ */
    int is_sub = (op & 0x0100) != 0;
    if (mode == 1) { /* ADDA/SUBA handled in 0x9/0xD; here ADDQ to An is ADDQ.A */
        uint32_t v = c->a[reg];
        c->a[reg] = is_sub ? v - data : v + data;
        return;
    }
    Ea e = EA(mode, reg, size);
    uint32_t old = m68k_ea_read(c, &e, size);
    uint32_t r = is_sub ? do_sub(c, data, old, size, 0) : do_add(c, data, old, size, 0);
    m68k_ea_write(c, &e, r, size);
}

/* ============================================================
   0x6xxx — BRA/BSR/Bcc
   ============================================================ */
static void op_branch(M68k *c, uint16_t op) {
    int cc = (op >> 8) & 15;
    int8_t d8 = (int8_t)(op & 0xFF);
    if (cc == 1) { /* BSR */
        if (d8 == 0) {
            int16_t d16 = (int16_t)m68k_fetch16(c);
            uint32_t ret = c->pc; /* after ext word */
            c->a[7] -= 4;
            m68k_write32(c, c->a[7], ret);
            c->pc = c->pc - 2 + d16;
        } else {
            uint32_t ret = c->pc;
            c->a[7] -= 4;
            m68k_write32(c, c->a[7], ret);
            c->pc = c->pc + d8;
        }
        return;
    }
    if (d8 == 0) {
        int16_t d16 = (int16_t)m68k_fetch16(c);
        if (m68k_check_cc(c, cc)) c->pc = c->pc - 2 + d16; /* base = address of ext word */
    } else {
        if (m68k_check_cc(c, cc)) c->pc = c->pc + d8; /* base = after opcode word */
    }
}
/* @@OPS_PART3@@ */
