# asm68k — MC68000 cross-assembler + ld68k linker

A from-scratch two-pass assembler for the Motorola 68000, written in C11,
plus the `ld68k` linker for multi-module programs.  Built to produce
binaries for the [Atari_ST emulator](../../README.md).  Motorola-style
syntax, flat-binary output (default) or relocatable `.o68` objects
(`-c`) linked by [../ld68k](../ld68k) into flat binaries or TOS `.PRG`s.

## Build & test

```sh
make            # builds build/asm68k
make test       # unit tests: expressions, golden encodings, directives, object mode
make integration# assemble examples/*.s and run them on the emulator
                # (video demo + VBL-interrupt demo, exact assertions)
cd ../ld68k && make integration   # two-module demo: assemble, link, run on emulator
```

`make integration` links against the emulator's object files (building
them first if needed) and verifies the assembled program's effect on the
machine: reset vectors, screen fill, video registers, and the exact
rendered pixels.

## Usage

```sh
./build/asm68k -o out.bin -l out.lst program.s      # flat binary
./build/asm68k -c -o out.o68 module.s                # relocatable object
./build/asm68k -I include -o demo.bin demo.s
../ld68k/ld68k -o prog.bin a.o68 b.o68               # link flat binary
../ld68k/ld68k --prg -o prog.prg a.o68 b.o68         # link TOS executable
```

| Option | Meaning |
|---|---|
| `-c` | object mode: emit a relocatable `.o68` for ld68k (sections, `xdef`/`xref`, relocations) |
| `-o FILE` | output file (default: input name with `.bin`, or `.o68` with `-c`) |
| `-l FILE` | listing file (address, bytes, source per line) |
| `-I DIR`  | include search directory |

Flat binaries cover `[base, base+size)` where `base` is the lowest `org`
(usually `$0`); load it at that address.  For the emulator:

```sh
../../build/st-emu --bin out.bin --load 0 --frames 3 --ppm frame.ppm
```

Object mode uses `section text/data/bss`, `xdef`/`xref`; link with
`../ld68k` (see [docs/object-format.md](docs/object-format.md) and the
two-module example in `../ld68k/examples/`).

## Source syntax

```asm
; comment                          (also: ';' inside strings is kept)
        org     $1000              ; set assembly PC
start:  move.l  #$12345678,d0      ; labels: 'name:' or a lone 'name'
loop:   addq.l  #1,d0              ; mnemonics/registers are case-insensitive
        dbra    d1,loop            ; labels are case-sensitive
        bra.s   loop               ; .s = byte displacement, default .w
count   equ     25                 ; equates: 'name equ expr' or 'name = expr'
        dc.l    start              ; data: dc.b/dc.w/dc.l (bare dc = dc.w)
        dc.b    "Hi",0             ; dc.b accepts string literals
        ds.w    10                 ; reserve space (zero-filled on emit)
        even                       ; align PC to even
        include "defs.s"           ; textual include (expanded pre-pass)
        end                        ; stop assembling here

        ; object mode only (-c):
        section text               ; text / data / bss
        xdef    _start             ; export symbol
        xref    _helper            ; import symbol
```

Expressions (precedence low→high): `|  ^  &  << >>  + -  * / %  unary (- + ~)`.
Literals: `$hex`, `%binary`, `0xhex`, decimal, `'c'`, and `*` (current PC).
`%` at the start of a sub-expression is a binary literal; infix it is modulo.

### Addressing modes

| Syntax | Mode |
|---|---|
| `d0`–`d7`, `a0`–`a7`, `sp` | register direct |
| `(a0)`, `(a0)+`, `-(a0)` | indirect / postincrement / predecrement |
| `disp(a0)` | d16(An) — displacement is a literal |
| `disp(a0,d1.w)`, `disp(a0,a2.l)` | brief-format indexed |
| `addr` | absolute — auto `.w` if it fits sign-extended 16 bits, else `.l` |
| `addr(pc)`, `addr(pc,d0.w)` | PC-relative (expression is the target) |
| `#expr` | immediate |
| `sr`, `ccr` | status register operands for `move` |

