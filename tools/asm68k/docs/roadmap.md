# asm68k roadmap

## Milestone 1 — done

- [x] Expression evaluator (operators, literals, symbols, `*`)
- [x] Symbol table, labels (`name:`, lone `name`, `.local`), `equ`/`=`
- [x] Directives: `org`, `dc.b/w/l` (strings in `dc.b`), `ds.b/w/l`,
      `even`, `include`, `end`
- [x] Fixpoint sizing passes: forward references resolve, absolute
      operands shrink abs.l → abs.w without phase errors
- [x] EA modes: registers, (An), (An)+, -(An), d16(An), brief indexed,
      absolute auto .w/.l, PC-relative, immediate
- [x] Instructions: move/movea/moveq/lea/jmp/jsr, addq/subq, immediate
      group, add/sub/and/or/cmp/eor + a-forms, negx/clr/neg/not/tst,
      swap/ext, branches (b/bsr/db/s cc), stop/trap, system ops
- [x] Flat binary output with org gap filling, listing file, CLI
- [x] Unit tests: expressions, ~70 golden encodings, directives/errors
- [x] Emulator integration tests: `vbl_demo.s` (video, exact pixels) and
      `vbl_count.s` (VBL interrupts: counter == frames, balanced stack,
      STOP exits on interrupt) run on the Atari_ST emulator
- [x] Found and fixed 5 emulator bugs (STOP/interrupt freeze, 4bpp
      shifter extraction, SR/CCR opcodes, ADDA/SUBA/CMPA word forms,
      32-bit exception frames) — see README.md

## Milestone 2 — complete the instruction set

- [ ] Shifts/rotates (register + memory forms): asl/asr/lsl/lsr/roxl/roxr/rol/ror
- [ ] movem (register list parsing, predecrement mask reversal)
- [ ] link/unlk, move usp, andi/ori/eori to ccr/sr
- [ ] Bit ops: btst/bchg/bclr/bset (static + register)
- [ ] abcd/sbcd/nbcd, addx/subx/cmpm, chk, divu/divs, mulu/muls
- [ ] move from ccr (68010+), bgnd/cpusha? (no — keep 68000 target)
- [ ] `cnop`, `align`, `dcb` directives
- [ ] Branch relaxation option (`-O` optimize: auto .s when it fits,
      using the existing fixpoint machinery)
- [ ] More examples: hello-world via IKBD/printf-style routine, a
      bouncing-ball demo, sound demo via YM2149 registers

## Milestone 3 — object files + linker (ld68k) — done

- [x] `section text/data/bss`, `xdef`/`xref` in the assembler
- [x] Relocations: ABS32, ABS16, PCREL16, PCREL8 (same-section
      PC-relative resolved at assembly time)
- [x] `.o68` object writer (`asm68k -c`), format in include/o68.h and
      docs/object-format.md
- [x] `tools/ld68k`: merges objects, places sections (`-T/-D/-B`),
      resolves globals, applies relocations, emits flat binary or TOS
      `.PRG` (`--prg`)
- [x] End-to-end test: two modules assembled with `asm68k -c`, linked
      with `ld68k`, run on the Atari_ST emulator — cross-module `jsr`,
      data relocation, PRG header all verified (`tools/ld68k`,
      `make integration` there)
- [ ] Library/archive support (`ar`-style object lists)

## Milestone 4 — toolchain polish

- [ ] C compiler? (far future — likely delegate to gcc/m68k-elf and
      only write the assembler/linker compatibility layer)
- [ ] Debugger integration: symbol file output (`.sym`) consumed by an
      emulator debugger frontend
- [ ] Macro support (`macro`/`endm`, parameters)
- [ ] Conditional assembly (`if`/`else`/`endif`)
