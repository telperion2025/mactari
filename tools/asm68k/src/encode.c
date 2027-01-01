/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* encode.c — effective-address parsing and instruction encoding
 *
 * All encodings are standard MC68000 (see the M68000 PRM).  Sizing
 * passes and the final emitting pass run the same code; out*() only
 * writes to the image when a->emit is set, and range checks are gated
 * on a->emit as well.
 */
#include "internal.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ---------- output helpers ---------- */
void out8(Asm *a, uint8_t v) {
    if (a->emit) {
        if (a->object_mode) image_put8(&a->sec_img[a->cur_section], a->pc, v);
        else                 image_put8(&a->img, a->pc, v);
    }
    a->pc++;
}
void out16(Asm *a, uint16_t v) { out8(a, (uint8_t)(v >> 8)); out8(a, (uint8_t)(v & 0xFF)); }
void out32(Asm *a, uint32_t v) { out16(a, (uint16_t)(v >> 16)); out16(a, (uint16_t)(v & 0xFFFF)); }

/* ---------- relocations ---------- */
void add_reloc(Asm *a, int type, Symbol *sym, int64_t addend) {
    if (!a->object_mode || !a->emit || !sym) return;
    if (a->nrelocs >= a->caprelocs) {
        int cap = a->caprelocs ? a->caprelocs * 2 : 32;
        a->relocs = realloc(a->relocs, cap * sizeof(Reloc));
        a->caprelocs = cap;
    }
    Reloc *r = &a->relocs[a->nrelocs++];
    r->section = a->cur_section;
    r->offset = a->pc;      /* field starts at the current pc */
    r->type = type;
    r->sym = sym->name;     /* owned by the symbol table; written before asm_free */
    r->addend = addend;
}

/* object mode: reject expressions that can't be a single relocation */
static int ev_ok(Asm *a, ExprVal *ev) {
    if (a->object_mode && ev->has_sym && ev->complex) {
        asm_error(a, "complex symbol expression not supported in object mode");
        return 0;
    }
    return 1;
}

/* can a pc-relative field to this symbol be resolved at assembly time? */
static int pcrel_resolved(Asm *a, ExprVal *ev) {
    return !a->object_mode || !ev->has_sym ||
           (ev->sym->defined && ev->sym->section == a->cur_section);
}

void emit_imm(Asm *a, EA *e, int size) {
    ExprVal *ev = &e->ev;
    if (a->object_mode && a->emit && ev->has_sym && !ev->complex) {
        if (size == 4)      add_reloc(a, R_ABS32, ev->sym, ev->addend);
        else if (size == 2) add_reloc(a, R_ABS16, ev->sym, ev->addend);
        else asm_error(a, "cannot relocate a byte immediate");
    }
    if (a->emit) {
        int64_t v = e->value;
        if (size == 1 && (v < -128 || v > 255))
            asm_error(a, "byte immediate out of range (%lld)", (long long)v);
        else if (size == 2 && (v < -32768 || v > 65535))
            asm_error(a, "word immediate out of range (%lld)", (long long)v);
        else if (size == 4 && (v < -2147483647LL - 1 || v > 4294967295LL))
            asm_error(a, "long immediate out of range (%lld)", (long long)v);
    }
    if (size == 4) out32(a, (uint32_t)e->value);
    else           out16(a, (uint16_t)e->value);
}

/* ---------- EA category predicates ---------- */
int ea_is_control(const EA *e) {
    if (e->mode == 2 || e->mode == 5 || e->mode == 6) return 1;
    if (e->mode == 7 && e->reg <= 3) return 1;
    return 0;
}
int ea_is_data(const EA *e) {
    if (e->mode <= 6) return 1;
    if (e->mode == 7 && e->reg <= 4) return 1;
    return 0;
}
int ea_is_data_alterable(const EA *e) {
    if (e->mode == 0) return 1;
    if (e->mode >= 2 && e->mode <= 6) return 1;
    if (e->mode == 7 && (e->reg == 0 || e->reg == 1)) return 1;
    return 0;
}
int ea_is_memory_alterable(const EA *e) {
    if (e->mode >= 2 && e->mode <= 6) return 1;
    if (e->mode == 7 && (e->reg == 0 || e->reg == 1)) return 1;
    return 0;
}

