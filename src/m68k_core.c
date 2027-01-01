/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* m68k_core.c — 68000 state, exceptions, main step, EA decode, flags */
#include "machine.h"
#include <string.h>
#include <stdlib.h>

/* ---------- bus wrappers with cycle counting ---------- */
static void add_cycles(M68k *c, int n) { c->cycles += n; if (c->m) c->m->cycles += n; }

uint8_t m68k_read8(M68k *c, uint32_t a)  { add_cycles(c, 4); return bus_read8(c->m, a); }
uint16_t m68k_read16(M68k *c, uint32_t a) { add_cycles(c, 4); return bus_read16(c->m, a & ~1u); }
uint32_t m68k_read32(M68k *c, uint32_t a) { add_cycles(c, 8); uint32_t h = bus_read16(c->m, a & ~1u); uint32_t l = bus_read16(c->m, (a & ~1u) + 2); return (h << 16) | l; }
void m68k_write8 (M68k *c, uint32_t a, uint8_t v)  { add_cycles(c, 4); bus_write8(c->m, a, v); }
void m68k_write16(M68k *c, uint32_t a, uint16_t v){ add_cycles(c, 4); bus_write16(c->m, a & ~1u, v); }
void m68k_write32(M68k *c, uint32_t a, uint32_t v){ add_cycles(c, 8); bus_write16(c->m, a & ~1u, (uint16_t)(v >> 16)); bus_write16(c->m, (a & ~1u) + 2, (uint16_t)v); }

uint16_t m68k_fetch16(M68k *c) { uint16_t v = m68k_read16(c, c->pc); c->pc += 2; return v; }
uint32_t m68k_fetch32(M68k *c) { uint32_t v = m68k_read32(c, c->pc); c->pc += 4; return v; }

/* ---------- flags ---------- */
void m68k_set_flag(M68k *c, uint16_t mask, int on) {
    if (on) c->sr |= mask; else c->sr &= ~mask;
}
int m68k_get_flag(const M68k *c, uint16_t mask) { return (c->sr & mask) != 0; }

static uint32_t mask_of(int size) { return size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu; }
static uint32_t sign_bit(int size) { return size == 1 ? 0x80u : size == 2 ? 0x8000u : 0x80000000u; }

void m68k_set_nz(M68k *c, uint32_t val, int size) {
    uint32_t m = mask_of(size);
    val &= m;
    m68k_set_flag(c, SR_Z, val == 0);
    m68k_set_flag(c, SR_N, (val & sign_bit(size)) != 0);
}

/* add: r = s + d (+x). size in {1,2,4} */
void m68k_set_nzxc_add(M68k *c, uint32_t s, uint32_t d, uint32_t r, int size, int use_x) {
    uint32_t m = mask_of(size), sb = sign_bit(size);
    uint64_t full = (uint64_t)(s & m) + (uint64_t)(d & m) + ((use_x && m68k_get_flag(c, SR_X)) ? 1 : 0);
    uint32_t res = (uint32_t)full & m;
    m68k_set_flag(c, SR_C, full > m);
    m68k_set_flag(c, SR_X, full > m);
    m68k_set_flag(c, SR_V, (~(s ^ d) & (s ^ res) & sb) != 0);
    m68k_set_nz(c, res, size);
}

/* sub: r = d - s (-x) */
void m68k_set_nzxc_sub(M68k *c, uint32_t s, uint32_t d, uint32_t r, int size, int use_x) {
    uint32_t m = mask_of(size), sb = sign_bit(size);
    uint64_t full = (uint64_t)(d & m) - (uint64_t)(s & m) - ((use_x && m68k_get_flag(c, SR_X)) ? 1 : 0);
    uint32_t res = (uint32_t)full & m;
    m68k_set_flag(c, SR_C, (int64_t)full < 0);
    m68k_set_flag(c, SR_X, (int64_t)full < 0);
    m68k_set_flag(c, SR_V, ((s ^ d) & (d ^ res) & sb) != 0);
    m68k_set_nz(c, res, size);
}

uint32_t m68k_sign_extend(uint32_t v, int size) {
    if (size == 1) return (uint32_t)(int32_t)(int8_t)v;
    if (size == 2) return (uint32_t)(int32_t)(int16_t)v;
    return v;
}

