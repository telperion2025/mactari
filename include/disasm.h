/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* disasm.h — 68000 disassembler for the debugger (safe: no bus side effects) */
#ifndef DISASM_H
#define DISASM_H
#include "machine.h"
#include <stddef.h>

/* Disassemble the instruction at pc into out (NUL-terminated).
 * Returns the instruction length in bytes, or 0 if unmapped. */
int disasm_one(Machine *m, uint32_t pc, char *out, size_t cap);

#endif
