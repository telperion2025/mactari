/* Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. */
/* o68.h — shared definition of the asm68k/ld68k object file format (.o68)
 *
 * All integers big-endian.  Layout:
 *
 *   header (16 bytes):
 *     0  u8[4]  magic "O68\0"
 *     4  u16    version (1)
 *     6  u16    nsections (always 3: text, data, bss)
 *     8  u32    nsyms
 *     12 u32    nrelocs
 *
 *   section table (nsections * 16 bytes, order text/data/bss):
 *     0  u32    name offset into string table
 *     4  u32    file offset of section data (0 for bss)
 *     8  u32    size in bytes (bss: reserved size)
 *     12 u32    alignment (2)
 *
 *   section data (text, then data; bss has none)
 *
 *   symbol table (nsyms * 12 bytes):
 *     0  u32    name offset into string table
 *     4  u32    value (section-relative; 0 for imports)
 *     8  u8     section: 0=text 1=data 2=bss 0xFF=import 0xFE=absolute
 *     9  u8     flags: bit0 = global (xdef)
 *     10 u16    reserved (0)
 *
 *   relocation table (nrelocs * 12 bytes):
 *     0  u32    offset of the field within its section
 *     4  u8     section index (0/1/2)
 *     5  u8     type (R_* below)
 *     6  u16    symbol index
 *     8  u32    addend
 *
 *   string table: NUL-terminated names
 */
#ifndef O68_H
#define O68_H

#include <stdint.h>

#define O68_MAGIC0 'O'
#define O68_MAGIC1 '6'
#define O68_MAGIC2 '8'
#define O68_MAGIC3 '\0'
#define O68_VERSION 1

#define O68_SEC_TEXT 0
#define O68_SEC_DATA 1
#define O68_SEC_BSS  2
#define O68_SEC_IMPORT 0xFF
#define O68_SEC_ABSOLUTE 0xFE

#define O68_SYM_GLOBAL 0x01

/* relocation types */
#define R_ABS32   1   /* 32-bit absolute address */
#define R_ABS16   2   /* 16-bit absolute address */
#define R_PCREL16 3   /* 16-bit PC-relative displacement (base = field addr) */
#define R_PCREL8  4   /* 8-bit PC-relative displacement (base = field addr) */

#define O68_HEADER_SIZE   16
#define O68_SECENTRY_SIZE 16
#define O68_SYMENTRY_SIZE 12
#define O68_RELENTRY_SIZE 12

#endif