/* ---------- condition codes ---------- */
int m68k_check_cc(M68k *c, int cc) {
    int N = m68k_get_flag(c, SR_N), Z = m68k_get_flag(c, SR_Z);
    int V = m68k_get_flag(c, SR_V), C = m68k_get_flag(c, SR_C);
    switch (cc & 15) {
        case 0: return 1;              /* T */
        case 1: return 0;              /* F */
        case 2: return !C && !Z;       /* HI */
        case 3: return C || Z;         /* LS */
        case 4: return !C;             /* CC/HS */
        case 5: return C;              /* CS/LO */
        case 6: return !Z;             /* NE */
        case 7: return Z;              /* EQ */
        case 8: return !V;             /* VC */
        case 9: return V;              /* VS */
        case 10: return !N;            /* PL */
        case 11: return N;             /* MI */
        case 12: return N == V;        /* GE */
        case 13: return N != V;        /* LT */
        case 14: return !Z && (N == V);/* GT */
        case 15: return Z || (N != V); /* LE */
    }
    return 0;
}

/* ---------- exceptions ---------- */
/* a[7] is the live stack pointer within a step (synced from/to usp/ssp at
   step boundaries by sync_a7_in/sync_a7_out), so pushes always use a[7]. */
static void push16(M68k *c, uint16_t v) {
    c->a[7] -= 2;
    m68k_write16(c, c->a[7], v);
}
static void push32(M68k *c, uint32_t v) {
    c->a[7] -= 4;
    m68k_write32(c, c->a[7], v);
}
void m68k_push32_pub(M68k *c, uint32_t v) { push32(c, v); } /* used by ops needing 32-bit push */

/* 68000: exception frames are always pushed on the supervisor stack.
   If the CPU was in user mode, switch SR and a7 to the SSP first (the USP
   is preserved untouched, as on real hardware). */
static void enter_supervisor_stack(M68k *c) {
    if (!(c->sr & SR_S)) {
        c->sr |= SR_S;
        c->a[7] = c->ssp;
    }
}

void m68k_raise_exception(M68k *c, int vec) {
    uint16_t old_sr = c->sr;
    if (vec < 24 && c->m && c->m->dbg_break_exception) {
        /* genuine exceptions only; interrupts (vec 24-31) don't stop */
        c->m->dbg_stop = DBG_STOP_EXCEPTION;
        dbg_log(c->m, DBG_EV_EXCEPTION, vec);
    }
    /* 68000 stacked PC: illegal/privilege/lineA/lineF stack the address of
       the offending instruction; all other exceptions stack the next PC. */
    uint32_t stack_pc = c->pc;
    if (vec == 4 || vec == 8 || vec == 10 || vec == 11) stack_pc = c->insn_pc;
    /* 68000 exception frame: 32-bit PC then 16-bit SR (SR ends up at sp) */
    enter_supervisor_stack(c);
    push32(c, stack_pc);
    push16(c, old_sr);
    c->sr |= SR_S;
    c->sr &= ~SR_T;
    if (vec >= 24 && vec <= 31) /* interrupts raise IPL to their level */
        c->sr = (c->sr & ~SR_IPL) | ((uint16_t)(vec - 24) << 8);
    uint32_t vaddr = (uint32_t)vec * 4;
    c->pc = m68k_read32(c, vaddr);
}

/* Bus error (vector 2): 68000 pushes an extended frame — SR, PC, instruction
   register, fault address, special status word (14 bytes total). */
