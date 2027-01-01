/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* asm68k.c — line parser, directives, multi-pass fixpoint driver
 *
 * Assembly runs several sizing passes over the source until all symbol
 * values stop changing (absolute operands shrink from abs.l to abs.w as
 * forward references resolve — a monotonic process, so it converges),
 * then one emitting pass writes the image.
 */
#include "internal.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---------- diagnostics ---------- */
void asm_error(Asm *a, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->errmsg, sizeof a->errmsg, fmt, ap);
    va_end(ap);
    a->errors++;
    if (a->diag)
        fprintf(a->diag, "%s:%d: error: %s\n",
                a->cur_file ? a->cur_file : "?", a->cur_line, a->errmsg);
}

int ci_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((uint8_t)*a) != tolower((uint8_t)*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

static int ci_prefix(const char *s, const char *prefix) {
    while (*prefix) {
        if (tolower((uint8_t)*s) != tolower((uint8_t)*prefix)) return 0;
        s++; prefix++;
    }
    return 1;
}

/* ---------- known names (for label disambiguation) ---------- */
static const char *known_names[] = {
    "nop", "reset", "rte", "rts", "rtr", "trapv", "illegal", "stop", "trap",
    "swap", "ext", "move", "moveq", "lea", "jmp", "jsr", "addq", "subq",
    "ori", "andi", "subi", "addi", "eori", "cmpi",
    "add", "adda", "sub", "suba", "cmp", "cmpa", "and", "or", "eor",
    "negx", "clr", "neg", "not", "tst",
    "asl", "asr", "lsl", "lsr", "roxl", "roxr", "rol", "ror",
    "movem", "btst", "bchg", "bclr", "bset",
    "abcd", "sbcd", "nbcd", "addx", "subx", "cmpm", "chk",
    "mulu", "muls", "divu", "divs", "exg", "link", "unlk", "pea", "tas",
    "org", "dc", "ds", "dcb", "even", "end", "section", "align", "cnop",
    "include", "equ", "xdef", "xref",
    NULL
};

int asm_known_name(const char *name) {
    char buf[64];
    size_t n = strlen(name);
    if (n >= sizeof buf) return 0;
    memcpy(buf, name, n + 1);
    char *dot = strchr(buf, '.');
    if (dot) *dot = 0;
    for (int i = 0; known_names[i]; i++)
        if (ci_eq(buf, known_names[i])) return 1;
    return asm_pattern_mnemonic(buf);
}

/* ---------- source line storage ---------- */
static void clear_lines(Asm *a) {
    for (int i = 0; i < a->nlines; i++) {
        free(a->text[i]);
        free((void *)a->file[i]);
    }
    a->nlines = 0;
}

static void add_line(Asm *a, const char *file, int lineno, const char *text) {
    if (a->nlines >= a->caplines) {
        int cap = a->caplines ? a->caplines * 2 : 256;
        a->text   = realloc(a->text,   cap * sizeof(char *));
        a->file   = realloc(a->file,   cap * sizeof(char *));
        a->lineno = realloc(a->lineno, cap * sizeof(int));
        a->caplines = cap;
    }
    a->text[a->nlines] = malloc(strlen(text) + 1);
    strcpy(a->text[a->nlines], text);
    a->file[a->nlines] = malloc(strlen(file) + 1);
    strcpy((char *)a->file[a->nlines], file);
    a->lineno[a->nlines] = lineno;
    a->nlines++;
}

/* ---------- file reading with include expansion ---------- */
static FILE *open_resolved(Asm *a, const char *name, const char *curfile,
                           char *resolved, size_t rsz) {
    if (curfile) {
        const char *slash = strrchr(curfile, '/');
        if (slash) {
            snprintf(resolved, rsz, "%.*s/%s", (int)(slash - curfile), curfile, name);
            FILE *f = fopen(resolved, "r");
            if (f) return f;
        }
    }
    snprintf(resolved, rsz, "%s", name);
    FILE *f = fopen(resolved, "r");
    if (f) return f;
    if (a->incdir) {
        snprintf(resolved, rsz, "%s/%s", a->incdir, name);
        f = fopen(resolved, "r");
        if (f) return f;
    }
    return NULL;
}

static int read_file_into(Asm *a, const char *path, const char *curfile, int depth) {
    if (depth > 8) {
        asm_error(a, "include nesting too deep at '%s'", path);
        return -1;
    }
    char resolved[512];
    FILE *f = open_resolved(a, path, curfile, resolved, sizeof resolved);
    if (!f) {
        asm_error(a, "cannot open '%s'", path);
        return -1;
    }
    char buf[1024];
    int lineno = 0;
    while (fgets(buf, sizeof buf, f)) {
        lineno++;
        size_t n = strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;

        /* include directive?  (expanded here so all passes see the same lines) */
        char *p = buf;
        while (*p == ' ' || *p == '\t') p++;
        if (ci_prefix(p, "include") && (p[7] == ' ' || p[7] == '\t')) {
            p += 7;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '"') {
                char *q = strchr(p + 1, '"');
                if (q) {
                    *q = 0;
                    a->cur_file = resolved;
                    a->cur_line = lineno;
                    if (read_file_into(a, p + 1, resolved, depth + 1) != 0) {
                        fclose(f);
                        return -1;
                    }
                    continue;
                }
            }
            a->cur_file = resolved;
            a->cur_line = lineno;
            asm_error(a, "malformed include directive (expected include \"file\")");
            fclose(f);
            return -1;
        }
        add_line(a, resolved, lineno, buf);
    }
    fclose(f);
    return 0;
}

