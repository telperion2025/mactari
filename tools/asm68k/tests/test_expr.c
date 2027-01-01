/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* test_expr.c — expression evaluator unit tests */
#include "asm68k.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static SymTab cur;
static ExprCtx ctx;

static int64_t eval(const char *s) {
    const char *err = NULL;
    int64_t v = expr_eval(&ctx, s, &err);
    if (err) {
        printf("FAIL expr '%s': unexpected error: %s\n", s, err);
        failures++;
    }
    return v;
}

static void expect_err(const char *s) {
    const char *err = NULL;
    expr_eval(&ctx, s, &err);
    if (!err) {
        printf("FAIL expr '%s': expected an error, got none\n", s);
        failures++;
    }
}

int main(void) {
    symtab_init(&cur);
    memset(&ctx, 0, sizeof ctx);
    ctx.cur = &cur;
    ctx.prev = NULL;
    ctx.pc = 0x1000;

    symtab_define(&cur, "foo", 0x1234);
    symtab_define(&cur, "bar", 5);

    CHECK(eval("1+2*3") == 7);
    CHECK(eval("(1+2)*3") == 9);
    CHECK(eval("2*3+4*5") == 26);
    CHECK(eval("$FF") == 255);
    CHECK(eval("$ff") == 255);
    CHECK(eval("%1010") == 10);
    CHECK(eval("0x10") == 16);
    CHECK(eval("42") == 42);
    CHECK(eval("'A'") == 65);
    CHECK(eval("*") == 0x1000);
    CHECK(eval("*+2") == 0x1002);
    CHECK(eval("foo") == 0x1234);
    CHECK(eval("foo+1") == 0x1235);
    CHECK(eval("foo+bar") == 0x1239);
    CHECK(eval("foo&0xFF") == 0x34);
    CHECK(eval("foo|bar") == 0x1235);
    CHECK(eval("foo^bar") == 0x1231);
    CHECK(eval("1<<4") == 16);
    CHECK(eval("256>>4") == 16);
    CHECK(eval("1+2<<3") == 24);       /* << binds looser than + */
    CHECK(eval("1|2&4") == 1);         /* & binds tighter than | */
    CHECK(eval("-5+3") == -2);
    CHECK(eval("~0") == -1);
    CHECK(eval("10/3") == 3);
    CHECK(eval("10%3") == 1);          /* infix % = modulo */
    CHECK(eval("10+%11") == 13);       /* % at primary position = binary */
    CHECK(eval("foo*2") == 0x2468);
    CHECK(eval("-(3+4)") == -7);
    CHECK(eval("((1+2)*(3+4))") == 21);

    /* undefined symbol */
    ctx.undefined = 0;
    int64_t v = eval("nosuch+1");
    CHECK(v == 1);
    CHECK(ctx.undefined == 1);

    /* syntax errors */
    expect_err("1+");
    expect_err("(1+2");
    expect_err("$");
    expect_err("1/0");
    expect_err("foo bar");
    expect_err("");

    symtab_free(&cur);
    if (failures == 0) printf("test_expr: ALL PASS\n");
    return failures ? 1 : 0;
}
