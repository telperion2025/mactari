/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* expr.c — expression evaluation (recursive descent, char level)
 *
 * Precedence (low to high):  |  ^  &  << >>  + -  * / %  unary  primary
 * Literals:  $hex  %binary  0xhex  decimal  'c'  * (current pc)
 * Symbols are looked up in ctx->cur, then ctx->prev; unknown symbols
 * set ctx->undefined and evaluate to 0.
 */
#include "internal.h"
#include <ctype.h>
#include <string.h>

typedef struct {
    ExprCtx    *ctx;
    const char *p;
    const char *err;
} P;

static void skip_ws(P *p) {
    while (*p->p == ' ' || *p->p == '\t') p->p++;
}

static int64_t parse_bor(P *p);

static int64_t lookup_sym(P *p, const char *start, int len) {
    char buf[128];
    if (len <= 0 || len >= (int)sizeof buf) {
        p->err = "identifier too long";
        return 0;
    }
    memcpy(buf, start, len);
    buf[len] = 0;
    p->ctx->n_syms++;
    Symbol *s = NULL;
    if (p->ctx->cur)  s = symtab_lookup(p->ctx->cur, buf);
    if ((!s || !s->defined) && p->ctx->prev)
        s = symtab_lookup(p->ctx->prev, buf);
    if (!s || !s->defined) {
        p->ctx->undefined = 1;
        return 0;
    }
    return s->value;
}

static int64_t parse_primary(P *p) {
    skip_ws(p);
    char c = *p->p;

    if (c == '(') {
        p->p++;
        int64_t v = parse_bor(p);
        skip_ws(p);
        if (*p->p != ')') { if (!p->err) p->err = "expected ')'"; return 0; }
        p->p++;
        return v;
    }
    if (c == '$') {
        p->p++;
        int64_t v = 0; int n = 0;
        while (isxdigit((uint8_t)*p->p)) {
            char d = *p->p++;
            v = v * 16 + (isdigit((uint8_t)d) ? d - '0' : tolower((uint8_t)d) - 'a' + 10);
            n++;
        }
        if (!n) { p->err = "bad hexadecimal literal"; return 0; }
        return v;
    }
    if (c == '%') {
        p->p++;
        int64_t v = 0; int n = 0;
        while (*p->p == '0' || *p->p == '1') { v = v * 2 + (*p->p++ - '0'); n++; }
        if (!n) { p->err = "bad binary literal"; return 0; }
        return v;
    }
    if (c == '0' && (p->p[1] == 'x' || p->p[1] == 'X')) {
        p->p += 2;
        int64_t v = 0; int n = 0;
        while (isxdigit((uint8_t)*p->p)) {
            char d = *p->p++;
            v = v * 16 + (isdigit((uint8_t)d) ? d - '0' : tolower((uint8_t)d) - 'a' + 10);
            n++;
        }
        if (!n) { p->err = "bad hexadecimal literal"; return 0; }
        return v;
    }
    if (isdigit((uint8_t)c)) {
        int64_t v = 0;
        while (isdigit((uint8_t)*p->p)) v = v * 10 + (*p->p++ - '0');
        return v;
    }
    if (c == '\'') {
        p->p++;
        if (!*p->p) { p->err = "bad character constant"; return 0; }
        int64_t v = (uint8_t)*p->p++;
        if (*p->p != '\'') { p->err = "bad character constant"; return 0; }
        p->p++;
        return v;
    }
    if (c == '*') { p->p++; return (int64_t)p->ctx->pc; }
    if (isalpha((uint8_t)c) || c == '_' || c == '.') {
        const char *start = p->p;
        while (isalnum((uint8_t)*p->p) || *p->p == '_' || *p->p == '.') p->p++;
        return lookup_sym(p, start, (int)(p->p - start));
    }
    if (!p->err) p->err = "expected a number, symbol, '*' or '('";
    return 0;
}

static int64_t parse_unary(P *p) {
    skip_ws(p);
    if (*p->p == '-') { p->p++; return -parse_unary(p); }
    if (*p->p == '+') { p->p++; return  parse_unary(p); }
    if (*p->p == '~') { p->p++; return ~parse_unary(p); }
    return parse_primary(p);
}

static int64_t parse_mult(P *p) {
    int64_t v = parse_unary(p);
    for (;;) {
        skip_ws(p);
        char op = *p->p;
        if (op != '*' && op != '/' && op != '%') return v;
        p->p++;
        int64_t r = parse_unary(p);
        if (p->err) return 0;
        if (op == '*') v *= r;
        else {
            if (!r) { p->err = "division by zero"; return 0; }
            v = (op == '/') ? v / r : v % r;
        }
    }
}

