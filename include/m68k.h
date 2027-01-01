/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* m68k.h — Motorola 68000 CPU core */
#ifndef M68K_H
#define M68K_H

#include <stdint.h>
#include <stdbool.h>

typedef struct Machine Machine;

typedef struct M68k {
    uint32_t d[8];      /* data registers */
    uint32_t a[8];      /* address registers (a7 = USP/SSP) */
    uint32_t usp, ssp;
    uint32_t pc;
    uint32_t insn_pc;   /* PC of the instruction currently executing */
    uint16_t sr;
    int      stopped;   /* STOP state */
    int      halted;    /* double bus fault */
    uint64_t cycles;    /* local cycle counter (mirrors machine) */

    /* interrupt lines: 0-7, 0 = none. Set by devices via m68k_set_ipl */
    int ipl;
    /* when the MFP handles an acknowledge it supplies the vector;
       machine layer provides this callback */
    int (*iack)(Machine *m, int level);
    Machine *m;
} M68k;

/* flag bit positions in sr */
#define SR_C 0x0001
#define SR_V 0x0002
#define SR_Z 0x0004
#define SR_N 0x0008
#define SR_X 0x0010
#define SR_IPL 0x0700
#define SR_S 0x2000
#define SR_T 0x8000

#define SR_GET_IPL(sr) (((sr) & SR_IPL) >> 8)

void m68k_reset(M68k *c, Machine *m);
/* execute one instruction (handles interrupt sampling); returns cycles used */
int  m68k_step(M68k *c);
void m68k_set_ipl(M68k *c, int level);
void m68k_raise_exception(M68k *c, int vector_number);
/* raise a bus error (vector 2) for a fault at `pc` using the machine's
   latched bus_error_* state */
void m68k_raise_bus_error(M68k *c, uint32_t pc);

/* helpers shared with op files */
uint16_t m68k_read16(M68k *c, uint32_t addr);
uint32_t m68k_read32(M68k *c, uint32_t addr);
uint8_t  m68k_read8 (M68k *c, uint32_t addr);
void m68k_write8 (M68k *c, uint32_t addr, uint8_t v);
void m68k_write16(M68k *c, uint32_t addr, uint16_t v);
void m68k_write32(M68k *c, uint32_t addr, uint32_t v);

/* flag helpers */
void m68k_set_flag(M68k *c, uint16_t mask, int on);
int  m68k_get_flag(const M68k *c, uint16_t mask);
void m68k_set_nz(M68k *c, uint32_t val, int size);
void m68k_set_nzxc_add(M68k *c, uint32_t s, uint32_t d, uint32_t r, int size, int use_x);
void m68k_set_nzxc_sub(M68k *c, uint32_t s, uint32_t d, uint32_t r, int size, int use_x);
int  m68k_check_cc(M68k *c, int cc);

void m68k_decode_ops(M68k *c, uint16_t op); /* big decoder (m68k_ops.c) */

/* size: 1=byte, 2=word, 4=long */
uint32_t m68k_sign_extend(uint32_t v, int size);

/* EA decode (m68k_core.c) */
typedef struct {
    int mode, reg;
    int is_reg;      /* 0=memory, 1=register direct, 2=immediate (value in addr) */
    uint32_t addr;
    int size;
} Ea;
Ea       m68k_decode_ea_pub(M68k *c, int mode, int reg, int size);
uint32_t m68k_ea_read(M68k *c, Ea *e, int size);
void     m68k_ea_write(M68k *c, Ea *e, uint32_t val, int size);
uint16_t m68k_fetch16(M68k *c);
uint32_t m68k_fetch32(M68k *c);

#endif
