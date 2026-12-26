# Devlog — thought process and decision record

Chronological record of how this emulator was built, what was tried, what
broke, and why. Written alongside the code; the design rationale lives in
[atari-st-emulator-design-spec.md](atari-st-emulator-design-spec.md).

## 1. Spec first

Started from a written design spec (docs/atari-st-emulator-design-spec.md)
covering scope (stock 520ST/1040ST only), memory map, per-chip behavior,
interrupt map, test strategy, and milestones M1–M7. Key decision: **C11 with a
headless host**, because the sandbox has clang/make and no GUI toolkit, and a
headless core is testable and verifiable — the GUI is a later milestone (M7).

While writing the spec I left the MFP 68901 vector table hedged; before
committing to it I verified the canonical mapping externally (HBL = level 2
autovector `$68`, VBL = level 4 `$70`, MFP = level 6 with base `$40`, Timer C
200 Hz = `$114`, FDC/HDC = `$11C`, IKBD ACIA = `$118`, Blitter done = `$10C`).
That table is now pinned in spec §8.2.

## 2. CPU core

- Full base-68000 decoder in `src/m68k_ops.c` with EA decode in
  `src/m68k_core.c`. Exceptions: bus/address/illegal/div0/CHK/TRAP/privilege/
  trace, plus line-A (`$A`) and line-F (`$F`) vectors, which copy-protection
  code probes for.
- **Bug found by tests, not by reading:** my hand-assembled test encodings
  were wrong several times (SUBQ `0x5361`→`0x5341`, MOVE.L D1,abs `0x23F9`→
  `0x23C1`, MOVE.L D0,(A0)+ `0x2180`→`0x20C0`). The emulator was right; the
  tests were wrong. Lesson recorded: hand-assembling 68000 is error-prone —
  the repo now ships a real cross-assembler, `tools/asm68k` (plus `tools/ld68k`
  for `.o68` objects → flat binary or TOS `.PRG`), with examples
  (`tools/asm68k/examples/vbl_demo.s`) that run on the emulator and are
  pixel-verified by `tools/asm68k/tests/test_emulator.c`.
- Real emulator bug found: `0x4AFC` (ILLEGAL) was decoded as TAS because the
  TST/TAS mask matched first. Fixed by checking ILLEGAL explicitly first.
- Real emulator bug: static bit ops / immediate sub-encoding in the `0x0xxx`
  group was initially wrong (ORI/ANDI/SUBI/ADDI/CMPI/EORI vs BTST/BCHG/BCLR/
  BSET distinguished by bit 8).

## 3. Bus and boot

- **Reset-vector ROM overlay:** on real hardware the 68000 fetches SSP/PC from
  address 0, which is ROM-overlaid until the first write to low RAM. First
  EmuTOS boot attempt read SSP=0/PC=0 from empty RAM and faulted. Implemented
  `low_rom_overlay` in bus.c.
- **256K vs 192K ROM placement:** 192KB TOS 1.x maps at `0xFC0000`; 256KB
  TOS 2.x / EmuTOS-256k maps at `0xE00000`. The ROM image itself carries the
  vectors at its start either way. main.c picks the base from image size.

## 4. Timing architecture

- First implementation ticked all six peripherals **once per CPU cycle** —
  correct but ~6 function calls per cycle.
- **Refactor:** bulk advance per instruction (`shifter_advance`,
  `mfp_advance`, `psg_advance`, `fdc_advance`, …). Video jumps line-to-line
  (512 cycles), MFP advances on its fractional 2.4576 MHz clock, PSG batches
  at CPU/4, idle FDC/blitter early-out.
- **IPL aggregation centralized** in `machine_update_ipl()`; the VBL line is
  cleared when the CPU acknowledges level 4 (hook in `m68k_step`). Without
  that hook the VBL level would re-trigger forever after RTE.

## 5. Apple Silicon optimization (M4 host)

- Makefile auto-detects arm64: `-O3 -flto -mcpu=apple-m1 -mtune=apple-m4`.
- CPU dispatcher converted to **computed goto** (labels-as-values); group
  decoders made `static` so LTO inlines them.
- **NEON renderer:** low-res scanlines expand 4 words → 16 pixels via 4
  `vtbl4` lookups into a 64-byte RGBA palette table (clang lacks `vtbl4q_u8`,
  so the q-vector path is split into two `vtbl4_u8` halves; `vst4q_u8` is a
  macro so the compound literal needed a named variable).