static int64_t parse_add(P *p) {
    int64_t v = parse_mult(p);
    for (;;) {
        skip_ws(p);
        char op = *p->p;
        if (op != '+' && op != '-') return v;
        p->p++;
        int64_t r = parse_mult(p);
        if (p->err) return 0;
        v = (op == '+') ? v + r : v - r;
    }
}

static int64_t parse_shift(P *p) {
    int64_t v = parse_add(p);
    for (;;) {
        skip_ws(p);
        if (p->p[0] == '<' && p->p[1] == '<') {
            p->p += 2;
            int64_t r = parse_add(p);
            if (p->err) return 0;
            v <<= r;
        } else if (p->p[0] == '>' && p->p[1] == '>') {
            p->p += 2;
            int64_t r = parse_add(p);
            if (p->err) return 0;
            v >>= r;
        } else return v;
    }
}

static int64_t parse_band(P *p) {
    int64_t v = parse_shift(p);
    for (;;) {
        skip_ws(p);
        if (*p->p != '&') return v;
        p->p++;
        int64_t r = parse_shift(p);
        if (p->err) return 0;
        v &= r;
    }
}

static int64_t parse_bxor(P *p) {
    int64_t v = parse_band(p);
    for (;;) {
        skip_ws(p);
        if (*p->p != '^') return v;
        p->p++;
        int64_t r = parse_band(p);
        if (p->err) return 0;
        v ^= r;
    }
}

static int64_t parse_bor(P *p) {
    int64_t v = parse_bxor(p);
    for (;;) {
        skip_ws(p);
        if (*p->p != '|') return v;
        p->p++;
        int64_t r = parse_bxor(p);
        if (p->err) return 0;
        v |= r;
    }
}

int64_t expr_eval(ExprCtx *ctx, const char *s, const char **err) {
    P p = { ctx, s, NULL };
    ctx->undefined = 0;
    ctx->n_syms = 0;
    int64_t v = parse_bor(&p);
    skip_ws(&p);
    if (!p.err && *p.p) p.err = "trailing characters in expression";
    if (err) *err = p.err;
    if (ctx->undefined) ctx->any_undefined = 1;
    return p.err ? 0 : v;
}

/* ---------- relocatable expression evaluation ---------- */

/* is s a pure numeric literal ($hex, %bin, 0x.., dec, 'c')? */
static int is_pure_literal(const char *s) {
    if (!*s) return 0;
    if (!(*s == '$' || *s == '%' || *s == '\'' || isdigit((uint8_t)*s)))
        return 0;
    for (const char *q = s; *q; q++)
        if (!(isalnum((uint8_t)*q) || *q == '\''))
            return 0;
    return 1;
}

static void xskip(const char **p) {
    while (**p == ' ' || **p == '\t') (*p)++;
}

int64_t expr_eval_x(ExprCtx *ctx, const char *s, ExprVal *out, const char **err) {
    memset(out, 0, sizeof *out);
    const char *p = s;
    xskip(&p);

    /* fast path: IDENT ( [+-] LITERAL )?  */
    if (isalpha((uint8_t)*p) || *p == '_' || *p == '.') {
        const char *istart = p;
        while (isalnum((uint8_t)*p) || *p == '_' || *p == '.') p++;
        char name[128];
        int n = (int)(p - istart);
        int64_t add = 0;
        int fast = (n > 0 && n < 128);
        if (fast) {
            memcpy(name, istart, n);
            name[n] = 0;
            const char *q = p;
            xskip(&q);
            if (*q == '+' || *q == '-') {
                int s2 = (*q == '-') ? -1 : 1;
                q++;
                xskip(&q);
                if (is_pure_literal(q)) {
                    const char *e2 = NULL;
                    int64_t v = expr_eval(ctx, q, &e2);
                    if (!e2) { add = s2 * v; q += strlen(q); xskip(&q); }
                    else fast = 0;
                } else fast = 0;
            }
            if (fast && *q == 0) {
                Symbol *sym = symtab_lookup(ctx->cur, name);
                if ((!sym || !sym->defined) && ctx->prev)
                    sym = symtab_lookup(ctx->prev, name);
                if (!sym) sym = symtab_intern(ctx->cur, name); /* import */
                out->has_sym = 1;
                out->sym = sym;
                out->external = !sym->defined;
                out->addend = add;
                out->value = (sym->defined ? sym->value : 0) + add;
                if (err) *err = NULL;
                return out->value;
            }
        }
    }

    /* general path */
    const char *e = NULL;
    int64_t v = expr_eval(ctx, s, &e);
    out->value = v;
    if (ctx->n_syms > 0) {
        out->has_sym = 1;
        out->complex = 1;
        out->external = ctx->undefined != 0;
    }
    if (err) *err = e;
    return e ? 0 : v;
}