void m68k_raise_bus_error(M68k *c, uint32_t pc) {
    Machine *m = c->m;
    uint32_t addr = m->bus_error_addr;
    if (m->dbg_break_exception) {
        m->dbg_stop = DBG_STOP_EXCEPTION;
        dbg_log(m, DBG_EV_BUS_ERROR, (int32_t)addr);
    }
    int write = m->bus_error_write;
    int size = m->bus_error_size;
    uint16_t old_sr = c->sr;
    m->bus_error_pending = 0;
    /* status word: function code in bits 15-13 (6 = supervisor program fetch
       when the fault address is the PC itself, else 5 = supervisor data),
       R/W in bit 10 (1 = read), transfer size in bits 9-8 */
    int fc = (addr == pc) ? 6 : 5;
    int rw = write ? 0 : 1;
    int sz = size == 1 ? 1 : size == 2 ? 2 : 3;
    uint16_t status = (uint16_t)((fc << 13) | (rw << 10) | (sz << 8));
    enter_supervisor_stack(c);
    push16(c, status);   /* SP+12 */
    push32(c, addr);     /* SP+8  */
    push16(c, 0);        /* SP+6  instruction register (not tracked) */
    push32(c, pc);       /* SP+2  */
    push16(c, old_sr);   /* SP+0  */
    c->sr |= SR_S;
    c->sr &= ~SR_T;
    c->sr = (c->sr & ~SR_IPL) | 0x0700; /* bus error raises IPL to 7 */
    c->pc = m68k_read32(c, 2 * 4);
}

/* ---------- reset ---------- */
void m68k_reset(M68k *c, Machine *m) {
    memset(c->d, 0, sizeof c->d);
    memset(c->a, 0, sizeof c->a);
    c->m = m;
    c->ipl = 0;
    c->stopped = 0;
    c->halted = 0;
    c->sr = 0x2700; /* supervisor, IPL 7 */
    c->ssp = m68k_read32(c, 0);
    c->usp = c->ssp;
    c->a[7] = c->ssp;
    c->pc = m68k_read32(c, 4);
    c->cycles = 0;
}

void m68k_set_ipl(M68k *c, int level) { c->ipl = level & 7; }

/* A7 aliases the active stack pointer (SSP in supervisor mode, USP else) */
static void sync_a7_in(M68k *c)  { if (c->sr & SR_S) c->a[7] = c->ssp; else c->a[7] = c->usp; }
static void sync_a7_out(M68k *c) { if (c->sr & SR_S) c->ssp = c->a[7]; else c->usp = c->a[7]; }

/* ---------- main step ---------- */
int m68k_step(M68k *c) {
    if (c->halted) { add_cycles(c, 4); return 4; }
    sync_a7_in(c);

    /* interrupt sampling at instruction boundary */
    int level = c->ipl;
    if (level > SR_GET_IPL(c->sr)) {
        int vec;
        if (level >= 1 && level <= 7) {
            if (c->iack) vec = c->iack(c->m, level);
            else vec = 24 + level; /* autovector */
        } else vec = 24 + level;
        uint16_t old_sr = c->sr;
        c->stopped = 0; /* taking an interrupt exits STOP */
        enter_supervisor_stack(c);
        push32(c, c->pc); /* frame: 32-bit PC + 16-bit SR, matching RTE */
        push16(c, old_sr);
        c->sr |= SR_S;
        c->sr &= ~SR_T;
        c->sr = (c->sr & ~SR_IPL) | ((uint16_t)level << 8);
        c->pc = m68k_read32(c, (uint32_t)vec * 4);
        /* device lines that are level-triggered pulses clear on acknowledge */
        if (c->m && level == 4) c->m->shifter.vbl_pending = 0;
        if (c->m) machine_update_ipl(c->m);
        add_cycles(c, 44); /* interrupt entry */
        sync_a7_out(c);
        return 44;
    }

    if (c->stopped) {
        /* STOP: wait for interrupt; burn cycles */
        add_cycles(c, 4);
        if (level > SR_GET_IPL(c->sr)) c->stopped = 0;
        return 4;
    }

    uint32_t pc_before = c->pc;
    c->insn_pc = pc_before;
    uint16_t op = m68k_fetch16(c);
    if (c->m && c->m->bus_error_pending) {
        m68k_raise_bus_error(c, pc_before);
        sync_a7_out(c);
        return 0;
    }
    m68k_decode_ops(c, op);
    if (c->m && c->m->bus_error_pending) {
        m68k_raise_bus_error(c, pc_before);
        sync_a7_out(c);
        return 0;
    }
    (void)pc_before;
    sync_a7_out(c);
    return 0;
}