- **Bug caught while doing this:** I initially "fixed" low-res rendering to
  16 pixels/word — wrong, a word is 16 *bits* = 4 pixels. The scalar path
  was correct; reverted and kept 4 px/word in both paths. Pixel-exact test
  (palette[10]=yellow on `0xAA55`) now guards this.
- Benchmark (`--bench`, DBRA loop): **~360 emulated MHz ≈ 45× realtime** on M4
  vs ~223 MHz plain `-O2`.

## 6. Testing approach

- Unit tests with hand-assembled programs in RAM + explicit vectors
  (`tests/test_m68k.c`), MFP 200 Hz timer, shifter frame timing, FDC sector
  read from a synthetic `.ST` image, PSG smoke.
- Integration test (`tests/test_integration.c`): a small 68000 program fills
  video RAM, sets palette + video base, counts VBLs in a `$70` handler. Verifies
  3 frames → exactly 3 VBLs and exact framebuffer pixel color.
- Gotcha recorded: at the end of a frame the border region overwrites fb rows
  0–1, so the pixel assertion reads row 2.

## 7. EmuTOS boot test (in progress)

- EmuTOS 1.3 (GPL, `etos256uk.img`) boots: reset vector read from the
  `0xE00000` overlay works, hardware init runs, video base gets set to
  `0x10000`, and it runs 600 frames without exception storms.
- **Open issue:** it then spins in a loop at `0xE001A2–0xE001B0` with SR
  IPL=7 while a VBL is pending (`ipl=4` masked). The loop
  (`MOVE.W D0,D2; MOVE.W D0,(A0); ADDI.W #$FA54,D0; CMPA.L #$200,A0; BNE`)
  looks like a boot wait that expects an interrupt (likely the 200 Hz Timer C
  or VBL) to advance a counter — but with IPL 7 those are masked. Next step:
  check whether EmuTOS expects the MFP Timer C interrupt at level 6 during
  this phase, and whether our MFP enable/mask semantics (`IERA/IERB/IMRA/
  IMRB` + in-service/EOI) match what TOS programs write. The MFP register
  file was initially 24 bytes and overflowed (`-Warray-bounds` caught it) —
  fixed to 64.
- Also observed: `make clean` deletes `build/emutos.img`; keep the ROM
  outside `build/` or re-copy from the EmuTOS zip.

## 8. Process notes

- An app restart mid-session once rendered tool *outputs* as `[object Object]`;
  the files on disk were intact (verified with `od`). Don't trust a suspicious
  `head` after a restart — check bytes before rewriting anything.
- Stale `.o` files after header changes caused phantom struct corruption
  (`frame = 0xFF000000`); `make clean && make` resolved it. Lesson: when a
  struct header changes, always clean-build.

## 9. EmuTOS boot hang — fixed (4 CPU bugs)

EmuTOS 1.3 spun at `0xE001A2` forever. Root causes, all in the 68000 core
(fixed in both C and Pascal):

1. **CMP/ADD ignored `set_x` when setting flags**: `m68k_set_nzxc_add/sub`
   recomputed the result with the X flag unconditionally, so CMPA.L with X=1
   never set Z and the boot memory-clear loop never terminated.
   Fix: thread `use_x` through the flag setters.
2. **SSP/A7 aliasing clobbered direct SSP updates**: `sync_a7_out()` restored
   `ssp` from the stale `a[7]` after JSR/RTS/RTE/push, so JSR's pushed return
   address was effectively lost (RTS then popped garbage). Fix: all direct stack
   accesses go through `a[7]` in supervisor mode.
3. **MOVEM mask bit order**: emulator/assembler used bit j = register j for
   non-predecrement forms; real 68000 uses bit 15-r. Fixed in emulator (C+Pascal)
   and asm68k encoder (C+Pascal); encoder test mask updated to $C0C0-style.
4. **CHK decoded with the wrong opcode mask** (`$F180/$4180`, catching LEA
   forms) and trapped on the wrong condition (`dv < sv` instead of
   `dv < 0 || dv > sv`). Also: ORI/ANDI/EORI to CCR/SR were not special-cased
   (decoded as immediate-to-abs.l), so `andi.w #$f8ff,sr` never lowered IPL.

Result: `test_emulator_vbl` and `test_link` now PASS (were failing upstream),
EmuTOS boots through init into its delay loops (pc past `0xE0B2DE`), all unit
tests pass, C/Pascal toolchain output still byte-identical.
`test_emulator_selftest` still reports errors (pre-existing, unchanged).

