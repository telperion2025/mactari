# Object format & linker design (implemented in milestone 3)

Milestone 1 emitted flat binaries: absolute addresses, `org`-positioned,
no relocation.  Milestone 3 adds a relocatable object format (`.o68`) and
the linker (`tools/ld68k`) so multiple assembled modules can be combined.
The format is defined in [../include/o68.h](../include/o68.h); all
integers are big-endian.

## Source-level changes

```asm
        section text              ; switch section (text/data/bss)
        xdef    _start            ; export symbol
        xref    _printf           ; import symbol

        section data
msg:    dc.b    "hello",0

        section bss
buf:    ds.b    256
```

- `section <name>` switches the emission section (takes effect on the
  next line); each section has its own PC starting at 0.
- `xdef name` marks a defined symbol global; `xref name` declares an
  import (used but not defined in this module).
- References to symbols become relocations instead of assemble-time
  errors.  PC-relative references to symbols in the *same* section are
  resolved at assembly time (they stay constant when the section moves);
  everything else (absolute, cross-section PC-relative, externals) gets a
  relocation.

## Object file layout (`.o68`) — see include/o68.h

```
Header (16 bytes):
  0  char[4]   magic "O68\0"
  4  u16       version (1)
  6  u16       nsections (always 3)
  8  u32       symbol count
  12 u32       relocation count

Section table (3 * 16 bytes, order text/data/bss):
  0  u32       name offset into string table
  4  u32       file offset of section data (0 for bss)
  8  u32       size in bytes (bss: reserved size)
  12 u32       alignment (2)

Section data: text, then data (bss has none).

Symbol table (per symbol, 12 bytes):
  0  u32       name offset (string table)
  4  u32       value (section-relative; 0 for imports)
  8  u8        section: 0=text 1=data 2=bss 0xFF=import 0xFE=absolute
  9  u8        flags: bit0 = global (xdef)
  10 u16       reserved

Relocation table (per entry, 12 bytes):
  0  u32       offset of the field within its section
  4  u8        section index (0/1/2)
  5  u8        type: 1=ABS32 2=ABS16 3=PCREL16 4=PCREL8
  6  u16       symbol index
  8  u32       addend

String table: NUL-terminated names.
```

## Linker (ld68k)

```
ld68k -o out.bin [-T text=ADDR] [-D data=ADDR] [-B bss=ADDR] file.o68 ...
ld68k -o out.prg --prg file.o68 ...        # TOS executable
```

1. Read all objects; merge sections by name (text run, then data run,
   then bss run; bases from -T/-D/-B or sequential even-aligned).
2. Only `xdef` symbols are visible across modules; module-local symbols
   resolve within their own module; imports resolve against the global
   pool (error if missing).
3. Apply relocations: field = symbol final address + addend, or
   (for PC-relative) that minus the field address, with range checks.
4. Emit a flat binary spanning [lowest base, end of data), or a PRG:
   28-byte header (`$601A`, text/data/bss/symtab sizes, flags bit0 =
   relocation table present) + text + data + a relocation chain of
   ABS32 fields (each field holds the next offset relative to the text
   start, 0 terminates).

## Notes / limitations

- Relocatable expressions are limited to `symbol`, `symbol+const`,
  `symbol-const` (the common cases); more complex expressions with
  symbols are an error in object mode.  Same-section symbol differences
  (`label2-label1`) are constant and work anywhere.
- In object mode, symbol-based absolute operands always use abs.l
  (32-bit); constants still auto-select abs.w/abs.l.
- PRG output follows the common GEMDOS spec but is only verified
  structurally here (no real TOS available in this project).

## Why not ELF/a.out?

The 68000 ecosystem used several formats (GST a.out, TOS PRG, ELF via
m68k-elf gcc).  A custom minimal format keeps the linker small, matches
the from-scratch spirit of the emulator project, and PRG output covers
real-hardware compatibility.  An ELF writer can be added later without
changing the assembler's internal representation.
