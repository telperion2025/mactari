/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* symtab.c — case-sensitive symbol table, open addressing, FNV-1a */
#include "asm68k.h"
#include <stdlib.h>
#include <string.h>

static uint32_t hash_name(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

void symtab_init(SymTab *st) {
    memset(st, 0, sizeof *st);
}

void symtab_free(SymTab *st) {
    for (uint32_t i = 0; i < st->cap; i++)
        free(st->slots[i].name);
    free(st->slots);
    memset(st, 0, sizeof *st);
}

static void symtab_grow(SymTab *st) {
    uint32_t oldcap = st->cap;
    Symbol *old = st->slots;
    st->cap = oldcap ? oldcap * 2 : 64;
    st->slots = calloc(st->cap, sizeof(Symbol));
    st->count = 0;
    for (uint32_t i = 0; i < oldcap; i++) {
        if (old[i].name) {
            Symbol *s = symtab_intern(st, old[i].name);
            s->value = old[i].value;
            s->defined = old[i].defined;
            s->section = old[i].section;
            s->flags = old[i].flags;
            free(old[i].name);
        }
    }
    free(old);
}

Symbol *symtab_lookup(SymTab *st, const char *name) {
    if (!st->cap) return NULL;
    uint32_t h = hash_name(name) & (st->cap - 1);
    for (uint32_t i = 0; i < st->cap; i++) {
        Symbol *s = &st->slots[(h + i) & (st->cap - 1)];
        if (!s->name) return NULL;
        if (!strcmp(s->name, name)) return s;
    }
    return NULL;
}

Symbol *symtab_intern(SymTab *st, const char *name) {
    if (!st->cap || (st->count + 1) * 4 >= st->cap * 3)
        symtab_grow(st);
    uint32_t h = hash_name(name) & (st->cap - 1);
    for (uint32_t i = 0; i < st->cap; i++) {
        Symbol *s = &st->slots[(h + i) & (st->cap - 1)];
        if (!s->name) {
            s->name = malloc(strlen(name) + 1);
            strcpy(s->name, name);
            s->value = 0;
            s->defined = 0;
            s->section = O68_SEC_IMPORT;
            s->flags = 0;
            st->count++;
            return s;
        }
        if (!strcmp(s->name, name)) return s;
    }
    return NULL; /* unreachable */
}

int symtab_define(SymTab *st, const char *name, int64_t v) {
    Symbol *s = symtab_intern(st, name);
    if (s->defined) return -1;
    s->value = v;
    s->defined = 1;
    return 0;
}

int symtab_copy(SymTab *dst, const SymTab *src) {
    symtab_free(dst);
    symtab_init(dst);
    for (uint32_t i = 0; i < src->cap; i++) {
        if (src->slots[i].name) {
            Symbol *s = symtab_intern(dst, src->slots[i].name);
            s->value = src->slots[i].value;
            s->defined = src->slots[i].defined;
            s->section = src->slots[i].section;
            s->flags = src->slots[i].flags;
        }
    }
    return 0;
}

int symtab_equal(const SymTab *a, const SymTab *b) {
    if (a->count != b->count) return 0;
    for (uint32_t i = 0; i < a->cap; i++) {
        Symbol *s = &a->slots[i];
        if (!s->name) continue;
        Symbol *o = symtab_lookup((SymTab *)b, s->name);
        if (!o) return 0;
        if (o->defined != s->defined) return 0;
        if (s->defined && o->value != s->value) return 0;
        if (o->section != s->section || o->flags != s->flags) return 0;
    }
    return 1;
}