/* ---------- line parsing ---------- */
static char *skip_ws(char *p) {
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static char *parse_ident(char *p, char *out, size_t outsz) {
    if (!(isalpha((uint8_t)*p) || *p == '_' || *p == '.')) return NULL;
    size_t n = 0;
    while (isalnum((uint8_t)*p) || *p == '_' || *p == '.') {
        if (n + 1 >= outsz) return NULL;
        out[n++] = *p++;
    }
    out[n] = 0;
    return p;
}

/* split operand string at top-level commas; trims each operand in place */
static int split_operands(char *rest, char **ops, int maxops) {
    char *p = skip_ws(rest);
    if (!*p) return 0;
    int n = 0, depth = 0, inq = 0;
    char *start = p;
    for (;; p++) {
        char c = *p;
        if (c == '"') inq = !inq;
        else if (!inq) {
            if (c == '(') depth++;
            else if (c == ')') depth--;
            else if ((c == ',' && depth == 0) || c == 0) {
                if (n >= maxops) return -1;
                char *end = p;
                while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
                *end = 0;
                ops[n++] = start;
                if (c == 0) break;
                start = skip_ws(p + 1);
            }
        }
        if (c == 0) break;
    }
    return n;
}

static void define_label(Asm *a, const char *name) {
    Symbol *s = symtab_intern(&a->cur, name);
    if (s->defined) { asm_error(a, "duplicate label '%s'", name); return; }
    s->value = a->pc;
    s->defined = 1;
    s->section = a->object_mode ? a->cur_section : O68_SEC_ABSOLUTE;
}

static void do_equ(Asm *a, const char *name, char *expr) {
    ExprVal ev;
    const char *err = NULL;
    int64_t v = expr_eval_x(&a->ctx, expr, &ev, &err);
    if (err) { asm_error(a, "equ %s: %s", name, err); return; }
    if (a->object_mode && ev.has_sym && ev.complex) {
        asm_error(a, "equ %s: complex symbol expression not supported in object mode", name);
        return;
    }
    if (a->ctx.undefined && !a->object_mode) {
        if (a->emit) asm_error(a, "equ %s: undefined symbol in expression", name);
        return; /* sizing passes: leave undefined, converge via prev table */
    }
    Symbol *s = symtab_intern(&a->cur, name);
    if (s->defined) { asm_error(a, "duplicate symbol '%s'", name); return; }
    if (a->object_mode && ev.has_sym) {
        s->defined = !ev.external;
        s->value = ev.value;
        s->section = ev.external ? O68_SEC_IMPORT : ev.sym->section;
        s->flags = ev.sym->flags & O68_SYM_GLOBAL;
    } else {
        s->defined = 1;
        s->value = v;
        s->section = O68_SEC_ABSOLUTE;
    }
}

static void do_org(Asm *a, char *rest) {
    ExprVal ev;
    const char *err = NULL;
    int64_t v = expr_eval_x(&a->ctx, rest, &ev, &err);
    if (err) { asm_error(a, "org: %s", err); return; }
    if (a->ctx.undefined) { asm_error(a, "org: expression must be defined"); return; }
    if (a->object_mode && ev.has_sym) { asm_error(a, "org: must be constant in object mode"); return; }
    if (v < 0 || v > 0xFFFFFF) { asm_error(a, "org: address out of range"); return; }
    a->pc = (uint32_t)v;
}

static int dc_size(Asm *a, const char *suf, const char *what) {
    if (!suf || !*suf) return 2;
    if (ci_eq(suf, "b")) return 1;
    if (ci_eq(suf, "w")) return 2;
    if (ci_eq(suf, "l")) return 4;
    asm_error(a, "%s: bad suffix '.%s' (use .b, .w or .l)", what, suf);
    return -1;
}

static void do_dc(Asm *a, const char *suf, char *rest) {
    int size = dc_size(a, suf, "dc");
    if (size < 0) return;
    char *ops[32];
    int nops = split_operands(rest, ops, 32);
    if (nops < 0) { asm_error(a, "dc: too many operands"); return; }
    if (nops == 0) { asm_error(a, "dc: expected at least one operand"); return; }
    for (int i = 0; i < nops; i++) {
        char *op = ops[i];
        if (size == 1 && op[0] == '"') {
            size_t n = strlen(op);
            if (n < 2 || op[n - 1] != '"') {
                asm_error(a, "dc.b: unterminated string literal");
                return;
            }
            for (size_t k = 1; k + 1 < n; k++) out8(a, (uint8_t)op[k]);
            continue;
        }
        ExprVal ev;
        const char *err = NULL;
        int64_t v = expr_eval_x(&a->ctx, op, &ev, &err);
        if (err) { asm_error(a, "dc: %s", err); return; }
        if (a->emit && a->ctx.undefined && !a->object_mode) {
            asm_error(a, "dc: undefined symbol in '%s'", op);
            return;
        }
        if (a->object_mode && a->emit && ev.has_sym && ev.complex) {
            asm_error(a, "dc: complex symbol expression not supported in object mode");
            return;
        }
        if (size == 1) {
            /* dc.b emits single bytes (instruction immediates are words) */
            if (a->object_mode && ev.has_sym) {
                asm_error(a, "dc.b: cannot relocate a byte value");
                return;
            }
            if (a->emit && (v < -128 || v > 255))
                asm_error(a, "dc.b: value out of byte range (%lld)", (long long)v);
            out8(a, (uint8_t)v);
        } else if (size == 2) {
            EA tmp = {0};
            tmp.is_imm = 1; tmp.value = v; tmp.ev = ev;
            if (a->object_mode && a->emit && ev.has_sym && !ev.complex)
                add_reloc(a, R_ABS16, ev.sym, ev.addend);
            emit_imm(a, &tmp, 2);
        } else {
            if (a->object_mode && a->emit && ev.has_sym && !ev.complex)
                add_reloc(a, R_ABS32, ev.sym, ev.addend);
            out32(a, (uint32_t)v);
        }
    }
}

/* dcb.<size> count[,value] — reserve count*size bytes filled with value */
static void do_dcb(Asm *a, const char *suf, char *rest) {
    int size = dc_size(a, suf, "dcb");
    if (size < 0) return;
    char *ops[4];
    int nops = split_operands(rest, ops, 4);
    if (nops < 1 || nops > 2) { asm_error(a, "dcb: expected count[,value]"); return; }
    ExprVal evc, evv;
    const char *err = NULL;
    int64_t count = expr_eval_x(&a->ctx, ops[0], &evc, &err);
    if (err) { asm_error(a, "dcb: %s", err); return; }
    if (a->ctx.undefined) { asm_error(a, "dcb: count must be defined"); return; }
    if (a->object_mode && evc.has_sym) { asm_error(a, "dcb: count must be constant in object mode"); return; }
    if (count < 0 || count > 0x1000000) { asm_error(a, "dcb: bad count %lld", (long long)count); return; }
    int64_t value = 0;
    if (nops == 2) {
        int64_t v = expr_eval_x(&a->ctx, ops[1], &evv, &err);
        if (err) { asm_error(a, "dcb: %s", err); return; }
        if (a->emit && a->ctx.undefined && !a->object_mode) {
            asm_error(a, "dcb: undefined symbol in value");
            return;
        }
        value = v;
    }
    int64_t bytes = count * size;
    if (a->emit && a->object_mode && a->cur_section == O68_SEC_BSS) {
        a->pc += (uint32_t)bytes;      /* bss reserves space but emits nothing */
        return;
    }
    if (a->emit) {
        for (int64_t i = 0; i < count; i++) {
            if (size == 1) out8(a, (uint8_t)value);
            else if (size == 2) out16(a, (uint16_t)value);
            else out32(a, (uint32_t)value);
        }
    } else {
        a->pc += (uint32_t)bytes;
    }
}

/* align n — pad with zero bytes until pc is a multiple of n */
static void do_align(Asm *a, char *rest) {
    ExprVal ev;
    const char *err = NULL;
    int64_t n = expr_eval_x(&a->ctx, rest, &ev, &err);
    if (err) { asm_error(a, "align: %s", err); return; }
    if (a->ctx.undefined) { asm_error(a, "align: expression must be defined"); return; }
    if (a->object_mode && ev.has_sym) { asm_error(a, "align: must be constant in object mode"); return; }
    if (n < 1 || n > 65536) { asm_error(a, "align: bad boundary %lld", (long long)n); return; }
    int64_t pad = ((int64_t)a->pc % n) ? (n - (int64_t)a->pc % n) : 0;
    if (a->emit && a->object_mode && a->cur_section == O68_SEC_BSS) {
        a->pc += (uint32_t)pad;
        return;
    }
    if (a->emit) while (pad-- > 0) out8(a, 0);
    else a->pc += (uint32_t)pad;
}

/* cnop offset,align — pad with NOPs until (pc+offset) is a multiple of align */
static void do_cnop(Asm *a, char *rest) {
    char *ops[4];
    int nops = split_operands(rest, ops, 4);
    if (nops != 2) { asm_error(a, "cnop: expected offset,align"); return; }
    ExprVal ev1, ev2;
    const char *err = NULL;
    int64_t off = expr_eval_x(&a->ctx, ops[0], &ev1, &err);
    if (err) { asm_error(a, "cnop: %s", err); return; }
    int64_t al = expr_eval_x(&a->ctx, ops[1], &ev2, &err);
    if (err) { asm_error(a, "cnop: %s", err); return; }
    if (a->ctx.undefined) { asm_error(a, "cnop: expressions must be defined"); return; }
    if (a->object_mode && (ev1.has_sym || ev2.has_sym)) {
        asm_error(a, "cnop: must be constant in object mode");
        return;
    }
    if (al < 1 || al > 65536) { asm_error(a, "cnop: bad align %lld", (long long)al); return; }
    if (a->object_mode && a->cur_section == O68_SEC_BSS) {
        asm_error(a, "cnop: not allowed in bss");
        return;
    }
    int64_t target = (int64_t)a->pc + off;
    int64_t pad = (target % al) ? (al - target % al) : 0;
    if (pad & 1) { asm_error(a, "cnop: padding would be odd (%lld)", (long long)pad); return; }
    if (a->emit) while (pad > 0) { out16(a, 0x4E71); pad -= 2; }
    else a->pc += (uint32_t)pad;
}

static void do_ds(Asm *a, const char *suf, char *rest) {
    int size = dc_size(a, suf, "ds");
    if (size < 0) return;
    ExprVal ev;
    const char *err = NULL;
    int64_t count = expr_eval_x(&a->ctx, rest, &ev, &err);
    if (err) { asm_error(a, "ds: %s", err); return; }
    if (a->ctx.undefined) { asm_error(a, "ds: count must be defined"); return; }
    if (a->object_mode && ev.has_sym) { asm_error(a, "ds: count must be constant in object mode"); return; }
    if (count < 0 || count > 0x1000000) { asm_error(a, "ds: bad count %lld", (long long)count); return; }
    int64_t bytes = count * size;
    if (a->emit && a->object_mode && a->cur_section == O68_SEC_BSS) {
        a->pc += (uint32_t)bytes;      /* bss reserves space but emits nothing */
    } else if (a->emit) {
        for (int64_t i = 0; i < bytes; i++) out8(a, 0);
    } else {
        a->pc += (uint32_t)bytes;
    }
}

static void do_mnemonic(Asm *a, char *id, char *rest) {
    /* split "move.w" into base + suffix */
    char base[128], suf[32];
    size_t n = strlen(id);
    if (n >= sizeof base) { asm_error(a, "mnemonic too long"); return; }
    memcpy(base, id, n + 1);
    suf[0] = 0;
    char *dot = strchr(base, '.');
    if (dot) {
        *dot = 0;
        snprintf(suf, sizeof suf, "%s", dot + 1);
    }

    if (ci_eq(base, "org"))     { do_org(a, rest); return; }
    if (ci_eq(base, "dc"))      { do_dc(a, suf, rest); return; }
    if (ci_eq(base, "ds"))      { do_ds(a, suf, rest); return; }
    if (ci_eq(base, "dcb"))     { do_dcb(a, suf, rest); return; }
    if (ci_eq(base, "even"))    { if (a->pc & 1) out8(a, 0); return; }
    if (ci_eq(base, "end"))     { a->ended = 1; return; }
    if (ci_eq(base, "include")) { asm_error(a, "malformed include directive"); return; }
    if (ci_eq(base, "equ"))     { asm_error(a, "equ requires a symbol name"); return; }
    if (ci_eq(base, "align"))   { do_align(a, rest); return; }
    if (ci_eq(base, "cnop"))    { do_cnop(a, rest); return; }
    if (ci_eq(base, "section")) {
        if (!a->object_mode) {
            asm_error(a, "section requires -c (object mode)");
            return;
        }
        char *p = skip_ws(rest);
        if (ci_eq(p, "text"))      a->pending_section = O68_SEC_TEXT;
        else if (ci_eq(p, "data")) a->pending_section = O68_SEC_DATA;
        else if (ci_eq(p, "bss"))  a->pending_section = O68_SEC_BSS;
        else asm_error(a, "section: expected text, data or bss");
        return;
    }
    if (ci_eq(base, "xdef") || ci_eq(base, "xref")) {
        int is_xdef = ci_eq(base, "xdef");
        /* one or more names separated by commas/whitespace */
        char *p = rest;
        while (*p) {
            p = skip_ws(p);
            if (!*p || *p == ',') { if (*p == ',') p++; continue; }
            char name[128];
            char *q = parse_ident(p, name, sizeof name);
            if (!q) { asm_error(a, "%s: bad symbol name", base); return; }
            Symbol *s = symtab_intern(&a->cur, name);
            if (is_xdef) s->flags |= O68_SYM_GLOBAL;
            /* xref: symbol stays undefined -> import in the object file */
            p = q;
        }
        return;
    }

    char *ops[8];
    int nops = split_operands(rest, ops, 8);
    if (nops < 0) { asm_error(a, "too many operands"); return; }
    encode_instruction(a, base, suf, ops, nops);
}

static void parse_line(Asm *a, char *line) {
    /* expression context for this line */
    a->ctx.cur = &a->cur;
    a->ctx.prev = a->have_prev ? &a->prev : NULL;
    a->ctx.pc = a->pc;
    a->ctx.emit = a->emit;
    a->ctx.undefined = 0;
    a->ctx.any_undefined = 0;

    /* strip comment (respecting string literals) */
    int inq = 0;
    for (char *p = line; *p; p++) {
        if (*p == '"') inq = !inq;
        else if (*p == ';' && !inq) { *p = 0; break; }
    }

    char *p = skip_ws(line);
    if (!*p) return;

    char id[128];

    /* label loop: "name:" (possibly several) */
    for (;;) {
        char *save = p;
        char *q = parse_ident(p, id, sizeof id);
        if (!q) { asm_error(a, "syntax error"); return; }
        char *r = skip_ws(q);
        if (*r != ':') { p = save; break; }
        define_label(a, id);
        p = skip_ws(r + 1);
        if (!*p) return;
    }

    /* mnemonic or equate */
    char *q = parse_ident(p, id, sizeof id);
    if (!q) { asm_error(a, "syntax error"); return; }
    char *r = skip_ws(q);

    if (*r == '=') { do_equ(a, id, r + 1); return; }

    char id2[128];
    char *q2 = parse_ident(r, id2, sizeof id2);
    if (q2 && ci_eq(id2, "equ")) { do_equ(a, id, skip_ws(q2)); return; }

    /* a lone identifier that is not a known mnemonic is a label */
    if (!*r && !asm_known_name(id)) { define_label(a, id); return; }

    do_mnemonic(a, id, r);
}

/* ---------- pass driver ---------- */
static int run_pass(Asm *a) {
    int err0 = a->errors;
    a->ended = 0;
    a->cur_section = O68_SEC_TEXT;
    a->pending_section = -1;
    for (int i = 0; i < 3; i++) a->sec_pc[i] = 0;
    a->pc = 0;
    for (int i = 0; i < a->nlines; i++) {
        a->cur_file = a->file[i];
        a->cur_line = a->lineno[i];
        char buf[1024];
        snprintf(buf, sizeof buf, "%s", a->text[i]);
        if (a->pending_section >= 0) {
            a->cur_section = a->pending_section;
            a->pending_section = -1;
        }
        int sec = a->cur_section;
        a->pc = a->sec_pc[sec];
        uint32_t pc0 = a->pc;
        parse_line(a, buf);
        a->sec_pc[sec] = a->pc;

        if (a->emit && a->listing) {
            Image *im = a->object_mode ? &a->sec_img[a->cur_section] : &a->img;
            fprintf(a->listing, "%c:%06X: ", "TDB"[a->cur_section], pc0);
            if (a->pc >= pc0 && a->pc - pc0 <= 64) {
                uint32_t n = a->pc - pc0;
                for (uint32_t k = 0; k < n && k < 12; k++) {
                    uint32_t addr = pc0 + k;
                    if (im->size && addr >= im->base && addr < im->base + im->size)
                        fprintf(a->listing, "%02X ", im->data[addr - im->base]);
                    else
                        fprintf(a->listing, "?? ");
                }
                if (n > 12) fprintf(a->listing, "...");
            }
            fprintf(a->listing, "\t%s\n", a->text[i]);
        }
        /* in object mode an undefined symbol is an import (resolved by ld68k),
           not an error */
        if (a->emit && a->ctx.any_undefined && !a->object_mode)
            asm_error(a, "undefined symbol");
        if (a->ended) break;
        if (a->errors - err0 > 50) {
            asm_error(a, "too many errors, stopping");
            break;
        }
    }
    return (a->errors > err0) ? -1 : 0;
}

static int assemble_lines(Asm *a) {
    FILE *diag = a->diag;

    symtab_free(&a->cur);  symtab_init(&a->cur);
    symtab_free(&a->prev); symtab_init(&a->prev);
    a->have_prev = 0;
    a->emit = 0;

    /* sizing pass 0 (diagnostics on: errors here are genuine) */
    if (run_pass(a) != 0) return -1;

    /* further sizing passes until symbol values stabilise */
    int converged = 0;
    for (int iter = 1; iter < 10; iter++) {
        symtab_free(&a->prev);
        a->prev = a->cur;
        symtab_init(&a->cur);
        a->have_prev = 1;
        a->diag = NULL;
        int rc = run_pass(a);
        a->diag = diag;
        if (rc != 0) return -1;
        if (symtab_equal(&a->prev, &a->cur)) { converged = 1; break; }
    }
    if (!converged) {
        asm_error(a, "phase error: symbol values did not converge");
        return -1;
    }

    /* emitting pass */
    symtab_free(&a->prev);
    a->prev = a->cur;
    symtab_init(&a->cur);
    a->have_prev = 1;
    a->emit = 1;
    image_free(&a->img);
    image_init(&a->img);
    if (run_pass(a) != 0) return -1;

    /* safety net: the emit pass must reproduce the converged symbols */
    if (!symtab_equal(&a->prev, &a->cur)) {
        asm_error(a, "phase error: symbols changed during emit pass");
        return -1;
    }
    return 0;
}

/* ---------- public API ---------- */
void asm_init(Asm *a) {
    memset(a, 0, sizeof *a);
    a->pending_section = -1;
    symtab_init(&a->cur);
    symtab_init(&a->prev);
    image_init(&a->img);
    for (int i = 0; i < 3; i++) image_init(&a->sec_img[i]);
    a->diag = stderr;
}

void asm_free(Asm *a) {
    clear_lines(a);
    free(a->text);
    free(a->file);
    free(a->lineno);
    symtab_free(&a->cur);
    symtab_free(&a->prev);
    image_free(&a->img);
    for (int i = 0; i < 3; i++) image_free(&a->sec_img[i]);
    free(a->relocs);
    memset(a, 0, sizeof *a);
}

static void reset_state(Asm *a) {
    clear_lines(a);
    a->errors = 0;
    a->warnings = 0;
    a->emit = 0;
    a->ended = 0;
    a->pc = 0;
    a->cur_section = O68_SEC_TEXT;
    a->pending_section = -1;
    for (int i = 0; i < 3; i++) {
        a->sec_pc[i] = 0;
        image_free(&a->sec_img[i]);
        image_init(&a->sec_img[i]);
    }
    a->nrelocs = 0;
    image_free(&a->img);
    image_init(&a->img);
}

int asm_source(Asm *a, const char *source, const char *filename) {
    reset_state(a);
    const char *p = source;
    int lineno = 1;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        char buf[1024];
        if (n >= sizeof buf) n = sizeof buf - 1;
        memcpy(buf, p, n);
        buf[n] = 0;
        size_t m = strlen(buf);
        while (m && buf[m - 1] == '\r') buf[--m] = 0;
        add_line(a, filename ? filename : "?", lineno, buf);
        lineno++;
        p = nl ? nl + 1 : p + strlen(p);
    }
    return assemble_lines(a);
}