Forward-referenced absolute operands are handled by iterating sizing
passes until symbol values stabilise (abs.l shrinks to abs.w as addresses
resolve), so forward references just work without phase errors.

### Instructions (milestone 1)

- **move** `.b/.w/.l` (incl. movea, and `move` to/from `sr`/`ccr` with
  standard 68000 encodings), **moveq**, **lea**, **jmp**, **jsr**
- **addq/subq**, **ori/andi/subi/addi/eori/cmpi**
- **add/sub/and/or/cmp/eor** (both directions where valid), **adda/suba/cmpa**
- **negx/clr/neg/not/tst**, **swap**, **ext.w/.l**
- **bra/bsr/b<cc>** (`.s`/`.w`), **db<cc>** (incl. `dbra`), **s<cc>**
- **nop/reset/stop/rte/rts/rtr/trapv/trap/illegal**

Not yet implemented (milestone 2): shifts/rotates, movem, link/unlk,
bit ops, abcd/sbcd/nbcd, addx/subx/cmpm, chk, div/mulu, move usp,
`align`/`cnop`/`dcb` directives.

## Emulator bugs found and fixed

Writing this assembler against the Atari_ST emulator surfaced five bugs in
the emulator (the golden encodings in `tests/test_encode.c` are standard
MC68000 and hand-verified, so the assembler was right).  All five are now
fixed in the emulator, each with a regression test:

1. **STOP + interrupt froze the CPU** — `m68k_step` (src/m68k_core.c) took
   the interrupt but never cleared `c->stopped`.  Fixed: entry clears
   `stopped`.  Regression test: `examples/vbl_count.s` +
   `tests/test_emulator_vbl.c` (STOP loop counts one VBL per frame).
2. **Low-res shifter used 1bpp math on 4bpp data** —
   `shifter_render_line` (src/shifter.c) used `word = x/16`,
   `shift = 15-(x%16)`; fixed to `word = x/4`, `shift = 12-4*(x%4)`.
   Regression test: `examples/vbl_demo.s` + `tests/test_emulator.c`
   (exact pixel colours) and the `--ppm` CLI output.
3. **Non-standard SR/CCR move opcodes** — `op_misc` (src/m68k_ops.c)
   decoded `$44C0` as full SR write and `$42C0` as CCR write.  Now
   standard: `$40C0` from SR, `$44C0` to CCR, `$46C0` to SR, `$42C0`
   illegal (as on a real 68000).  asm68k emits the standard encodings;
   the emulator's own `tests/test_integration.c` was updated from `$44FC`
   to `$46FC` accordingly.
4. **ADDA/SUBA/CMPA word form misdecoded** — the `(op & $01C0) == $01C0`
   test only matched the long form.  Fixed to `(op & $00C0) == $00C0`
   with size from bit 8; also removed a misplaced CHK block in the
   0xB decoder that stole CMPA/EOR long forms.
5. **Interrupt frame pushed a 16-bit PC but RTE pops 32-bit** — both
   exception paths in src/m68k_core.c now push a 32-bit PC, so the frame
   matches RTE exactly and the stack stays balanced (verified:
   SSP == $8000 after 3 VBL interrupts in `test_emulator_vbl.c`).

## Layout

```
src/asm68k.c   line parser, directives, fixpoint pass driver, .o68 writer
src/encode.c   EA parsing + instruction encoders + relocation emission
src/expr.c     expression evaluator (incl. relocatable expr_eval_x)
src/symtab.c   symbol table
src/image.c    flat binary image / per-section images
src/main.c     CLI (-c for object mode)
include/o68.h  shared .o68 object format (also used by ../ld68k)
tests/         unit tests + emulator integration tests
examples/      vbl_demo.s, vbl_count.s (run on the Atari_ST emulator)
docs/          roadmap + object-format/linker spec
../ld68k/      the linker: object reader, placement, reloc apply,
               flat-binary + TOS .PRG output, linked-demo integration test
```
