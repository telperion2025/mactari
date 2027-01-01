/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* internal.h — shared internals between asm68k translation units */
#ifndef ASM68K_INTERNAL_H
#define ASM68K_INTERNAL_H

#include "asm68k.h"

/* diagnostics */
void asm_error(Asm *a, const char *fmt, ...);

/* case-insensitive string equality */
int ci_eq(const char *a, const char *b);

/* ---------- relocatable expression values ---------- */
typedef struct {
    int64_t value;    /* section-relative (object mode) or absolute (flat) value */
    int     has_sym;  /* expression referenced a symbol */
    int     external; /* the symbol is not defined in this module (xref) */
    int     complex;  /* symbols in a non-trivial expression (no single reloc) */
    Symbol *sym;      /* base symbol when has_sym && !complex */
    int64_t addend;   /* constant part when has_sym && !complex */
} ExprVal;

/* Like expr_eval, but also reports whether the result is relocatable.
 * Fast path: `ident`, `ident+const`, `ident-const` -> sym/addend.
 * General expressions containing any symbol set complex=1. */
int64_t expr_eval_x(ExprCtx *ctx, const char *s, ExprVal *out, const char **err);

/* record a relocation for the field starting at the current pc */
void add_reloc(Asm *a, int type, Symbol *sym, int64_t addend);

/* emission helpers: always advance a->pc; write to image only when
 * a->emit is set (final pass).  Sizing passes call the same code. */
void out8 (Asm *a, uint8_t  v);
void out16(Asm *a, uint16_t v);
void out32(Asm *a, uint32_t v);

/* ---------- effective addresses ---------- */
typedef struct {
    int     mode;       /* 0..7 */
    int     reg;        /* 0..7 */
    int64_t value;      /* immediate / absolute / displacement / target */
    int     undefined;  /* value not resolvable in this pass */
    int     is_imm;
    /* expression detail (for relocations in object mode) */
    ExprVal ev;
    /* brief-format index (modes 6 and 7/3) */
    int     has_index;
    int     idx_reg;
    int     idx_is_addr;
    int     idx_long;
} EA;

/* Parse one operand string into an EA.  Returns 0 on success. */
int  parse_ea(Asm *a, const char *operand, EA *e);

/* Emit an EA's extension words.  imm_size (1/2/4) applies to immediates.
 * Must be called when a->pc is exactly the address of the first
 * extension word (true right after the opcode word, and after any
 * earlier EA's extensions). */
void ea_emit(Asm *a, EA *e, int imm_size);

/* Emit a standalone immediate value with range checking (emit pass).
 * Records an ABS32/ABS16 relocation first when the value is a symbol. */
void emit_imm(Asm *a, EA *e, int size);

/* EA category predicates */
int ea_is_control(const EA *e);         /* lea/jmp/jsr source */
int ea_is_data(const EA *e);            /* any data addressing mode */
int ea_is_data_alterable(const EA *e);  /* writable data modes */
int ea_is_memory_alterable(const EA *e);

/* Instruction dispatch: mnemonic (lowercased, no suffix), suffix
 * (lowercased, may be ""), operand strings.  Returns 0 on success. */
int encode_instruction(Asm *a, const char *mn, const char *suffix,
                       char **ops, int nops);

/* Is this name a known mnemonic or directive (for label disambiguation)? */
int asm_known_name(const char *name);

/* Does this name match a pattern mnemonic (b<cc>, db<cc>, s<cc>)? */
int asm_pattern_mnemonic(const char *mn);

#endif