int asm_file(Asm *a, const char *path) {
    reset_state(a);
    a->cur_file = path;
    a->cur_line = 0;
    if (read_file_into(a, path, NULL, 0) != 0) return -1;
    return assemble_lines(a);
}

int asm_write_bin(Asm *a, FILE *f) {
    if (a->object_mode) {
        fprintf(stderr, "asm68k: internal: write_bin called in object mode\n");
        return -1;
    }
    if (a->img.size &&
        fwrite(a->img.data, 1, a->img.size, f) != a->img.size)
        return -1;
    return 0;
}

/* ---------- .o68 object writer (see include/o68.h) ---------- */
static void w16(FILE *f, uint16_t v) {
    fputc((v >> 8) & 0xFF, f);
    fputc(v & 0xFF, f);
}
static void w32(FILE *f, uint32_t v) {
    w16(f, (uint16_t)(v >> 16));
    w16(f, (uint16_t)(v & 0xFFFF));
}

int asm_write_obj(Asm *a, FILE *f) {
    if (!a->object_mode) {
        fprintf(stderr, "asm68k: internal: write_obj called in flat mode\n");
        return -1;
    }
    SymTab *st = &a->prev; /* converged symbol table */

    /* string table: section names first, then symbol names */
    uint8_t strs[65536];
    uint32_t strs_len = 0;
    uint32_t sec_name_off[3];
    const char *sec_names[3] = { "text", "data", "bss" };
    for (int i = 0; i < 3; i++) {
        sec_name_off[i] = strs_len;
        size_t n = strlen(sec_names[i]) + 1;
        memcpy(strs + strs_len, sec_names[i], n);
        strs_len += (uint32_t)n;
    }
    /* symbol name offsets + index map for relocs */
    uint32_t *sym_off = malloc(sizeof(uint32_t) * (st->count + 1));
    char   **sym_name = malloc(sizeof(char *) * (st->count + 1));
    uint32_t nsyms = 0;
    for (uint32_t i = 0; i < st->cap; i++) {
        Symbol *s = &st->slots[i];
        if (!s->name) continue;
        sym_name[nsyms] = s->name;
        sym_off[nsyms] = strs_len;
        size_t n = strlen(s->name) + 1;
        if (strs_len + n > sizeof strs) { free(sym_off); free(sym_name); return -1; }
        memcpy(strs + strs_len, s->name, n);
        strs_len += (uint32_t)n;
        nsyms++;
    }

    uint32_t text_size = a->sec_img[O68_SEC_TEXT].size;
    uint32_t data_size = a->sec_img[O68_SEC_DATA].size;
    uint32_t bss_size  = a->sec_pc[O68_SEC_BSS];

    uint32_t sec_tab_off = O68_HEADER_SIZE;
    uint32_t text_off = sec_tab_off + 3 * O68_SECENTRY_SIZE;
    uint32_t data_off = text_off + text_size;
    

    /* header */
    fputc(O68_MAGIC0, f); fputc(O68_MAGIC1, f);
    fputc(O68_MAGIC2, f); fputc(O68_MAGIC3, f);
    w16(f, O68_VERSION);
    w16(f, 3);
    w32(f, nsyms);
    w32(f, (uint32_t)a->nrelocs);

    /* section table */
    uint32_t sec_size[3]  = { text_size, data_size, bss_size };
    uint32_t sec_dataoff[3] = { text_off, data_off, 0 };
    for (int i = 0; i < 3; i++) {
        w32(f, sec_name_off[i]);
        w32(f, sec_dataoff[i]);
        w32(f, sec_size[i]);
        w32(f, 2);
    }

    /* section data */
    if (text_size) fwrite(a->sec_img[O68_SEC_TEXT].data, 1, text_size, f);
    if (data_size) fwrite(a->sec_img[O68_SEC_DATA].data, 1, data_size, f);

    /* symbol table */
    uint32_t idx = 0;
    for (uint32_t i = 0; i < st->cap; i++) {
        Symbol *s = &st->slots[i];
        if (!s->name) continue;
        w32(f, sym_off[idx]);
        w32(f, s->defined ? (uint32_t)s->value : 0);
        fputc(s->defined ? s->section : O68_SEC_IMPORT, f);
        fputc(s->flags, f);
        w16(f, 0);
        idx++;
    }

    /* relocation table */
    for (int i = 0; i < a->nrelocs; i++) {
        Reloc *r = &a->relocs[i];
        uint32_t symidx = 0xFFFF;
        for (uint32_t k = 0; k < nsyms; k++)
            if (!strcmp(sym_name[k], r->sym)) { symidx = k; break; }
        if (symidx == 0xFFFF) {
            fprintf(stderr, "asm68k: internal: reloc symbol '%s' not in table\n", r->sym);
            free(sym_off); free(sym_name);
            return -1;
        }
        w32(f, r->offset);
        fputc(r->section, f);
        fputc(r->type, f);
        w16(f, (uint16_t)symidx);
        w32(f, (uint32_t)r->addend);
    }

    /* string table */
    fwrite(strs, 1, strs_len, f);

    free(sym_off);
    free(sym_name);
    return ferror(f) ? -1 : 0;
}

Symbol *asm_symbol(Asm *a, const char *name) {
    Symbol *s = symtab_lookup(&a->prev, name);
    if (!s || !s->defined) s = symtab_lookup(&a->cur, name);
    return s;
}
