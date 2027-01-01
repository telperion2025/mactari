/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* asm68k.h — public interface for the asm68k 68000 cross-assembler
 *
 * Milestone 1: two-pass (fixpoint) assembler, Motorola syntax, flat
 * binary output with `org` gap filling.  Object files + linker (ld68k)
 * are milestone 2 — see docs/object-format.md.
 */
#ifndef ASM68K_H
#define ASM68K_H

#include <stdint.h>
#include <stdio.h>
#include "o68.h"

/* ---------- image: flat binary spanning [base, base+size) ---------- */
typedef struct {
    uint8_t  *data;
    uint32_t  base;   /* address of data[0] */
    uint32_t  size;   /* bytes used */
    uint32_t  cap;    /* bytes allocated */
} Image;

void image_init(Image *im);
void image_free(Image *im);
/* write at absolute address; grows the image and zero-fills gaps */
void image_put8 (Image *im, uint32_t addr, uint8_t  v);
void image_put16(Image *im, uint32_t addr, uint16_t v);
void image_put32(Image *im, uint32_t addr, uint32_t v);

/* ---------- symbol table (open addressing, case-sensitive names) ---------- */
typedef struct {
    char    *name;
    int64_t  value;
    int      defined;
    int      section;   /* O68_SEC_*: text/data/bss; IMPORT=undefined; ABSOLUTE=equ */
    int      flags;     /* O68_SYM_GLOBAL for xdef */
} Symbol;

typedef struct {
    Symbol  *slots;
    uint32_t cap;
    uint32_t count;
} SymTab;

void     symtab_init(SymTab *st);
void     symtab_free(SymTab *st);
Symbol  *symtab_lookup(SymTab *st, const char *name);      /* NULL if absent */
Symbol  *symtab_intern(SymTab *st, const char *name);      /* find or create */
int      symtab_define(SymTab *st, const char *name, int64_t v); /* -1 on redefinition */
/* deep copy src into dst (dst must be initialised); returns 0 */
int      symtab_copy(SymTab *dst, const SymTab *src);
int      symtab_equal(const SymTab *a, const SymTab *b);

/* ---------- expressions ---------- */
typedef struct {
    SymTab  *cur;        /* symbols defined so far this iteration */
    SymTab  *prev;       /* symbols from previous iteration (may be NULL) */
    uint32_t pc;         /* value of '*' */
    int      emit;       /* 1 = final pass: range checks enabled */
    int      undefined;  /* set by the last expr_eval if a symbol was unknown */
    int      any_undefined; /* accumulates across a whole line (driver resets) */
    int      n_syms;     /* number of symbol references in the last expr_eval */
} ExprCtx;

/* Evaluate an expression string.  Returns the value; on syntax error
 * returns 0 and sets *err to a static message.  Unknown symbols set
 * ctx->undefined and evaluate to 0 (worst-case sizing handles the rest). */
int64_t expr_eval(ExprCtx *ctx, const char *s, const char **err);

/* ---------- relocations (object mode) ---------- */
typedef struct {
    int      section;   /* section the field lives in */
    uint32_t offset;    /* field offset within that section */
    int      type;      /* R_ABS32 / R_ABS16 / R_PCREL16 / R_PCREL8 */
    char    *sym;       /* symbol name */
    int64_t  addend;
} Reloc;

/* ---------- assembler ---------- */
typedef struct Asm {
    SymTab   cur;        /* symbols, current iteration */
    SymTab   prev;       /* symbols, previous iteration */
    int      have_prev;
    Image    img;        /* flat mode: single absolute image */
    Image    sec_img[3]; /* object mode: per-section images */
    int      object_mode;/* 1 = -c: emit .o68 instead of flat binary */
    int      cur_section;/* current section (object mode) */
    int      pending_section; /* section switch takes effect next line (-1 = none) */
    uint32_t sec_pc[3];  /* per-section PC */
    Reloc   *relocs;
    int      nrelocs, caprelocs;
    uint32_t pc;
    int      emit;       /* 1 = final (emitting) pass */
    int      optimize;   /* -O: relax branches to .s when they fit */
    int      ended;      /* set by the `end` directive */
    int      errors;
    int      warnings;
    ExprCtx  ctx;        /* expression context for the current line */
    FILE    *diag;       /* diagnostics stream (NULL silences) */
    FILE    *listing;    /* optional listing stream */
    const char *cur_file;
    int      cur_line;
    char     errmsg[256];

    /* source lines, includes expanded */
    char       **text;
    const char **file;
    int        *lineno;
    int         nlines;
    int         caplines;

    /* include search path */
    const char *incdir;
} Asm;

void asm_init(Asm *a);
void asm_free(Asm *a);

/* Assemble source text.  Runs sizing iterations to a fixpoint, then an
 * emitting pass into a->img.  Returns 0 on success, -1 on any error. */
int asm_source(Asm *a, const char *source, const char *filename);

/* Assemble a file (relative includes resolved against a->incdir and the
 * including file's directory). */
int asm_file(Asm *a, const char *path);

/* Write the assembled image as a flat binary (flat mode). */
int asm_write_bin(Asm *a, FILE *f);

/* Write the assembled module as a .o68 object file (object mode, -c). */
int asm_write_obj(Asm *a, FILE *f);

/* Look up a symbol in the final table (for tests/tools). */
Symbol *asm_symbol(Asm *a, const char *name);

#endif