/* ---------- effective address decode ---------- */
static Ea decode_ea(M68k *c, int mode, int reg, int size) {
    Ea e; e.mode = mode; e.reg = reg; e.is_reg = 0; e.addr = 0; e.size = size;
    if (mode <= 1) { e.is_reg = 1; return e; } /* Dn / An register direct */
    /* memory modes */
    switch (mode) {
        case 2: { /* (An) */
            e.addr = c->a[reg]; add_cycles(c, 0); break;
        }
        case 3: { /* (An)+ */
            e.addr = c->a[reg];
            uint32_t inc = (reg == 7) ? (size == 1 ? 2 : size) : size;
            c->a[reg] += inc; break;
        }
        case 4: { /* -(An) */
            uint32_t dec = (reg == 7) ? (size == 1 ? 2 : size) : size;
            c->a[reg] -= dec;
            e.addr = c->a[reg]; break;
        }
        case 5: { /* (d16,An) */
            int16_t d = (int16_t)m68k_fetch16(c);
            e.addr = c->a[reg] + d; add_cycles(c, 4); break;
        }
        case 6: { /* (d8,An,Xn) */
            uint16_t ext = m68k_fetch16(c);
            int xn = (ext >> 12) & 7;
            uint32_t idx = (ext & 0x8000) ? c->a[xn] : c->d[xn];
            if (!(ext & 0x0800)) idx = (int16_t)(idx & 0xFFFF); /* word index sign-extended */
            int16_t d = (int8_t)(ext & 0xFF);
            e.addr = c->a[reg] + idx + d; add_cycles(c, 6); break;
        }
        case 7:
            switch (reg) {
                case 0: { int16_t d = (int16_t)m68k_fetch16(c); e.addr = (uint32_t)(int32_t)d; add_cycles(c, 4); break; }
                case 1: { uint32_t a = m68k_fetch32(c); e.addr = a; add_cycles(c, 8); break; }
                case 2: { int16_t d = (int16_t)m68k_fetch16(c); e.addr = c->pc + d - 2; add_cycles(c, 4); break; }
                case 3: { uint16_t ext = m68k_fetch16(c); int xn = (ext >> 12) & 7; uint32_t idx = (ext & 0x8000) ? c->a[xn] : c->d[xn]; if (!(ext & 0x0800)) idx = (int16_t)(idx & 0xFFFF); int16_t d = (int8_t)(ext & 0xFF); e.addr = c->pc - 2 + idx + d; add_cycles(c, 6); break; }
                case 4: { /* immediate: value stashed in e.addr, is_reg==2 */
                    e.is_reg = 2;
                    if (size == 1) e.addr = m68k_fetch16(c) & 0xFF;
                    else if (size == 2) e.addr = m68k_fetch16(c);
                    else e.addr = m68k_fetch32(c);
                    break;
                }
            }
            break;
    }
    return e;
}

/* read EA value of given size */
uint32_t m68k_ea_read(M68k *c, Ea *e, int size) {
    if (e->is_reg == 1) {
        if (e->mode == 0) return c->d[e->reg] & mask_of(size);
        return c->a[e->reg] & mask_of(size);
    }
    if (e->is_reg == 2) return e->addr & mask_of(size); /* immediate */
    add_cycles(c, 4);
    if (size == 1) return m68k_read8(c, e->addr);
    if (size == 2) return m68k_read16(c, e->addr);
    return m68k_read32(c, e->addr);
}

void m68k_ea_write(M68k *c, Ea *e, uint32_t val, int size) {
    if (e->is_reg == 1) {
        if (e->mode == 0) {
            uint32_t m = mask_of(size);
            c->d[e->reg] = (c->d[e->reg] & ~m) | (val & m);
        } else {
            c->a[e->reg] = (size == 2) ? (uint32_t)(int32_t)(int16_t)val : val;
        }
        return;
    }
    add_cycles(c, 4);
    if (size == 1) m68k_write8(c, e->addr, val & 0xFF);
    else if (size == 2) m68k_write16(c, e->addr, val & 0xFFFF);
    else m68k_write32(c, e->addr, val);
}

/* expose decode_ea to ops file */
Ea m68k_decode_ea_pub(M68k *c, int mode, int reg, int size) { return decode_ea(c, mode, reg, size); }