## 10. test_emulator_selftest passes (37/37, 0 errors)

Fixed remaining 68000 core + asm68k bugs found by the self-test, all
mirrored in the Pascal port:

- CLR never wrote its result (ea_unary skipped the write for kind=CLR).
- CMPM decode condition was self-contradictory (mode==1 && mode==3);
  CMPM mode field is 001.
- EXG decode mask matched the MULU region instead of EXG (bit8=1).
- Static/dynamic bit ops on memory must use bit number mod 8 (byte operand).
- asm68k: CMPM opcode missing bit 8; EXG register fields swapped; static
  bit ops emitted the EA extension before the bit-number word (HW order is
  bit word first).
- selftest.s test bugs: error counter overlapped the checks counter
  ($3002 -> $3004); several checks clobbered the register under test or
  assumed wrong 68000 semantics (Scc sets a byte, MOVEQ sign-extends,
  word ops preserve the upper word, TAS sets only bit 7).

All 37 self-test checks pass; test_emulator_vbl/test_link also pass;
EmuTOS boots further (pc past 0xE091A8 at 3000 frames).

## 11. EmuTOS black-screen investigation — ANDI/ORI/EORI-to-SR fix

Instrumented the bus to log every write/read by range and traced SR writes
while EmuTOS 1.3 runs. Findings:

- After boot EmuTOS sits in a hardware-free polling loop (trap dispatch at
  `0xE132E8`/`0xE0917E`, hook pointer `$04A8` = 0): zero I/O-page accesses,
  SR pinned at `0x2700` (IPL 7), so the VBL (level 4) is pending but never
  taken. Palette, video-base/res and screen RAM are never written -> the
  PPM framebuffer stays all black (verified at 200k frames).
- Root emulator bug found and fixed (C + Pascal): ORI/ANDI/EORI immediate
  to SR (`$007C/$027C/$0A7C`, word size, size bits 01) was discriminated
  with `(op & $C0) == $C0` (long), so it fell into the CCR byte path and
  `ANDI.W #$F8FF,SR` never lowered IPL. Correct 68000 encoding: size bits
  00 = CCR (`$3C`), 01 = SR (`$7C`). Regression test added to
  `tests/test_m68k.c` (Test 8).
- The fix is necessary but not sufficient for the black screen: EmuTOS
  never executes an IPL-lowering instruction in its stuck loop (only
  `MOVE.W #$2700,SR` at `0xE006BE`), so it still spins at IPL 7 polling
  `$04A8` and scanning ROM. Remaining black-screen cause is inside EmuTOS's
  own polling loop, not in interrupt delivery (STOP wake-up and autovector
  entry verified working in isolation).

## 12. MOVEM mem->reg mask order fix — EmuTOS no longer panics

After the SR-immediate fix, EmuTOS still black-screened. Tracing a wild
PC (0x48E73C3E, i.e. a ROM word popped as a return address) showed A6 was
clobbered by printf's epilogue: `movem.l (a7)+, d2-d7/a2-a6` (mask $7CFC)
restored the wrong registers.

Root cause: the 68000 MOVEM mask convention differs by direction.
reg->mem (incl. predecrement) uses bit 15 = D0 .. bit 0 = A7; mem->reg
uses the bit-reverse (bit 0 = D0 .. bit 15 = A7), and mem->reg reads D0
from the lowest address. The emulator used r = 15-b for both directions.
Fixed in src/m68k_ops.c and pascal/src/st_m68k.pas; the asm68k encoders
(tools/asm68k/src/encode.c, pascal/tools/asm68k/asm_encode.pas) now emit
the bit-reversed mask for mem->reg; test masks updated in
tests/test_m68k.c (Test 7) and pascal/tests/test_m68k.pas.

Result: EmuTOS 1.3 now boots through init into its idle STOP loop
(pc=$E139BC/$E139E6, SR=$2300, VBL autovector firing ~1/frame) with no
exceptions — previously it crashed into dopanic ("Panic"/"halted") and
spun printing escape codes. Remaining black screen: EmuTOS parks at a
"Press any key to continue" wait (loop at $E084BE polling $256C, which
only a real VBL/MFP handler bumps; vector 28 is still the reset stub
$E00BF4), and video is never initialized (no palette/res writes), so the
PPM stays all black. That residual is an emulation-completeness gap
(no host keyboard input / timer-driven boot progress in headless runs),
not a CPU core bug.