/* ---------- operand parsing ---------- */
static char *skip_ws(char *p) {
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

/* value fits in a sign-extended 16-bit absolute address? */
static int fits_abs_w(int64_t v) {
    return v == (int64_t)(int16_t)v;
}

/* parse register name "d0".."d7","a0".."a7","sp"; returns reg number
 * or -1.  Sets *is_addr for a/sp. */
static int parse_regname(const char *s, int *is_addr) {
    if ((s[0] == 'd' || s[0] == 'D') && s[1] >= '0' && s[1] <= '7' && s[2] == 0) {
        *is_addr = 0; return s[1] - '0';
    }
    if ((s[0] == 'a' || s[0] == 'A') && s[1] >= '0' && s[1] <= '7' && s[2] == 0) {
        *is_addr = 1; return s[1] - '0';
    }
    if (ci_eq(s, "sp")) { *is_addr = 1; return 7; }
    return -1;
}

/* parse index part "d0" / "a3.w" / "d2.l"; returns 0 on success */
static int parse_index(Asm *a, const char *s, EA *e) {
    char buf[32];
    size_t n = strlen(s);
    if (n >= sizeof buf) { asm_error(a, "index operand too long"); return -1; }
    memcpy(buf, s, n + 1);
    e->idx_long = 0;
    char *dot = strchr(buf, '.');
    if (dot) {
        *dot++ = 0;
        if (ci_eq(dot, "w")) e->idx_long = 0;
        else if (ci_eq(dot, "l")) e->idx_long = 1;
        else { asm_error(a, "bad index size '.%s' (use .w or .l)", dot); return -1; }
    }
    int is_addr;
    int r = parse_regname(buf, &is_addr);
    if (r < 0) { asm_error(a, "bad index register '%s'", buf); return -1; }
    e->has_index = 1;
    e->idx_reg = r;
    e->idx_is_addr = is_addr;
    return 0;
}

/* parse the inside of "expr(<inside>)": base[,index] */
static int parse_base(Asm *a, char *inside, int *is_pc, int *base_reg, EA *e) {
    char *comma = strchr(inside, ',');
    char *base = inside;
    char *index = NULL;
    if (comma) { *comma = 0; index = comma + 1; }
    base = skip_ws(base);
    if (index) index = skip_ws(index);
    /* trim trailing whitespace */
    {
        char *end = base + strlen(base);
        while (end > base && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
    }
    if (index) {
        char *end = index + strlen(index);
        while (end > index && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
    }

    if (ci_eq(base, "pc")) {
        *is_pc = 1; *base_reg = 0;
    } else {
        int is_addr;
        int r = parse_regname(base, &is_addr);
        if (r < 0 || !is_addr) {
            asm_error(a, "bad base register '%s' (expected a0-a7, sp or pc)", base);
            return -1;
        }
        *is_pc = 0; *base_reg = r;
    }
    if (index && parse_index(a, index, e) != 0) return -1;
    return 0;
}

int parse_ea(Asm *a, const char *operand, EA *e) {
    memset(e, 0, sizeof *e);
    ExprCtx *ctx = &a->ctx;

    /* trim into local buffer */
    while (*operand == ' ' || *operand == '\t') operand++;
    size_t len = strlen(operand);
    while (len && (operand[len - 1] == ' ' || operand[len - 1] == '\t')) len--;
    if (!len) { asm_error(a, "empty operand"); return -1; }
    if (len >= 256) { asm_error(a, "operand too long"); return -1; }
    char buf[256];
    memcpy(buf, operand, len);
    buf[len] = 0;

    /* immediate */
    if (buf[0] == '#') {
        const char *err = NULL;
        e->value = expr_eval_x(ctx, buf + 1, &e->ev, &err);
        if (err) { asm_error(a, "immediate: %s", err); return -1; }
        e->mode = 7; e->reg = 4; e->is_imm = 1;
        e->undefined = ctx->undefined;
        return 0;
    }

    /* register direct */
    int is_addr;
    int r = parse_regname(buf, &is_addr);
    if (r >= 0) { e->mode = is_addr ? 1 : 0; e->reg = r; return 0; }

    /* -(An) / -(sp) */
    if (buf[0] == '-' && buf[1] == '(') {
        if ((buf[2] == 'a' || buf[2] == 'A') && buf[3] >= '0' && buf[3] <= '7' &&
            buf[4] == ')' && buf[5] == 0) {
            e->mode = 4; e->reg = buf[3] - '0';
            return 0;
        }
        if ((buf[2] == 's' || buf[2] == 'S') && (buf[3] == 'p' || buf[3] == 'P') &&
            buf[4] == ')' && buf[5] == 0) {
            e->mode = 4; e->reg = 7;
            return 0;
        }
        asm_error(a, "bad operand '%s' (expected -(aN))", buf);
        return -1;
    }

    /* (An) / (An)+ / (sp) / (sp)+ */
    if (buf[0] == '(' && (buf[1] == 'a' || buf[1] == 'A') &&
        buf[2] >= '0' && buf[2] <= '7') {
        if (buf[3] == ')' && buf[4] == 0) {
            e->mode = 2; e->reg = buf[2] - '0'; return 0;
        }
        if (buf[3] == ')' && buf[4] == '+' && buf[5] == 0) {
            e->mode = 3; e->reg = buf[2] - '0'; return 0;
        }
    }
    if (buf[0] == '(' && (buf[1] == 's' || buf[1] == 'S') &&
        (buf[2] == 'p' || buf[2] == 'P')) {
        if (buf[3] == ')' && buf[4] == 0) { e->mode = 2; e->reg = 7; return 0; }
        if (buf[3] == ')' && buf[4] == '+' && buf[5] == 0) { e->mode = 3; e->reg = 7; return 0; }
    }

    /* general form: expr(base[,index]) — find the last '(' */
    char *lp = strrchr(buf, '(');
    if (lp && buf[len - 1] == ')') {
        /* candidate addressing form; verify the inside is a valid base */
        char inside[128];
        size_t ilen = (size_t)(buf + len - 1 - lp - 1);
        if (ilen < sizeof inside) {
            memcpy(inside, lp + 1, ilen);
            inside[ilen] = 0;
            char probe[128];
            memcpy(probe, inside, ilen + 1);
            int is_pc, base_reg;
            EA tmp; memset(&tmp, 0, sizeof tmp);
            /* silent probe: parse_base reports errors, so pre-check cheaply */
            char *comma = strchr(probe, ',');
            if (comma) *comma = 0;
            char *b = skip_ws(probe);
            char *bend = b + strlen(b);
            while (bend > b && (bend[-1] == ' ' || bend[-1] == '\t')) *--bend = 0;
            int ok = ci_eq(b, "pc");
            if (!ok) {
                int ia;
                ok = parse_regname(b, &ia) >= 0 && ia;
            }
            if (ok) {
                *lp = 0;                       /* expr part */
                buf[len - 1] = 0;              /* drop trailing ')' */
                if (parse_base(a, inside, &is_pc, &base_reg, e) != 0) return -1;
                const char *err = NULL;
                if (lp == buf) {
                    /* "(a0)" with empty expr — only valid as plain (An) */
                    if (!is_pc && !e->has_index) {
                        e->mode = 2; e->reg = base_reg; return 0;
                    }
                    asm_error(a, "missing displacement before '('");
                    return -1;
                }
                e->value = expr_eval_x(ctx, buf, &e->ev, &err);
                if (err) { asm_error(a, "operand: %s", err); return -1; }
                e->undefined = ctx->undefined;
                if (is_pc) {
                    e->mode = 7;
                    e->reg = e->has_index ? 3 : 2;
                } else {
                    if (e->has_index) { e->mode = 6; e->reg = base_reg; }
                    else              { e->mode = 5; e->reg = base_reg; }
                }
                return 0;
            }
        }
        /* not a valid base — fall through and treat whole operand as expr */
    }

    /* plain expression → absolute address (auto .w/.l) */
    const char *err = NULL;
    e->value = expr_eval_x(ctx, buf, &e->ev, &err);
    if (err) { asm_error(a, "operand '%s': %s", buf, err); return -1; }
    e->undefined = ctx->undefined;
    e->mode = 7;
    if (a->object_mode && e->ev.has_sym) e->reg = 1;      /* symbol → abs.l in object mode */
    else if (e->undefined)              e->reg = 1;      /* worst case */
    else                                 e->reg = fits_abs_w(e->value) ? 0 : 1;
    return 0;
}

/* ---------- EA extension emission ---------- */
void ea_emit(Asm *a, EA *e, int imm_size) {
    ExprVal *ev = &e->ev;
    if (!ev_ok(a, ev)) return;

    if (e->is_imm) {
        emit_imm(a, e, imm_size);
        return;
    }
    switch (e->mode) {
    case 0: case 1: case 2: case 3: case 4:
        break;
    case 5: /* d16(An): literal displacement, but may carry an address symbol */
        if (a->object_mode && a->emit && ev->has_sym && !ev->complex)
            add_reloc(a, R_ABS16, ev->sym, ev->addend);
        if (a->emit && !e->undefined && (e->value < -32768 || e->value > 65535))
            asm_error(a, "displacement out of 16-bit range (%lld)", (long long)e->value);
        out16(a, (uint16_t)e->value);
        break;
    case 6: { /* d8(An,Xn) brief format */
        if (a->object_mode && a->emit && ev->has_sym)
            asm_error(a, "cannot relocate an 8-bit indexed displacement");
        int64_t d = e->value;
        if (a->emit && !e->undefined && (d < -128 || d > 127))
            asm_error(a, "indexed displacement out of 8-bit range (%lld)", (long long)d);
        uint16_t ext = (uint16_t)((e->idx_is_addr << 15) | (e->idx_reg << 12) |
                                  (e->idx_long << 11) | ((uint8_t)d));
        out16(a, ext);
        break;
    }
    case 7:
        switch (e->reg) {
        case 0: /* abs.w (constants only in object mode) */
            if (a->object_mode && a->emit && ev->has_sym)
                asm_error(a, "internal: symbol left in abs.w field");
            out16(a, (uint16_t)e->value);
            break;
        case 1: /* abs.l */
            if (a->object_mode && a->emit && ev->has_sym && !ev->complex)
                add_reloc(a, R_ABS32, ev->sym, ev->addend);
            out32(a, (uint32_t)e->value);
            break;
        case 2: { /* d16(PC) */
            if (a->object_mode && a->emit && ev->has_sym && !ev->complex &&
                !pcrel_resolved(a, ev))
                add_reloc(a, R_PCREL16, ev->sym, ev->addend);
            int64_t disp = e->value - (int64_t)a->pc; /* pc = ext word address */
            if (a->emit && !e->undefined && !pcrel_resolved(a, ev) &&
                (disp < -32768 || disp > 32767))
                asm_error(a, "pc-relative displacement out of range (%lld)",
                          (long long)disp);
            out16(a, (uint16_t)disp);
            break;
        }
        case 3: { /* d8(PC,Xn) */
            if (a->object_mode && a->emit && ev->has_sym && !ev->complex &&
                !pcrel_resolved(a, ev))
                add_reloc(a, R_PCREL8, ev->sym, ev->addend);
            int64_t disp = e->value - (int64_t)a->pc;
            if (a->emit && !e->undefined && !pcrel_resolved(a, ev) &&
                (disp < -128 || disp > 127))
                asm_error(a, "pc-indexed displacement out of range (%lld)",
                          (long long)disp);
            uint16_t ext = (uint16_t)((e->idx_is_addr << 15) | (e->idx_reg << 12) |
                                      (e->idx_long << 11) | ((uint8_t)disp));
            out16(a, ext);
            break;
        }
        default:
            asm_error(a, "internal: bad EA mode 7/%d", e->reg);
            break;
        }
        break;
    }
}

/* ---------- instruction encoding ---------- */
static int size_from_suffix(Asm *a, const char *suf, int allow_none) {
    if (!suf || !*suf) {
        if (allow_none) return 0;
        asm_error(a, "missing size suffix (.b/.w/.l)");
        return -1;
    }
    if (ci_eq(suf, "b")) return 1;
    if (ci_eq(suf, "w")) return 2;
    if (ci_eq(suf, "l")) return 4;
    asm_error(a, "bad size suffix '.%s' (use .b, .w or .l)", suf);
    return -1;
}

static int size_bits(int size) { /* 00=b 01=w 10=l */
    return size == 1 ? 0 : size == 2 ? 1 : 2;
}

/* condition codes */
static const struct { const char *name; int cc; } cc_tab[] = {
    { "t", 0 }, { "f", 1 }, { "hi", 2 }, { "ls", 3 }, { "cc", 4 }, { "hs", 4 },
    { "cs", 5 }, { "lo", 5 }, { "ne", 6 }, { "eq", 7 }, { "vc", 8 }, { "vs", 9 },
    { "pl", 10 }, { "mi", 11 }, { "ge", 12 }, { "lt", 13 }, { "gt", 14 }, { "le", 15 },
};

static int find_cc(const char *name) {
    for (size_t i = 0; i < sizeof cc_tab / sizeof cc_tab[0]; i++)
        if (ci_eq(name, cc_tab[i].name)) return cc_tab[i].cc;
    return -1;
}

static int branch_cc(const char *mn) {
    if (ci_eq(mn, "bra")) return 0;
    if (ci_eq(mn, "bsr")) return 1;
    if ((mn[0] == 'b' || mn[0] == 'B') && mn[1]) return find_cc(mn + 1);
    return -1;
}
static int db_cc(const char *mn) {
    if (ci_eq(mn, "dbra") || ci_eq(mn, "dbf")) return 1;
    if (ci_eq(mn, "dbt")) return 0;
    if ((mn[0] == 'd' || mn[0] == 'D') && (mn[1] == 'b' || mn[1] == 'B') && mn[2])
        return find_cc(mn + 2);
    return -1;
}
static int s_cc(const char *mn) {
    if (ci_eq(mn, "st")) return 0;
    if (ci_eq(mn, "sf")) return 1;
    if ((mn[0] == 's' || mn[0] == 'S') && mn[1]) return find_cc(mn + 1);
    return -1;
}

/* evaluate an operand that must be a plain expression (branch targets) */
static int eval_expr_operand(Asm *a, const char *s, ExprVal *ev) {
    const char *err = NULL;
    int64_t v = expr_eval_x(&a->ctx, s, ev, &err);
    if (err) { asm_error(a, "%s", err); return -1; }
    ev->value = v;
    return 0;
}

static void emit_branch(Asm *a, int cc, const char *target, int short_form,
                        int explicit_suffix) {
    ExprVal ev;
    if (eval_expr_operand(a, target, &ev) != 0) return;
    if (!ev_ok(a, &ev)) return;
    uint32_t instr = a->pc;
    int64_t disp = ev.value - (int64_t)(instr + 2);
    int resolved = pcrel_resolved(a, &ev);
    /* -O: no explicit suffix -> relax to the short form.  All passes use
       the same rule so sizes stay stable; the emit pass range-checks. */
    if (a->optimize && !explicit_suffix)
        short_form = 1;
    if (short_form) {
        if (a->emit && !a->ctx.undefined && resolved &&
            (disp < -128 || disp > 127 || disp == 0))
            asm_error(a, "short branch displacement %lld not encodable (use .w)",
                      (long long)disp);
        out8(a, (uint8_t)(0x60 | cc));                 /* opcode high byte */
        if (a->object_mode && a->emit && ev.has_sym && !ev.complex && !resolved)
            add_reloc(a, R_PCREL8, ev.sym, ev.addend); /* field = low byte of opword */
        out8(a, (uint8_t)disp);
    } else {
        out16(a, (uint16_t)(0x6000 | (cc << 8)));
        if (a->emit && !a->ctx.undefined && resolved && (disp < -32768 || disp > 32767))
            asm_error(a, "branch displacement out of range (%lld)", (long long)disp);
        if (a->object_mode && a->emit && ev.has_sym && !ev.complex && !resolved)
            add_reloc(a, R_PCREL16, ev.sym, ev.addend); /* field = displacement word */
        out16(a, (uint16_t)disp);
    }
}

/* ---- individual instruction groups ---- */

static int enc_move(Asm *a, const char *suf, char **ops, int nops) {
    int size = size_from_suffix(a, suf, 0);
    if (size < 0) return -1;
    if (nops != 2) { asm_error(a, "move expects 2 operands"); return -1; }

    /* usp forms: move.l usp,An = $4E68|An ; move.l An,usp = $4E60|An */
    int src_usp = ci_eq(ops[0], "usp"), dst_usp = ci_eq(ops[1], "usp");
    if (src_usp || dst_usp) {
        if (size != 4) { asm_error(a, "move usp requires .l"); return -1; }
        EA r;
        if (src_usp) {
            if (parse_ea(a, ops[1], &r) != 0) return -1;
            if (r.mode != 1) { asm_error(a, "move from usp: destination must be an address register"); return -1; }
            out16(a, (uint16_t)(0x4E68 | r.reg));
        } else {
            if (parse_ea(a, ops[0], &r) != 0) return -1;
            if (r.mode != 1) { asm_error(a, "move to usp: source must be an address register"); return -1; }
            out16(a, (uint16_t)(0x4E60 | r.reg));
        }
        return 0;
    }

    /* sr / ccr forms */
    int src_sr = ci_eq(ops[0], "sr"), src_ccr = ci_eq(ops[0], "ccr");
    int dst_sr = ci_eq(ops[1], "sr"), dst_ccr = ci_eq(ops[1], "ccr");
    if (src_sr || src_ccr || dst_sr || dst_ccr) {
        if (size != 2) { asm_error(a, "move to/from sr/ccr requires .w"); return -1; }
        if (src_ccr) { asm_error(a, "move from ccr requires a 68010+"); return -1; }
        if (src_sr && (dst_sr || dst_ccr)) { asm_error(a, "bad move sr,sr"); return -1; }
        EA ea;
        if (src_sr) {
            if (parse_ea(a, ops[1], &ea) != 0) return -1;
            if (!ea_is_data_alterable(&ea)) { asm_error(a, "move from sr: bad destination"); return -1; }
            out16(a, (uint16_t)(0x40C0 | (ea.mode << 3) | ea.reg));
            ea_emit(a, &ea, 2);
        } else {
            if (parse_ea(a, ops[0], &ea) != 0) return -1;
            if (!ea_is_data(&ea) || ea.mode == 1) {
                asm_error(a, "move to %s: bad source", dst_sr ? "sr" : "ccr");
                return -1;
            }
            uint16_t base = dst_sr ? 0x46C0 : 0x44C0;
            out16(a, (uint16_t)(base | (ea.mode << 3) | ea.reg));
            ea_emit(a, &ea, 2);
        }
        return 0;
    }

    EA src, dst;
    if (parse_ea(a, ops[0], &src) != 0) return -1;
    if (parse_ea(a, ops[1], &dst) != 0) return -1;

    if (src.mode == 1 && size == 1) {
        asm_error(a, "move.b from address register is not valid");
        return -1;
    }
    if (dst.is_imm || (dst.mode == 7 && (dst.reg == 2 || dst.reg == 3))) {
        asm_error(a, "move: invalid destination addressing mode");
        return -1;
    }
    if (dst.mode == 1 && size == 1) {
        asm_error(a, "move.b to address register is not valid (use move.w/l)");
        return -1;
    }
    if (src.mode == 7 && src.reg == 4 && dst.mode == 7 && dst.reg == 4) {
        asm_error(a, "move #imm,#imm is not valid");
        return -1;
    }

    static const uint16_t top[] = { 0, 0x1000, 0x3000, 0, 0x2000 }; /* by size */
    out16(a, (uint16_t)(top[size] | (dst.reg << 9) | (dst.mode << 6) |
                        (src.mode << 3) | src.reg));
    ea_emit(a, &src, size);
    ea_emit(a, &dst, size);
    return 0;
}

static int enc_moveq(Asm *a, char **ops, int nops) {
    if (nops != 2) { asm_error(a, "moveq expects #imm,Dn"); return -1; }
    EA imm, dn;
    if (parse_ea(a, ops[0], &imm) != 0) return -1;
    if (parse_ea(a, ops[1], &dn) != 0) return -1;
    if (!imm.is_imm) { asm_error(a, "moveq source must be immediate"); return -1; }
    if (dn.mode != 0) { asm_error(a, "moveq destination must be a data register"); return -1; }
    if (a->emit && !imm.undefined && (imm.value < -128 || imm.value > 255))
        asm_error(a, "moveq immediate out of range (%lld)", (long long)imm.value);
    out16(a, (uint16_t)(0x7000 | (dn.reg << 9) | ((uint8_t)imm.value)));
    return 0;
}

static int enc_lea(Asm *a, char **ops, int nops) {
    if (nops != 2) { asm_error(a, "lea expects <ea>,An"); return -1; }
    EA src, dst;
    if (parse_ea(a, ops[0], &src) != 0) return -1;
    if (parse_ea(a, ops[1], &dst) != 0) return -1;
    if (!ea_is_control(&src)) { asm_error(a, "lea: source must be a control addressing mode"); return -1; }
    if (dst.mode != 1) { asm_error(a, "lea: destination must be an address register"); return -1; }
    out16(a, (uint16_t)(0x41C0 | (dst.reg << 9) | (src.mode << 3) | src.reg));
    ea_emit(a, &src, 4);
    return 0;
}

static int enc_jmp_jsr(Asm *a, int is_jsr, char **ops, int nops) {
    if (nops != 1) { asm_error(a, "%s expects one operand", is_jsr ? "jsr" : "jmp"); return -1; }
    EA ea;
    if (parse_ea(a, ops[0], &ea) != 0) return -1;
    if (!ea_is_control(&ea)) { asm_error(a, "%s: bad addressing mode", is_jsr ? "jsr" : "jmp"); return -1; }
    out16(a, (uint16_t)((is_jsr ? 0x4E80 : 0x4EC0) | (ea.mode << 3) | ea.reg));
    ea_emit(a, &ea, 4);
    return 0;
}

static int enc_addq_subq(Asm *a, int is_sub, const char *suf, char **ops, int nops) {
    int size = size_from_suffix(a, suf, 0);
    if (size < 0) return -1;
    if (nops != 2) { asm_error(a, "%s expects #data,<ea>", is_sub ? "subq" : "addq"); return -1; }
    EA imm, ea;
    if (parse_ea(a, ops[0], &imm) != 0) return -1;
    if (parse_ea(a, ops[1], &ea) != 0) return -1;
    if (!imm.is_imm) { asm_error(a, "addq/subq source must be immediate"); return -1; }
    if (a->emit && !imm.undefined && (imm.value < 1 || imm.value > 8))
        asm_error(a, "quick value must be in 1..8 (got %lld)", (long long)imm.value);
    if (ea.is_imm || (ea.mode == 7 && (ea.reg == 2 || ea.reg == 3))) {
        asm_error(a, "addq/subq: invalid destination addressing mode");
        return -1;
    }
    if (ea.mode == 1 && size == 1) {
        asm_error(a, "addq/subq.b to an address register is not valid");
        return -1;
    }
    int data = (int)imm.value & 7; /* 8 encodes as 0 */
    out16(a, (uint16_t)(0x5000 | (data << 9) | (is_sub << 8) |
                        (size_bits(size) << 6) | (ea.mode << 3) | ea.reg));
    ea_emit(a, &ea, size);
    return 0;
}

static int enc_immediate(Asm *a, uint16_t base, const char *name,
                         const char *suf, char **ops, int nops) {
    /* ori/andi/eori to CCR / SR: fixed opcodes, byte immediate in a word */
    if (nops == 2 && (base == 0x0000 || base == 0x0200 || base == 0x0A00) &&
        (ci_eq(ops[1], "ccr") || ci_eq(ops[1], "sr"))) {
        int is_sr = ci_eq(ops[1], "sr");
        if (suf && *suf && !ci_eq(suf, "w")) {
            asm_error(a, "%s to %s requires .w", name, ops[1]);
            return -1;
        }
        EA imm;
        if (parse_ea(a, ops[0], &imm) != 0) return -1;
        if (!imm.is_imm) { asm_error(a, "%s source must be immediate", name); return -1; }
        out16(a, (uint16_t)(base | (is_sr ? 0x0040 : 0x0000) | 0x003C));
        emit_imm(a, &imm, 2);
        return 0;
    }
    int size = size_from_suffix(a, suf, 0);
    if (size < 0) return -1;
    if (nops != 2) { asm_error(a, "%s expects #imm,<ea>", name); return -1; }
    EA imm, ea;
    if (parse_ea(a, ops[0], &imm) != 0) return -1;
    if (parse_ea(a, ops[1], &ea) != 0) return -1;
    if (!imm.is_imm) { asm_error(a, "%s source must be immediate", name); return -1; }
    if (!ea_is_data_alterable(&ea)) {
        asm_error(a, "%s: destination must be data-alterable", name);
        return -1;
    }
    out16(a, (uint16_t)(base | (size_bits(size) << 6) | (ea.mode << 3) | ea.reg));
    emit_imm(a, &imm, size);
    ea_emit(a, &ea, size);
    return 0;
}

static int enc_binary(Asm *a, uint16_t base, const char *name, int dir_allowed,
                      const char *suf, char **ops, int nops) {
    /* dir_allowed: bit0 = <ea>,Dn allowed; bit1 = Dn,<ea> allowed */
    int size = size_from_suffix(a, suf, 0);
    if (size < 0) return -1;
    if (nops != 2) { asm_error(a, "%s expects two operands", name); return -1; }
    EA first, second;
    if (parse_ea(a, ops[0], &first) != 0) return -1;
    if (parse_ea(a, ops[1], &second) != 0) return -1;

    int dir; EA *ea; int dn;
    if (second.mode == 0 && (dir_allowed & 1)) {
        /* <ea>,Dn — preferred form (also resolves Dn,Dn unambiguously) */
        dir = 0; dn = second.reg; ea = &first;
        if (!ea_is_data(ea)) {
            asm_error(a, "%s <ea>,Dn: bad source addressing mode", name);
            return -1;
        }
    } else if (first.mode == 0 && (dir_allowed & 2)) {
        /* Dn,<ea> */
        dir = 1; dn = first.reg; ea = &second;
        if (!ea_is_data_alterable(ea)) {
            asm_error(a, "%s Dn,<ea>: destination must be data-alterable", name);
            return -1;
        }
    } else {
        asm_error(a, "%s: expected <ea>,Dn or Dn,<ea>", name);
        return -1;
    }
    out16(a, (uint16_t)(base | (dn << 9) | (dir << 8) |
                        (size_bits(size) << 6) | (ea->mode << 3) | ea->reg));
    ea_emit(a, ea, size);
    return 0;
}

static int enc_opa(Asm *a, uint16_t base, const char *name,
                   const char *suf, char **ops, int nops) {
    /* adda/suba/cmpa: <ea>,An with .w/.l */
    int size = size_from_suffix(a, suf, 0);
    if (size < 0) return -1;
    if (size == 1) { asm_error(a, "%s requires .w or .l", name); return -1; }
    if (nops != 2) { asm_error(a, "%s expects <ea>,An", name); return -1; }
    EA src, dst;
    if (parse_ea(a, ops[0], &src) != 0) return -1;
    if (parse_ea(a, ops[1], &dst) != 0) return -1;
    if (!ea_is_data(&src)) { asm_error(a, "%s: bad source addressing mode", name); return -1; }
    if (dst.mode != 1) { asm_error(a, "%s: destination must be an address register", name); return -1; }
    /* opmode field (bits 8-6): 011 = word, 111 = long */
    out16(a, (uint16_t)(base | (size == 4 ? 0x01C0 : 0x00C0) |
                        (dst.reg << 9) | (src.mode << 3) | src.reg));
    ea_emit(a, &src, size);
    return 0;
}

static int enc_unary(Asm *a, uint16_t base, const char *name,
                     const char *suf, char **ops, int nops) {
    int size = size_from_suffix(a, suf, 0);
    if (size < 0) return -1;
    if (nops != 1) { asm_error(a, "%s expects one operand", name); return -1; }
    EA ea;
    if (parse_ea(a, ops[0], &ea) != 0) return -1;
    int ok = ea_is_data_alterable(&ea);
    if (!ok && !strcmp(name, "tst") && ea.mode == 1 && size != 1) ok = 1;
    if (!ok) { asm_error(a, "%s: bad addressing mode", name); return -1; }
    out16(a, (uint16_t)(base | (size_bits(size) << 6) | (ea.mode << 3) | ea.reg));
    ea_emit(a, &ea, size);
    return 0;
}

static int enc_dbcc(Asm *a, int cc, char **ops, int nops) {
    if (nops != 2) { asm_error(a, "dbcc expects Dn,label"); return -1; }
    EA dn;
    if (parse_ea(a, ops[0], &dn) != 0) return -1;
    if (dn.mode != 0) { asm_error(a, "dbcc: first operand must be a data register"); return -1; }
    ExprVal ev;
    if (eval_expr_operand(a, ops[1], &ev) != 0) return -1;
    if (!ev_ok(a, &ev)) return -1;
    int resolved = pcrel_resolved(a, &ev);
    out16(a, (uint16_t)(0x50C8 | (cc << 8) | dn.reg));
    int64_t disp = ev.value - (int64_t)a->pc; /* pc = displacement word address */
    if (a->emit && !a->ctx.undefined && resolved && (disp < -32768 || disp > 32767))
        asm_error(a, "dbcc displacement out of range (%lld)", (long long)disp);
    if (a->object_mode && a->emit && ev.has_sym && !ev.complex && !resolved)
        add_reloc(a, R_PCREL16, ev.sym, ev.addend);
    out16(a, (uint16_t)disp);
    return 0;
}

static int enc_scc(Asm *a, int cc, char **ops, int nops) {
    if (nops != 1) { asm_error(a, "scc expects one operand"); return -1; }
    EA ea;
    if (parse_ea(a, ops[0], &ea) != 0) return -1;
    if (!ea_is_data_alterable(&ea)) { asm_error(a, "scc: bad addressing mode"); return -1; }
    out16(a, (uint16_t)(0x50C0 | (cc << 8) | (ea.mode << 3) | ea.reg));
    ea_emit(a, &ea, 1);
    return 0;
}

static int enc_simple(Asm *a, uint16_t op, const char *name, char **ops, int nops) {
    if (nops != 0) { asm_error(a, "%s takes no operands", name); return -1; }
    out16(a, op);
    return 0;
}

/* ---- shifts / rotates ----
 * register form: 1110 ccc d ss i tt rrr  (ccc=count/reg, d=dir, ss=size,
 *                i=0 imm count / 1 reg count, tt=type, rrr=dest Dn)
 * memory form:   1110 ttt d 11 mmm rrr  (always word, one bit)            */
static int enc_shift(Asm *a, int type, int dr, const char *name,
                     const char *suf, char **ops, int nops) {
    if (nops == 1) { /* memory form */
        if (suf && *suf && !ci_eq(suf, "w")) {
            asm_error(a, "%s: memory form is always word-sized", name);
            return -1;
        }
        EA ea;
        if (parse_ea(a, ops[0], &ea) != 0) return -1;
        if (!ea_is_memory_alterable(&ea) || ea.is_imm ||
            (ea.mode == 7 && (ea.reg == 2 || ea.reg == 3))) {
            asm_error(a, "%s: bad memory addressing mode", name);
            return -1;
        }
        out16(a, (uint16_t)(0xE000 | (type << 9) | (dr << 8) | 0x00C0 |
                            (ea.mode << 3) | ea.reg));
        ea_emit(a, &ea, 2);
        return 0;
    }
    if (nops != 2) { asm_error(a, "%s expects Dn,Dn / #n,Dn / <mem>", name); return -1; }
    int size = size_from_suffix(a, suf, 1);
    if (size < 0) return -1;
    if (size == 0) size = 2;
    EA cnt, dn;
    if (parse_ea(a, ops[0], &cnt) != 0) return -1;
    if (parse_ea(a, ops[1], &dn) != 0) return -1;
    if (dn.mode != 0) { asm_error(a, "%s: destination must be a data register", name); return -1; }
    int ir = 0, cval = 0;
    if (cnt.is_imm) {
        if (a->emit && !cnt.undefined && (cnt.value < 1 || cnt.value > 8))
            asm_error(a, "%s: immediate count must be 1..8 (%lld)", name, (long long)cnt.value);
        cval = (int)cnt.value & 7; /* 8 encodes as 0 */
    } else if (cnt.mode == 0) {
        ir = 1; cval = cnt.reg;
    } else {
        asm_error(a, "%s: count must be #n or Dn", name);
        return -1;
    }
    out16(a, (uint16_t)(0xE000 | (cval << 9) | (dr << 8) | (size_bits(size) << 6) |
                        (ir << 5) | (type << 3) | dn.reg));
    return 0;
}

/* ---- movem ----
 * word = 0x4880 | (dr<<10) | (is_long<<6) | ea ; mask word follows.
 * Mask convention (68000): bit 0 = D0 .. bit 7 = D7, bit 8 = A0 .. bit 15 = A7.
 * For a predecrement EA the mask is emitted bit-reversed (bit 15 = D0 ..
 * bit 0 = A7); enc_movem applies that reversal. */
static int parse_reglist(Asm *a, const char *s, uint16_t *mask) {
    *mask = 0;
    char buf[128];
    size_t n = strlen(s);
    if (n >= sizeof buf) { asm_error(a, "movem: register list too long"); return -1; }
    memcpy(buf, s, n + 1);
    char *p = buf;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        char item[32];
        int k = 0;
        while (*p && *p != '/' && k + 1 < (int)sizeof item) item[k++] = *p++;
        item[k] = 0;
        if (*p == '/') p++;
        /* item = reg or reg-reg */
        char *dash = strchr(item, '-');
        int is_addr;
        int r1 = parse_regname(item, &is_addr);
        if (r1 < 0 && dash) {
            *dash = 0;
            r1 = parse_regname(item, &is_addr);
            int is_addr2;
            int r2 = parse_regname(dash + 1, &is_addr2);
            if (r1 < 0 || r2 < 0 || is_addr != is_addr2 || r2 < r1) {
                asm_error(a, "movem: bad register range '%s'", item);
                return -1;
            }
            for (int r = r1; r <= r2; r++) *mask |= (uint16_t)(1u << (r + (is_addr ? 8 : 0)));
        } else {
            if (r1 < 0) { asm_error(a, "movem: bad register '%s'", item); return -1; }
            *mask |= (uint16_t)(1u << (r1 + (is_addr ? 8 : 0)));
        }
    }
    if (!*mask) { asm_error(a, "movem: empty register list"); return -1; }
    return 0;
}

static int is_reglist(const char *s) {
    char c0 = s[0];
    if (!((c0 == 'd' || c0 == 'D' || c0 == 'a' || c0 == 'A') &&
          s[1] >= '0' && s[1] <= '7')) return 0;
    return 1;
}

static int enc_movem(Asm *a, const char *suf, char **ops, int nops) {
    if (nops != 2) { asm_error(a, "movem expects reglist,<ea> or <ea>,reglist"); return -1; }
    int size = size_from_suffix(a, suf, 1);
    if (size < 0) return -1;
    if (size == 0) size = 4; /* default .l */
    if (size == 1) { asm_error(a, "movem requires .w or .l"); return -1; }
    int dr; const char *list_s; const char *ea_s;
    if (is_reglist(ops[0])) { dr = 0; list_s = ops[0]; ea_s = ops[1]; }
    else if (is_reglist(ops[1])) { dr = 1; list_s = ops[1]; ea_s = ops[0]; }
    else { asm_error(a, "movem: one operand must be a register list"); return -1; }
    uint16_t mask;
    if (parse_reglist(a, list_s, &mask) != 0) return -1;
    EA ea;
    if (parse_ea(a, ea_s, &ea) != 0) return -1;
    if (ea.is_imm || (ea.mode == 7 && (ea.reg == 2 || ea.reg == 3)) ||
        ea.mode == 0 || ea.mode == 1) {
        asm_error(a, "movem: bad addressing mode"); return -1;
    }
    if (dr == 1 && ea.mode == 4) { asm_error(a, "movem: predecrement only valid register-to-memory"); return -1; }
    out16(a, (uint16_t)(0x4880 | (dr << 10) | ((size == 4) << 6) |
                        (ea.mode << 3) | ea.reg));
    ea_emit(a, &ea, size);
    if (ea.mode == 4) {          /* predecrement: emit the mask bit-reversed */
        uint16_t rev = 0;
        for (int b = 0; b < 16; b++)
            if (mask & (1u << b)) rev |= (uint16_t)(1u << (15 - b));
        mask = rev;
    }
    out16(a, mask);
    return 0;
}

/* ---- bit operations ----
 * dynamic: 0000 ddd 1 kk mmm rrr   static: 0000 1000 kk mmm rrr + imm word */
static int enc_bitop(Asm *a, int kind, const char *name, char **ops, int nops) {
    if (nops != 2) { asm_error(a, "%s expects bit,<ea>", name); return -1; }
    EA bit, ea;
    if (parse_ea(a, ops[0], &bit) != 0) return -1;
    if (parse_ea(a, ops[1], &ea) != 0) return -1;
    if (ea.is_imm || ea.mode == 1 || (ea.mode == 7 && (ea.reg == 2 || ea.reg == 3))) {
        asm_error(a, "%s: bad destination addressing mode", name);
        return -1;
    }
    if (bit.is_imm) { /* static form */
        if (a->emit && !bit.undefined && (bit.value < 0 || bit.value > 31))
            asm_error(a, "%s: bit number out of range (%lld)", name, (long long)bit.value);
        out16(a, (uint16_t)(0x0800 | (kind << 6) | (ea.mode << 3) | ea.reg));
        emit_imm(a, &bit, 2);   /* static bit ops: bit-number word comes first */
        ea_emit(a, &ea, 1);
        return 0;
    }
    /* dynamic form: bit number in Dn */
    if (bit.mode != 0) { asm_error(a, "%s: bit number must be #n or Dn", name); return -1; }
    if (kind != 0 && !ea_is_data_alterable(&ea)) {
        asm_error(a, "%s: destination must be data-alterable", name);
        return -1;
    }
    if (kind == 0 && !ea_is_data(&ea)) {
        asm_error(a, "btst: destination must be a data mode", name);
        return -1;
    }
    out16(a, (uint16_t)(0x0100 | (kind << 6) | (bit.reg << 9) |
                        (ea.mode << 3) | ea.reg));
    ea_emit(a, &ea, 1);
    return 0;
}

/* ---- BCD / addx/subx: register or predecrement pair ---- */
static int enc_pair(Asm *a, uint16_t base, const char *name, int with_size,
                    const char *suf, char **ops, int nops) {
    int size = 1;
    if (with_size) {
        size = size_from_suffix(a, suf, 1);
        if (size < 0) return -1;
        if (size == 0) size = 2;
    }
    if (nops != 2) { asm_error(a, "%s expects two operands", name); return -1; }
    EA x, y;
    if (parse_ea(a, ops[0], &x) != 0) return -1;
    if (parse_ea(a, ops[1], &y) != 0) return -1;
    if (x.mode == 0 && y.mode == 0) { /* Dx,Dy */
        out16(a, (uint16_t)(base | (y.reg << 9) |
                            (with_size ? (size_bits(size) << 6) : 0) | x.reg));
        return 0;
    }
    if (x.mode == 4 && y.mode == 4) { /* -(Ax),-(Ay) */
        out16(a, (uint16_t)((base | 0x08) | (y.reg << 9) |
                            (with_size ? (size_bits(size) << 6) : 0) | x.reg));
        return 0;
    }
    asm_error(a, "%s: operands must be Dn,Dn or -(An),-(An)", name);
    return -1;
}

/* ---- cmpm (Ay)+,(Ax)+ : 1011 aaa 0 ss 001 mmm ---- */
static int enc_cmpm(Asm *a, const char *suf, char **ops, int nops) {
    int size = size_from_suffix(a, suf, 1);
    if (size < 0) return -1;
    if (size == 0) size = 2;
    if (nops != 2) { asm_error(a, "cmpm expects (Ay)+,(Ax)+"); return -1; }
    EA x, y;
    if (parse_ea(a, ops[0], &x) != 0) return -1;
    if (parse_ea(a, ops[1], &y) != 0) return -1;
    if (x.mode != 3 || y.mode != 3) {
        asm_error(a, "cmpm: both operands must be (An)+");
        return -1;
    }
    out16(a, (uint16_t)(0xB108 | (y.reg << 9) | (size_bits(size) << 6) | x.reg));
    return 0;
}

/* ---- chk <ea>,Dn : 0100 ddd 1 ss mmm rrr (ss 01=w, 11=l) ---- */
static int enc_chk(Asm *a, const char *suf, char **ops, int nops) {
    int size = size_from_suffix(a, suf, 1);
    if (size < 0) return -1;
    if (size == 0) size = 2;
    if (size == 1) { asm_error(a, "chk requires .w or .l"); return -1; }
    if (nops != 2) { asm_error(a, "chk expects <ea>,Dn"); return -1; }
    EA src, dn;
    if (parse_ea(a, ops[0], &src) != 0) return -1;
    if (parse_ea(a, ops[1], &dn) != 0) return -1;
    if (!ea_is_data(&src) || src.is_imm) { asm_error(a, "chk: bad source addressing mode"); return -1; }
    if (dn.mode != 0) { asm_error(a, "chk: destination must be a data register"); return -1; }
    /* the emulator (like the real 68000) can only decode chk.l with Dn/abs.w */
    if (size == 4 && !(src.mode == 0 || (src.mode == 7 && src.reg == 0)))
        asm_error(a, "chk.l: source must be Dn or abs.w");
    out16(a, (uint16_t)(0x4180 | (dn.reg << 9) | (size == 4 ? 0x40 : 0) |
                        (src.mode << 3) | src.reg));
    ea_emit(a, &src, size);
    return 0;
}

/* ---- mulu/muls/divu/divs <ea>,Dn : source always .w ---- */
static int enc_muldiv(Asm *a, uint16_t base, const char *name, char **ops, int nops) {
    if (nops != 2) { asm_error(a, "%s expects <ea>,Dn", name); return -1; }
    EA src, dn;
    if (parse_ea(a, ops[0], &src) != 0) return -1;
    if (parse_ea(a, ops[1], &dn) != 0) return -1;
    if (!ea_is_data(&src) || src.is_imm) { asm_error(a, "%s: bad source addressing mode", name); return -1; }
    if (dn.mode != 0) { asm_error(a, "%s: destination must be a data register", name); return -1; }
    out16(a, (uint16_t)(base | (dn.reg << 9) | (src.mode << 3) | src.reg));
    ea_emit(a, &src, 2);
    return 0;
}

/* ---- exg ---- */
static int enc_exg(Asm *a, char **ops, int nops) {
    if (nops != 2) { asm_error(a, "exg expects two registers"); return -1; }
    EA x, y;
    if (parse_ea(a, ops[0], &x) != 0) return -1;
    if (parse_ea(a, ops[1], &y) != 0) return -1;
    if (x.mode > 1 || y.mode > 1) { asm_error(a, "exg: operands must be registers"); return -1; }
    int kind;
    if (x.mode == 0 && y.mode == 0) kind = 0x08;      /* Dx,Dy */
    else if (x.mode == 1 && y.mode == 1) kind = 0x09; /* Ax,Ay */
    else kind = 0x11;                                 /* Dx,Ay or Ax,Dx */
    out16(a, (uint16_t)(0xC100 | (x.reg << 9) | (kind << 3) | y.reg));
    return 0;
}

/* ---- link / unlk ---- */
static int enc_link(Asm *a, char **ops, int nops) {
    if (nops != 2) { asm_error(a, "link expects An,#disp"); return -1; }
    EA an, disp;
    if (parse_ea(a, ops[0], &an) != 0) return -1;
    if (parse_ea(a, ops[1], &disp) != 0) return -1;
    if (an.mode != 1) { asm_error(a, "link: first operand must be an address register"); return -1; }
    if (!disp.is_imm) { asm_error(a, "link: displacement must be immediate"); return -1; }
    out16(a, (uint16_t)(0x4E50 | an.reg));
    emit_imm(a, &disp, 2);
    return 0;
}

/* ---------- dispatcher ---------- */
int asm_pattern_mnemonic(const char *mn) {
    return branch_cc(mn) >= 0 || db_cc(mn) >= 0 || s_cc(mn) >= 0;
}

int encode_instruction(Asm *a, const char *mn, const char *suffix,
                       char **ops, int nops) {
    int cc;

    /* exact mnemonics first */
    if (ci_eq(mn, "nop"))     return enc_simple(a, 0x4E71, "nop", ops, nops);
    if (ci_eq(mn, "reset"))   return enc_simple(a, 0x4E70, "reset", ops, nops);
    if (ci_eq(mn, "rte"))     return enc_simple(a, 0x4E73, "rte", ops, nops);
    if (ci_eq(mn, "rts"))     return enc_simple(a, 0x4E75, "rts", ops, nops);
    if (ci_eq(mn, "rtr"))     return enc_simple(a, 0x4E77, "rtr", ops, nops);
    if (ci_eq(mn, "trapv"))   return enc_simple(a, 0x4E76, "trapv", ops, nops);
    if (ci_eq(mn, "illegal")) return enc_simple(a, 0x4AFC, "illegal", ops, nops);

    if (ci_eq(mn, "move"))  return enc_move(a, suffix, ops, nops);
    if (ci_eq(mn, "moveq")) return enc_moveq(a, ops, nops);
    if (ci_eq(mn, "lea"))   return enc_lea(a, ops, nops);
    if (ci_eq(mn, "jmp"))   return enc_jmp_jsr(a, 0, ops, nops);
    if (ci_eq(mn, "jsr"))   return enc_jmp_jsr(a, 1, ops, nops);
    if (ci_eq(mn, "addq"))  return enc_addq_subq(a, 0, suffix, ops, nops);
    if (ci_eq(mn, "subq"))  return enc_addq_subq(a, 1, suffix, ops, nops);

    if (ci_eq(mn, "ori"))  return enc_immediate(a, 0x0000, "ori", suffix, ops, nops);
    if (ci_eq(mn, "andi")) return enc_immediate(a, 0x0200, "andi", suffix, ops, nops);
    if (ci_eq(mn, "subi")) return enc_immediate(a, 0x0400, "subi", suffix, ops, nops);
    if (ci_eq(mn, "addi")) return enc_immediate(a, 0x0600, "addi", suffix, ops, nops);
    if (ci_eq(mn, "eori")) return enc_immediate(a, 0x0A00, "eori", suffix, ops, nops);
    if (ci_eq(mn, "cmpi")) return enc_immediate(a, 0x0C00, "cmpi", suffix, ops, nops);

    if (ci_eq(mn, "add"))  return enc_binary(a, 0xD000, "add", 3, suffix, ops, nops);
    if (ci_eq(mn, "sub"))  return enc_binary(a, 0x9000, "sub", 3, suffix, ops, nops);
    if (ci_eq(mn, "and"))  return enc_binary(a, 0xC000, "and", 3, suffix, ops, nops);
    if (ci_eq(mn, "or"))   return enc_binary(a, 0x8000, "or", 3, suffix, ops, nops);
    if (ci_eq(mn, "cmp"))  return enc_binary(a, 0xB000, "cmp", 1, suffix, ops, nops);
    if (ci_eq(mn, "eor"))  return enc_binary(a, 0xB000, "eor", 2, suffix, ops, nops);
    if (ci_eq(mn, "adda")) return enc_opa(a, 0xD000, "adda", suffix, ops, nops);
    if (ci_eq(mn, "suba")) return enc_opa(a, 0x9000, "suba", suffix, ops, nops);
    if (ci_eq(mn, "cmpa")) return enc_opa(a, 0xB000, "cmpa", suffix, ops, nops);

    if (ci_eq(mn, "negx")) return enc_unary(a, 0x4000, "negx", suffix, ops, nops);
    if (ci_eq(mn, "clr"))  return enc_unary(a, 0x4200, "clr", suffix, ops, nops);
    if (ci_eq(mn, "neg"))  return enc_unary(a, 0x4400, "neg", suffix, ops, nops);
    if (ci_eq(mn, "not"))  return enc_unary(a, 0x4600, "not", suffix, ops, nops);
    if (ci_eq(mn, "tst"))  return enc_unary(a, 0x4A00, "tst", suffix, ops, nops);

    if (ci_eq(mn, "stop")) {
        if (nops != 1) { asm_error(a, "stop expects #imm"); return -1; }
        EA imm;
        if (parse_ea(a, ops[0], &imm) != 0) return -1;
        if (!imm.is_imm) { asm_error(a, "stop source must be immediate"); return -1; }
        out16(a, 0x4E72);
        emit_imm(a, &imm, 2);
        return 0;
    }
    if (ci_eq(mn, "trap")) {
        if (nops != 1) { asm_error(a, "trap expects #n"); return -1; }
        EA imm;
        if (parse_ea(a, ops[0], &imm) != 0) return -1;
        if (!imm.is_imm) { asm_error(a, "trap source must be immediate"); return -1; }
        if (a->emit && !imm.undefined && (imm.value < 0 || imm.value > 15))
            asm_error(a, "trap vector must be in 0..15");
        out16(a, (uint16_t)(0x4E40 | ((int)imm.value & 15)));
        return 0;
    }
    if (ci_eq(mn, "swap")) {
        if (nops != 1) { asm_error(a, "swap expects Dn"); return -1; }
        EA dn;
        if (parse_ea(a, ops[0], &dn) != 0) return -1;
        if (dn.mode != 0) { asm_error(a, "swap expects a data register"); return -1; }
        out16(a, (uint16_t)(0x4840 | dn.reg));
        return 0;
    }
    if (ci_eq(mn, "ext")) {
        int size = size_from_suffix(a, suffix, 0);
        if (size < 0) return -1;
        if (size == 1) { asm_error(a, "ext requires .w or .l"); return -1; }
        if (nops != 1) { asm_error(a, "ext expects Dn"); return -1; }
        EA dn;
        if (parse_ea(a, ops[0], &dn) != 0) return -1;
        if (dn.mode != 0) { asm_error(a, "ext expects a data register"); return -1; }
        out16(a, (uint16_t)((size == 2 ? 0x4880 : 0x48C0) | dn.reg));
        return 0;
    }

    /* shifts / rotates: type 0=AS 1=LS 2=ROX 3=RO; left = dr 1 */
    if (ci_eq(mn, "asl")) return enc_shift(a, 0, 1, "asl", suffix, ops, nops);
    if (ci_eq(mn, "asr")) return enc_shift(a, 0, 0, "asr", suffix, ops, nops);
    if (ci_eq(mn, "lsl")) return enc_shift(a, 1, 1, "lsl", suffix, ops, nops);
    if (ci_eq(mn, "lsr")) return enc_shift(a, 1, 0, "lsr", suffix, ops, nops);
    if (ci_eq(mn, "roxl")) return enc_shift(a, 2, 1, "roxl", suffix, ops, nops);
    if (ci_eq(mn, "roxr")) return enc_shift(a, 2, 0, "roxr", suffix, ops, nops);
    if (ci_eq(mn, "rol"))  return enc_shift(a, 3, 1, "rol", suffix, ops, nops);
    if (ci_eq(mn, "ror"))  return enc_shift(a, 3, 0, "ror", suffix, ops, nops);

    if (ci_eq(mn, "movem")) return enc_movem(a, suffix, ops, nops);

    if (ci_eq(mn, "btst")) return enc_bitop(a, 0, "btst", ops, nops);
    if (ci_eq(mn, "bchg")) return enc_bitop(a, 1, "bchg", ops, nops);
    if (ci_eq(mn, "bclr")) return enc_bitop(a, 2, "bclr", ops, nops);
    if (ci_eq(mn, "bset")) return enc_bitop(a, 3, "bset", ops, nops);

    if (ci_eq(mn, "abcd")) return enc_pair(a, 0xC100, "abcd", 0, NULL, ops, nops);
    if (ci_eq(mn, "sbcd")) return enc_pair(a, 0x8100, "sbcd", 0, NULL, ops, nops);
    if (ci_eq(mn, "addx")) return enc_pair(a, 0xD100, "addx", 1, suffix, ops, nops);
    if (ci_eq(mn, "subx")) return enc_pair(a, 0x9100, "subx", 1, suffix, ops, nops);

    if (ci_eq(mn, "nbcd")) {
        if (nops != 1) { asm_error(a, "nbcd expects one operand"); return -1; }
        EA ea;
        if (parse_ea(a, ops[0], &ea) != 0) return -1;
        if (!ea_is_data_alterable(&ea)) { asm_error(a, "nbcd: bad addressing mode"); return -1; }
        out16(a, (uint16_t)(0x4800 | (ea.mode << 3) | ea.reg));
        ea_emit(a, &ea, 1);
        return 0;
    }
    if (ci_eq(mn, "cmpm")) return enc_cmpm(a, suffix, ops, nops);
    if (ci_eq(mn, "chk"))  return enc_chk(a, suffix, ops, nops);

    if (ci_eq(mn, "mulu")) return enc_muldiv(a, 0xC0C0, "mulu", ops, nops);
    if (ci_eq(mn, "muls")) return enc_muldiv(a, 0xC1C0, "muls", ops, nops);
    if (ci_eq(mn, "divu")) return enc_muldiv(a, 0x80C0, "divu", ops, nops);
    if (ci_eq(mn, "divs")) return enc_muldiv(a, 0x81C0, "divs", ops, nops);

    if (ci_eq(mn, "exg")) return enc_exg(a, ops, nops);
    if (ci_eq(mn, "link")) return enc_link(a, ops, nops);
    if (ci_eq(mn, "unlk")) {
        if (nops != 1) { asm_error(a, "unlk expects An"); return -1; }
        EA an;
        if (parse_ea(a, ops[0], &an) != 0) return -1;
        if (an.mode != 1) { asm_error(a, "unlk: operand must be an address register"); return -1; }
        out16(a, (uint16_t)(0x4E58 | an.reg));
        return 0;
    }
    if (ci_eq(mn, "pea")) {
        if (nops != 1) { asm_error(a, "pea expects <ea>"); return -1; }
        EA ea;
        if (parse_ea(a, ops[0], &ea) != 0) return -1;
        if (!ea_is_control(&ea)) { asm_error(a, "pea: source must be a control addressing mode"); return -1; }
        out16(a, (uint16_t)(0x4840 | (ea.mode << 3) | ea.reg));
        ea_emit(a, &ea, 4);
        return 0;
    }
    if (ci_eq(mn, "tas")) {
        if (nops != 1) { asm_error(a, "tas expects <ea>"); return -1; }
        EA ea;
        if (parse_ea(a, ops[0], &ea) != 0) return -1;
        if (!ea_is_data_alterable(&ea)) { asm_error(a, "tas: bad addressing mode"); return -1; }
        out16(a, (uint16_t)(0x4AC0 | (ea.mode << 3) | ea.reg));
        ea_emit(a, &ea, 1);
        return 0;
    }

    /* pattern mnemonics */
    if ((cc = branch_cc(mn)) >= 0) {
        if (nops != 1) { asm_error(a, "%s expects a target", mn); return -1; }
        int short_form = 0, explicit = 0;
        if (suffix && *suffix) {
            explicit = 1;
            if (ci_eq(suffix, "s")) short_form = 1;
            else if (ci_eq(suffix, "w")) short_form = 0;
            else { asm_error(a, "bad branch suffix '.%s' (use .s or .w)", suffix); return -1; }
        }
        emit_branch(a, cc, ops[0], short_form, explicit);
        return 0;
    }
    if ((cc = db_cc(mn)) >= 0) return enc_dbcc(a, cc, ops, nops);
    if ((cc = s_cc(mn)) >= 0)  return enc_scc(a, cc, ops, nops);

    asm_error(a, "unknown mnemonic '%s'", mn);
    return -1;
}
