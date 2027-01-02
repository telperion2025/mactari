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

## 11. EmuTOS 1.3 boots to a stable AES desktop (C + Pascal)

A batch of 68000-core and peripheral fixes (all mirrored in `pascal/`):

- **DIVU/DIVS decode + semantics** (`op_or_div_addx`): the old mask
  `(op & $00F8) = $00C0` only matched register-direct EAs, so
  `DIVS.W (xxx).l,D0` (`$81F9`) fell through to the OR path and *wrote* to
  the divisor address — corrupting the desktop's icon-cell divisors and
  looping a "Not enough memory" alert. New decode on opmode bits 8-6
  (`$01C0`): DIVU opmode 011, DIVS opmode 111, both with full EA support,
  divide-by-zero vector 5, overflow (V set, destination unchanged), C
  cleared, N from the quotient. DIVS uses the full 32-bit signed dividend
  (checked against Musashi).
- **MOVEA affects no flags** (`move_generic`): MOVE to An was clearing V/C
  and setting N/Z; real 68000 MOVEA touches no flags. Root-caused via a flow
  trace: `movea.l $16(a7),a2` cleared Z so the AES queue read/write selector
  `beq` fell into the write path with a zero index → `memcpy` with a
  negative length sprayed 64KB over BSS → bus-error panic.
- **Exception/stack semantics**: exception frames always pushed on the SSP
  (`enter_supervisor_stack`), stacked PC = `insn_pc` for vectors 4/8/10/11,
  bus error (vector 2) with the 14-byte extended frame raised from latched
  bus state, RTE returning to user mode restores a7 from the USP, and all
  user-mode stack ops (JSR/RTS/RTR/BSR/PEA/push) use the live `a[7]`.
  LINK/UNLK and MOVE to CCR are not privileged on the 68000.
- **MOVEM mask order corrected**: the register mask is reversed *only* for
  the predecrement mode; all other modes use bit 0 = D0 .. bit 15 = A7.
  (This supersedes the note in §9, which had the reversal backwards.)
- **MFP register map fixed**: registers live at odd addresses from
  `MFP_BASE = $FFFA00` (was `$FF8900` with even offsets); IPRA/IPRB bit
  position = source & 7 (was `7 - source`); GPIP data-direction semantics
  (writes affect output bits only); in-service/pending registers clear on
  written 0 bits (software EOI); word access at an even address returns
  $FF in the high byte / lands the low byte on the odd register.
- **FDC/DMA register model rewritten** to match the ST hardware:
  `0xFF8606` control/select word, `0xFF8604` data word (sector count when
  select bit4 set, else the FDC register chosen by A1/A0, or ACSI),
  `0xFF8609/0B/0D` DMA address bytes; PSG port A (reg 14) selects drive/
  side (`fdc_set_porta`); type-I commands maintain TRACK0 and never complete
  on an unconnected drive; force-interrupt (0xD0) is accepted while busy.
- **Blitter implemented properly** (`src/blitter.c` rewritten): register map
  per EmuTOS `include/blitter.h`, blit algorithm ported verbatim from
  EmuTOS `do_blit()` (vdi/vdi_raster.c) plus the HOP stage; y_count consumed
  so the CPU's `tas` polling cannot re-run a finished blit; done interrupt
  pulsed deferred on MFP GPIP3. Verified pixel-identical to the no-blitter
  configuration (blitter-absent bus probe) at f3000/f6000/f12000.

Result: EmuTOS 1.3 boots to a rendered, stable AES desktop — menu bar,
dither background (byte-exact vs the VDI DITHER table), palette, and drive
icons. All 5 C test suites pass.

## 12. Desktop icon labels dropped glyphs — the X flag in shifts

Symptom: icon labels rendered with missing characters ("DISK A" → "DI K A",
"TRASH" → "T A S") even though the VDI was asked to draw the correct strings
and the font data was correct.

Investigation: logging the VDI TEXT calls showed correct strings/counts;
rendering the font data offline was perfect; dumping the screen-write trace
around each TEXT call showed every glyph blit merging correctly *except*
those whose 6-pixel cell crosses a 16-pixel screen-word boundary (S in
"DISK A" at x30, R and H in "TRASH") — exactly the missing glyphs. Hooking
the logic-op merge stubs (`jmp (a5)`/`jmp (a4)` in EmuTOS `vdi_tblit.S`)
showed the spanning glyphs' plane-0 pass selecting the "clear bits" stub
(`~(src&mask)&dest`) instead of the "set bits" stub (`(src&mask)|dest`).

Root cause: **`op_shift` never set the X flag for ASL/LSL/ASR/LSR** (both
the memory-destination and register paths; only ROXL/ROXR set it). Real
68000 AS/LS shifts set X to the last bit shifted out. EmuTOS's text blit
selects its per-plane logic-op stub with the idiom
`lsr.w forecol(a6); addx.w d0,d0` (vdi_tblit.S `plane_loop`) — with X stale,
the stub-table index was wrong for some planes, so glyph pixels were cleared
instead of set. The intermittently "red" text seen before the fix was the
same bug (plane 0 accidentally getting fg=1 while planes 1-3 got fg=0);
the intended color is TEXTFG=$0F (black on the white label box).

Also fixed while here: DIVS.W now divides the full 32-bit signed register
(previously only the sign-extended low word) — verified render-neutral for
EmuTOS. Added four regression tests to `tests/test_m68k.c` (mirrored in
`pascal/tests/test_m68k.pas`): LSR.W-memory sets X + the lsr/addx chain,
register shift X semantics (AS/LS set, RO preserves), DIVU/DIVS with
absolute-long operands + 32-bit dividend + overflow + divide-by-zero
vector, and MOVEA preserving flags.

Verification: desktop stable at f3000/f6000/f12000 (0 pixels differ),
blitter vs no-blitter configs byte-identical, "DISK A"/"TRASH"/"PRINTER"
labels and the menu bar render completely.

Process lessons recorded: (1) probe binaries that link hand-maintained
instrumented objects (e.g. an `m68k_core` variant exporting the current pc)
must be **rebuilt after every core edit** — a stale object invalidated
several probe results this session and sent the investigation in circles;
(2) manual-step frame labels do not align across probes with different
start frames, so correlate hooks inside a single probe.

Pascal port: all of the above mirrored in `pascal/src` + `pascal/tests`.
Note: no `fpc` toolchain is available in the development sandbox, so the
Pascal side could not be compile-verified here; the C side is fully
verified (clean build, all suites pass, pixel-verified desktop).

## 13. CI fix: asm68k MOVEM mask convention (C + Pascal assemblers)

PR #5's first CI run failed `c-tests` and `pascal-tests` with the identical
signature: `test_emulator_selftest` checks=37 errors=4 (toolchain-parity
passed — both assemblers were wrong the same way). A probe hooking the
selftest's `check` subroutine showed all four failures were the MOVEM
round-trip (checks 7-10): `movem.l (sp)+,d0-d2/a0` loaded zeros.

Root cause: section 11 corrected the **CPU** MOVEM mask semantics to real
68000 behavior (verified against Musashi: predecrement interprets mask bit
*i* as register 15-*i*; all other modes use bit *i* = register *i*, i.e.
bit 0 = D0 .. bit 15 = A7), but the **assemblers** still emitted the
bit-reversed mask (bit 15 = D0) for *every* addressing mode. CPU and
assembler disagreed for every non-predecrement MOVEM.

Fix (mirrored in `tools/asm68k/src/encode.c` and
`pascal/tools/asm68k/asm_encode.pas`): `parse_reglist` now builds the mask
in normal order (bit 0 = D0 .. bit 15 = A7), and `enc_movem` bit-reverses
the 16 mask bits only when the EA mode is predecrement (mode 4) — matching
what real assemblers emit and what the corrected CPU expects. Updated the
`movem.w d0-d1,(a0)` expectation in both `test_encode` suites (mask
$C000 -> $0003) and added pinning cases for a non-palindrome mask in both
modes (`movem.l d0-d2/a0,(a0)` -> $0107; `...,-(sp)` -> $E080).

Verification: selftest re-assembles with pop mask $0107 / push mask $E080
and passes 37/37 (errors=0); all asm68k unit tests, both emulator
integration tests, the ld68k link test, and all five root C suites pass;
EmuTOS desktop still renders (ROM md5 unchanged, CPU untouched).

## 14. M6 — Compatibility: save states, debugger, demo suite, timing (C + Pascal)

Four pillars, each mirrored in `pascal/` and covered by CI:

**Save states** (`src/state.c`, `pascal/src/st_state.pas`): versioned
little-endian format (magic "STST", v1) covering RAM/ROM, CPU, shifter +
framebuffer, MFP (incl. fractional accumulator and per-timer prescale
counters), PSG, FDC, IKBD, blitter. Loads are transactional (parse into a
temp machine, validate, commit). `st-emu --save-state/--load-state`;
debugger `state save/load` commands. Determinism bug found and fixed:
`mfp_advance` kept mutable state in file-scope globals (`mfp_psc[4]`,
`mfp_acc`) instead of the `Mfp` struct, so a restored machine did not
resume identically. Verified by full-state lockstep (3M steps, no
divergence) and by CLI: resume-from-snapshot + 10 frames is byte-identical
to a direct 110-frame run.

**Debugger** (`src/debug.c`, `src/disasm.c`): cycle-stamped event ring
buffer, address/symbol breakpoints, exception break, scriptable stdin REPL
(`s/c/b/bc/r/m/d/v/l/sym/state/q`), `st-emu --debug`. The disassembler
mirrors the emulator's decoder mask-for-mask; round-trip validation
against asm68k listings (194 instructions) exposed a real decode bug:
**CHK.W was decoded with the 68020+ CHK.L mask** (`$4100` base instead of
`$4180`), so every real CHK.W executed as NEGX.L. Fixed in CPU +
disassembler + asm68k (chk.l now rejected on a 68000 target), with
regression tests. asm68k gained `-s/--sym FILE` (sorted "ADDR NAME"
lines, C/Pascal byte-identical; CI toolchain-parity compares them).

**Compat suite** (`tests/test_compat.c` + golden file
`tests/golden/compat.txt`): three hand-assembled demos — VBL bouncing ball
(`bounce.s`, per-frame framebuffer hashes f1..f10), PSG audio (`sound.s`,
FNV-1a of the emulated audio stream), IKBD keyboard echo (`keys.s`,
scripted scancodes polled via status RDRF) — plus the EmuTOS desktop
framebuffer hash at f1500. `make demos` regenerates `tests/demos/*.bin`
from source; CI re-assembles with both assemblers and compares against
the checked-in binaries. Two fixes fell out: IKBD `$FFFC00` reads now
return the 6850 **status** register (was ctrl; real hardware returns
status on reads — required for hardware-correct RDRF polling), and the
disassembler's MOVEM register-list display no longer merges D7 with A0.

**Timing suite** (`tests/test_timing.c`): hz_200 measured at 200 Hz
(Timer C /64 x 192, counted over 10 emulated seconds, PAL + NTSC); VBL
rate PAL 50.051 Hz (313x512 cycles at 8.02105 MHz) and NTSC 59.811 Hz;
floppy full-track read (9 sectors) completes in ~38k cycles against the
documented budget of 40k (model: 16 cycles latency + 8 cycles/byte; real
hardware is one 300 RPM revolution = 200 ms — precise FDC timing stays
post-M6 per spec). **NTSC CPU clock fixed**: real NTSC STs use a
32.215905 MHz master (color-burst crystal), so the CPU runs at
8.05397625 MHz (~0.4% faster than PAL); the MFP ratio is now per-machine
(the PAL branch keeps the exact literal `2.4576 / 8.02105` — golden
hashes depend on that double; the scaled form differs by 1 ulp). The
spec's 59.92 Hz NTSC target uses 262.5 interlaced lines on real
hardware; this emulator's progressive 263-line model measures 59.81 Hz
(< 0.2% deviation, documented).

**C-vs-Pascal lockstep finds a real mirror bug.** The new compat suite
compares absolute golden values across implementations, which had never
been done (previous Pascal tests were self-consistency only). It showed
the Pascal emulator's EmuTOS desktop diverging from C between frames
870-880 while everything through f870 was cycle- and pixel-identical.
Method: save a C machine state mid-boot, load it into the Pascal
emulator (the state format is cross-compatible — all fields verified
identical after load), then trace both at instruction granularity
(`machine_run(m,4)` = exactly one instruction) until the first
different step. Root cause: `pascal/src/st_m68k.pas` decoded the
brief-format indexed EA displacement with `SmallInt(Byte(ext and $FF))`,
which widens **unsigned** — displacement $BE (-66) became +190, so every
`(d8,An,Xn)` / `(d8,PC,Xn)` access with displacement >= $80 hit an
address 256 bytes off. EmuTOS's VDI stub selector `move.b $BE(a6,d0.w),d0`
read a different byte, choosing a different logic-op stub. Fixed with
`SmallInt(ShortInt(Byte(...)))` (the idiom already used for branch
displacements), regression test 13 mirrored in both `test_m68k` suites.
After the fix the Pascal emulator produces the **byte-identical EmuTOS
desktop** (fb=05EA04EB7665DA02 at f1500, same as C) and identical
timing-suite numbers.

Verification: 9 C suites + 4 asm68k suites pass locally; CI green
(c-tests, pascal-tests, toolchain-parity) on PR #6.

## 15. M7 — Release polish, headless scope (config, pacing, disk UI, docs)

Spec §16 defines M7 as "Release polish: config UI, fullscreen, warp mode,
docs" and §13 describes a windowed + fullscreen frontend with host audio.
Scope decision (agreed with the user): deliver M7's headless substance
now — configuration, frame pacing / warp mode, runtime disk UI, scaled
output, docs — and defer the windowed/fullscreen GUI frontend, which
needs a display toolkit decision (SDL2 or similar) the repo does not
have; the sandbox also has no display to verify a GUI against. No new
dependencies were added.

**Configuration** (`include/host.h`, `src/host.c`): `HostConfig` with
defaults, a key=value config file (`#` comments, whitespace-tolerant,
strict value parsing with file:line error reports), and CLI parsing with
**defaults < config file < CLI** precedence — `--config` is applied in a
first pass so the command line always wins regardless of position. Keys
match the long options without `--`. The module is separate from
`main.c` so `tests/test_host.c` can link it without a `main()`.

**Frame pacing** (`HostPacer`): `--realtime` locks presentation to the
emulated video rate (frame_cycles / CPU clock = 50.05 Hz PAL, 59.81 Hz
NTSC) using clock_gettime + nanosleep; if the host falls more than one
frame behind, the deadline resyncs (catch-up, no death spiral).
`--warp` (the historical default) never sleeps. Every frames-run reports
`pace: <mode>, <wall> s wall, <fps> fps (target <hz> Hz)`. Verified
live: 5 realtime frames = 0.100 s wall = 50.0 fps against the 50.05 Hz
target; the unit test asserts the realtime lower bound (nanosleep can
only overshoot) and that warp never sleeps.

**Scaled output**: `--scale N` (1..8) integer nearest-neighbour PPM
upscale, row-buffered; `tests/test_host.c` verifies header dimensions
and exact 2x2 pixel-block replication with no bleed between neighbours.

**Runtime disk UI** (spec §13 "Disk UI", headless form): `fdc_eject_image()`
closes the image, clears present/name, and aborts any in-progress DMA on
that drive so the CPU cannot hang on DRQ; the debugger REPL gained
`disk` (A/B + hd status), `disk <a|b> <file>` (insert), `eject <a|b>`.
TOS re-reads on its next access (the spec's "simplest" option). Covered
by `test_fdc` (eject semantics, error status on read from an empty
drive) and a scripted-REPL test in `test_debug`.

**Pascal mirrors**: `st_emu.pas` gained the same config file / pacing /
scale features (clock_gettime + nanosleep via libc, matching the C
semantics; the config `debug` key is accepted with a warning since the
Pascal host has no debugger — pre-existing gap), and `st_fdc.pas` gained
`fdc_eject_image` with `test_fdc.pas` checks. CI green on all three jobs.

**Deferred with the GUI frontend** (documented in spec §13): windowed +
fullscreen display, integer-scaled *window* presentation (the PPM dump
has it), CRT shader, host audio API output (the `--audio FILE` dump
exists), configurable frame skip, and an on-screen config/disk UI.

Verification: 10 C suites + 4 asm68k suites + selftest 37/37; CI green
(c-tests, pascal-tests, toolchain-parity) on PR #8.

## 16. M4 completion — MSA disk image support (read-only, C + Pascal)

Spec §16 M4 requires `.ST`/`.MSA`; only `.ST` existed. MSA (Magic Shadow
Archiver) support is now implemented in both implementations.

**Format** (verified against the MSA format documentation — info-coach.fr
"FD Image File Format", atari-forum format write-up, and the docs.rs
format198x crate — after direct fetches were blocked): 10-byte header of
big-endian words — magic `$0E0F`, sectors/track, sides-1, starting track,
ending track — then one block per track+side in alternating side order.
Each block is a big-endian word data length plus data: length == 512×spt
means a raw track copied verbatim; shorter means RLE where bytes copy
literally until `$E5`, which starts a run `$E5 <byte> <word count BE>`
(a literal `$E5` on disk is encoded as the run `$E5 $E5 $00 $01`).

**Implementation** (`src/fdc.c`): `fdc_open_image` sniffs the magic and
decodes MSA into an anonymous `tmpfile()` in absolute `.ST` layout —
tracks before the starting track are zero-filled so sector offsets stay
absolute — so the existing sector-offset DMA read path works unchanged.
Geometry (spt/sides/tracks) comes from the MSA header instead of file
size. Corrupt inputs (truncated header, invalid spt/sides/track ranges,
block longer than a track, RLE under/over-run) are rejected with -1.

**Read-only**: MSA images decode to a temp file but writes are refused
with the WD1772 write-protect error (status bit 6) — re-encoding RLE on
write is out of scope. The new `Fdc.img_readonly[]` flag is *recomputed*
by `fdc_open_image`, so state save/load round-trips preserve it without
a format change (load reopens images via `fdc_open_image`, verified by
test). `fdc_reset` deliberately does not clear it — media state persists
across reset like `present`.

**Pascal mirror** (`st_fdc.pas`): same decoder, but the temp file is
named (`GetTempDir` + pid + drive + counter) and reopened read-only;
`img_tmpname[]` (Pascal-only field) tracks it for deletion on
eject/close/replace. `st_types.pas` gains `img_readonly[]`/`img_tmpname[]`.

**Tests** (`tests/test_fdc.c` + `pascal/tests/test_fdc.pas`): build an
MSA with a raw track, an RLE track (literals + runs), an RLE track with
a literal `$E5` via run, and a second raw track; verify geometry from
the header, raw read-back, RLE literal/run decoding, the literal `$E5`,
absolute track/side/sector offsets, side selection via PSG port A,
write-protect error with data untouched, state round-trip preserving
read-only, and corrupt-file rejection. Live smoke: REPL `disk a
file.msa` detects, decodes and lists the image.

Verification: all 10 C suites pass, clean rebuild zero warnings,
`emutos.img` md5 unchanged; CI green on PR #9.

## 17. M5 gap closed — MFP USART (RS-232) virtualized as a host serial link (C + Pascal)

The spec §12 USART line ("RS-232 transmit/receive … minimal viable:
loopback/passthrough to host serial or file") was still a stub: UCR /
RSR / TSR / UDR (`$FFFA29`–`$FFFA2F`) fell through to plain storage in
`mfp_read`/`mfp_write`. This section implements the USART in both
implementations and virtualizes it as a bidirectional host bridge.

**Register semantics** (verified against the MC68901 datasheet, Atari ST
Internals, tos.hyp Rsconf documentation, and — decisively — a boot trace
of EmuTOS, which writes `UCR=$88, RSR=$01, TSR=$01` via Rsconf at boot):
UCR holds the line format only (bit 7 = clock ÷16, bits 6–5 = data bits,
bits 4–3 = start/stop, bit 2 = parity enable, bit 1 = parity type).
The **enable bits live in RSR/TSR bit 0**, not UCR: RSR bit 0 =
receiver enable (clearing it clears all RSR flags, per ST Internals),
TSR bit 0 = transmitter enable. Status bits are hardware-controlled:
RSR bit 7 = buffer full, bit 6 = overrun; TSR bit 7 = buffer empty
(tracks tx-pending). Reading UDR consumes the received byte and clears
the receiver flags. Interrupts per spec §8.2: I12 rx buffer full, I11 rx
error (overrun), I10 tx buffer empty; I9 (tx error) is not modelled.

**Stub data path** (spec §12 "minimal viable"): whole bytes on a fixed
~1 ms character time (`SERIAL_CHAR_CPU_CYCLES = 8192`, ≈9600 baud 8N1 at
8 MHz) — real baud follows Timer D / the UCR ÷16 bit and is not modelled
yet. Writing UDR while a byte is in flight flushes the previous byte
immediately (lossless simplification). The receiver buffer is one byte
deep like the real chip: a second push before the guest reads sets the
overrun flag + I11 and the latest byte wins.

**Host bridge** (the "virtualize it" part): transmitted bytes leave via
the `Machine.serial_tx` callback and/or loop back into the receiver
(`serial_loopback`); host→ST bytes arrive via `serial_rx_push()` (API +
debugger `serial send <hex>`) or by polling a host file
(`--serial-rx FILE`, one byte per ~2 ms poll so a polling or
interrupt-driven guest can keep up with the one-byte buffer).
`--serial-tx FILE` appends ST→host bytes with a flush per byte so the
host can `tail -f` the link live. Config keys `serial_tx` /
`serial_rx` / `serial_loopback` mirror the CLI options. These are host
state: they apply on the `--load-state` path too and survive state loads
(the C transactional load preserves them explicitly across `*m = *tmp`).

**Save states**: format bumped to **v2** — a 32-byte USART tail
(rsr, tsr, rx_data, rx_full, tx_pending, tx_data as u32 + tx_timer as
double bits) appended after the event queue. v2 readers accept v1 files
(USART power-on defaults); v1 readers reject v2 files. Byte-identical
between C and Pascal.

**Tests**: new `tests/test_serial.c` (11 suites total) covers reset
defaults, UCR readback, tx disabled/delivery/flush, I10/I11/I12
interrupt assertion + vectors, rx receive/overrun/disable-clears,
loopback, the rx-file bridge (incremental appends), state round-trip +
v1 compatibility + host-field preservation, and the new guest demo
`tools/asm68k/examples/serial.s` (8N1 init, "ST>" greeting, receive +
echo into a buffer at `$4000`) run end-to-end through the virtualized
link — assembled by both assemblers (CI parity loop extended) and
checked in as `tests/demos/serial.bin`. `tests/test_host.c` gains the
serial config-key/CLI parse cases. Live smoke: `--serial-tx` captures
`ST>`, `--serial-rx` + `--serial-tx` round-trips `HI` through the guest
echo, `--serial-loopback` ping-pongs (visible one-byte-buffer overrun,
as on real hardware).

Verification: all 11 C suites pass, clean rebuild zero warnings,
`emutos.img` md5 unchanged, EmuTOS boot goldens unchanged (test_compat
14/14 — the TSR read-back now returns buffer-empty where the old stub
returned the written value; nothing at boot branches on it).

## 18. Baud-accurate USART clocking (timer D bit clock, C + Pascal)

DEVLOG §17 delivered the USART with a fixed ~1 ms legacy char time.
This section makes the data path baud-accurate: when the guest programs
**timer D** (the ST baud generator — confirmed by disassembling
EmuTOS's Rsconf, which calls its timer-programming helper with timer
select 3 = timer D, TCDCR low nibble + TDDR), the USART is clocked **bit
by bit** from timer D expiries instead of a fixed delay.

**Implementation** (`src/mfp.c`): each timer D expiry (delay mode) calls
`usart_bit_clock()`; the UCR bit7 /16 divider counts 16 expiries per bit
time, and a char completes after start+data+parity+stop bit times
derived from the UCR format (bits 6-5 data bits, bit2 parity, bits 4-3
stop). TX delivers and RX lands on the bit clock, so a guest that
programs 9600 8N1 (timer D prescale /4 data 4, UCR $88) sees exactly
10 bits x 256 MFP cycles ~ 1.04 ms per char, and the /16 bit changes
the rate 16x as on hardware. RX bytes pushed by the host now land after
one char time on the same bit clock (overrun flagged if the wire or
buffer is still busy). When timer D is stopped, the legacy fixed char
time keeps unprogrammed guests working (documented deviation from real
hardware, which would never complete a char).

**State format v3**: 32-byte tail appended after the v2 USART tail
(tx_bitmode, tx_bits, tx_bits_needed, usart_div, rx_pend, rx_bits,
rx_bits_needed, rx_pend_data). Readers accept v1/v2/v3; older files get
power-on defaults for the new fields.

**Tests**: `tests/test_serial.c` gains baud-accurate cases — tx delivery
measured against the programmed rate (not delivered at 8300 CPU cycles,
delivered by 8500 for 9600 8N1), the /16 bit (16x faster without it),
rx landing after one char time, baud loopback, and state v3 round-trip
plus v2/v1 compatibility (tail truncation). The `serial.s` demo now
programs timer D itself (9600 baud) so the end-to-end guest test and
the CLI smoke (`--serial-rx`/`--serial-tx` round-trip) exercise the
baud path. Pascal mirror in `st_mfp.pas`/`st_state.pas`/`st_types.pas`
+`test_serial.pas`.

Verification: all 11 C suites pass, clean rebuild zero warnings,
`test_compat` 14/14 goldens unchanged (EmuTOS programs timer D at boot
but transmits nothing during boot), `emutos.img` md5 unchanged.
## 19. High-res mono 71 Hz video mode (--mono, C + Pascal)

Spec §17 open item "high-res mono mode requires separate 71 Hz output
path" is closed. With a mono monitor attached (`--mono` / config key
`mono`), the machine boots in the ST high-res monochrome mode:

- **Detect**: MFP GPIP7 (mono monitor detect, active low) is asserted at
  reset, so TOS/EmuTOS selects high-res itself — verified live: EmuTOS
  boots, reads GPIP7, writes resolution 2 to `$FF8260` and sets video
  base `$0F8000` on its own.
- **Timing** (GLUE documentation via the emu198x crate + atari-forum
  hardware measurements): 224 CPU cycles per line x 501 lines per frame
  = 112,224 cycles → 71.46 Hz at the PAL clock (71.75 NTSC; nominal
  71.2 — same class of documented deviation as the 263-line NTSC
  model). Visible window: DE lines 34..433 = 400 rows. Color modes are
  untouched (512 cycles/line, 313/263 lines) — all goldens unchanged.
- **Rendering**: 640x400 1bpp, 80 bytes/line, bit set = black ink on
  white paper (per the ST programming guides), visible lines 34..433
  map to framebuffer rows 0..399; border lines are outside the fb.
  The resolution register accepts the high-res value (2) only on mono
  machines (masked to 1 bit on color machines, as before).
- **State**: no format change — `shifter.mono` and GPIP were already
  serialized, so a saved mono state loaded into a color-configured
  machine keeps its 71 Hz mode (tested). `machine_mono` is host config
  applied at reset only.

**Tests**: new `tests/test_mono.c` (12 suites total) — color defaults
unchanged, mono timing (501 lines, 112,224 cycles, ~71 frames per
emulated second via VBL + frame callback), GPIP7 detect, resolution
register masking both ways, 1bpp render pixel checks incl. last row and
border lines, full-frame runs, and state round-trip carrying the mode.
Live proof: `./build/st-emu --rom build/emutos.img --mono --frames 1500
--ppm out.ppm` boots the EmuTOS mono desktop (grey dither desktop, white
menu bar, drive icons) at a 71.47 Hz pacing target. Pascal mirror in
`st_shifter.pas`/`st_mfp.pas`/`st_types.pas`/`st_emu.pas` +
`pascal/tests/test_mono.pas` (added to EMU_TESTS).

## 20. Precise WD1772 FDC timing (32 us/byte, rotational latency, seek/step)

Spec §17 open item "precise FDC timing (index pulse, WD1772 DRQ
timing)" is closed for the timing model itself (`.STX` container
support remains open). The FDC now times like the real chip:

- **Byte rate**: DRQ bytes shift at 32 us each (250 kbit/s) — 257 CPU
  cycles PAL / 258 NTSC, replacing the legacy 8-cycle model. A 512-byte
  sector transfer alone is ~131K cycles (was 4096).
- **Rotational latency**: the disk spins at 300 RPM (200 ms/rev =
  1,604,210 cycles PAL); sectors lie sequentially from the index pulse
  and the phase free-runs from reset, so the first DRQ of a read waits
  until the requested sector rotates under the head, plus a 40-byte
  ID-field lead. A sequential full-track read (9 sectors) now takes
  ~1 revolution like real hardware (measured 1,569,400 cycles).
- **Type-I commands** (restore/seek/step) with media present: the track
  register updates immediately but busy/IRQ wait for the head — step
  rates 6/12/2/3 ms per track from command bits 0-1 (TOS seekrate
  encoding), plus the 15 ms head settle when the v flag (bit 2) is set.
  Empty drives keep the legacy instant completion, which protects the
  no-floppy EmuTOS boot goldens.
- **E flag** (bit 4) on type II/III commands adds the 15 ms
  pre-execution delay before the first DRQ.
- **Index pulse**: logged once per revolution as a debug event
  (`DBG_EV_FDC_INDEX`, C only — Pascal has no debug event log).
- **Force interrupt** (`$D0`) aborts a pending deferred type-I
  completion as well as DMA.

No save-state format change: the model reuses the already-serialized
`byte_cycle`/`cmd_done_cycle`/`pending_cmd` fields (format stays v3).

**Tests**: `tests/test_fdc.c` gained `test_precise_timing()` (7 checks:
transfer floor, rotational latency ordering, E-flag delay, seek timing
with immediate track update + deferred IRQ, verify-flag settle,
empty-drive instant completion, index-pulse log count) and
`tests/test_timing.c` now budgets the full-track read at the 32 us/byte
floor (>= 1,184,256 cycles) with a ~9-revolution upper bound. Pascal
mirror in `st_fdc.pas` + `pascal/tests/test_fdc.pas`/`test_timing.pas`
(the index-pulse log check is C-only). All 12 C suites pass,
`test_compat` 14/14 goldens unchanged, `emutos.img` md5 unchanged.

## 21. STX (Pasti) disk image support — plain sector data, read-only (C + Pascal)

Spec §7/§17 `.STX` container support is delivered for images that store
plain sector data; copy-protection features remain open (below). The
format was reconstructed from the Pasti reverse-engineering docs
(DrCoolZic's Pasti documentation), the Pasti 0.4 writer disassembly
posted on atari-forum (npomarede), and Brad Smith's stx_dump.py.

- **Detect**: magic `"RSY\0"` in `fdc_open_image` (alongside the MSA
  `$0E0F` check), then `stx_open` decodes to an anonymous tmpfile in
  absolute .ST layout — the same pattern as MSA. Read-only: writes get
  the WD1772 write-protect error. No save-state format change: the
  image is re-opened (and re-decoded) from `img_name` on state load.
- **Two track encodings supported**:
  - *Simple tracks* (flags bit 0 clear — the ".ST-like" layout Pasti
    writes for plain disks): sector data follows the 16-byte track
    header directly, sectorCount x 512 bytes, sectors 1..N in order.
  - *Complex tracks* (flags bit 0 set): 16-byte sector descriptors
    (data offset relative to the data area, address track/head/number,
    size code, flags) followed by the sector data area. Descriptor
    offsets are honored, so sectors stored out of order decode
    correctly. Track-flags bit 5 (readTime semantics) is ignored — it
    does not change the data layout.
- **Geometry** comes from the records: spt = max sector number, heads
  from the side bit (track number bit 7), tracks = max cylinder + 1;
  missing sectors/tracks are zero-filled.
- **Rejected with a clear stderr error** (features this emulator
  cannot represent): raw MFM track images (flags bit 6), fuzzy masks
  and fuzzy-byte sectors, deleted/RNF/CRC-error sectors, non-512-byte
  sector sizes, timing records (revision 2 variable bit rate), and
  corrupt record sizes/offsets. Copy-protected images therefore fail
  to open with a message naming the feature and track — protection
  emulation (fuzzy bits, weak sectors, variable bit rate) is a
  separate future milestone that needs FDC-level support.
- Records are advanced by the record size field (Pasti pads track
  images to even boundaries; the record size is authoritative).

**Tests**: `tests/test_fdc.c` gained `test_stx()` — a synthetic image
mixing simple and complex tracks (including a reversed data area and
track-flags bit 5 set), DMA read-back on both sides, geometry checks,
write-protect error, state round-trip (re-decode on load), and 10
rejection cases (truncated header, track image, fuzzy mask, fuzzy
sector, RNF, CRC error, timing, size code, bad record size, no
sectors). Pascal mirror in `st_fdc.pas` (named temp file like MSA) +
`pascal/tests/test_fdc.pas`. All 12 C suites pass, goldens unchanged.

## 22. SDL2 windowed frontend (--gui, optional `make gui`, C host only)

Spec §13 frontend item is delivered as an optional SDL2 host. The toolkit
decision is SDL2; the frontend lives in `gui/` (outside `src/`, so the
default build, `make test` and CI never see SDL) and builds with
`make gui` -> `build/st-emu-sdl` (pkg-config sdl2, or SDL_CFLAGS/
SDL_LIBS overrides). `src/main.c` gains a `--gui` branch compiled only
under `-DHAVE_SDL2`; headless binaries reject `--gui` with a pointer to
`make gui`.

- **Video**: resizable window (640x400 x `--scale`), streaming texture
  of the shifter RGBA framebuffer (R,G,B,A bytes = ABGR8888 on
  little-endian), logical-size scaling; F11 or Alt+Return toggles
  fullscreen-desktop.
- **Pacing**: the GUI defaults to realtime pacing via the existing
  HostPacer unless `--warp`/`--realtime` was passed explicitly
  (new `realtime_set` config flag); `--frames N` (new `frames_set`
  flag) runs N frames then exits — which makes the frontend smoke-
  testable headless.
- **Audio**: PSG output (one sample per PSG clock = CPU/4 ~ 2 MHz) is
  box-decimated to the device rate (48 kHz mono) and queued with
  SDL_QueueAudio, dropping instead of building latency beyond ~250 ms;
  a pre-existing `--audio FILE` hook is chained, not replaced.
- **Input**: SDL scancodes mapped to Atari ST scancodes (table
  anchored against EmuTOS bios/ikbd.c, Hatari keymap.c and the repo's
  ikbd_key convention) -> `ikbd_key`; mouse motion/buttons ->
  `ikbd_mouse_move`/`ikbd_mouse_button` (SDL left = ikbd button 0,
  right = 1). Keypad and gamepad are not mapped yet.
- **C host only**: the Pascal host stays headless (no Pascal SDL
  bindings); like the debug event log, this is a host-side addition
  with no emulator-core change and no save-state impact.

**Verification** (SDL 2.30 headers + 2.32 runtime, dummy drivers):
clean compile/link zero warnings; `SDL_VIDEODRIVER=dummy
SDL_AUDIODRIVER=dummy ./build/st-emu-sdl --rom build/emutos.img --gui
--warp --frames 1500 --ppm out.ppm` boots EmuTOS and its PPM is
**byte-identical** to the headless `--frames 1500 --ppm` run (same
240,384,266 cycles); mono `--mono` PPM also byte-identical; paced run
of 60 frames takes 1.26 s wall (~50 Hz target); `--gui --audio FILE`
raw dump byte-identical to headless; headless binary rejects `--gui`
with the rebuild hint. Interactive input/fullscreen not exercisable
headless.

## 23. STX copy protection, phase 1 — sector status bits + fuzzy bytes (C + Pascal)

First of three planned phases for `.STX` copy-protection emulation
(spec §17), semantics anchored against Hatari's native STX implementation
(`src/floppies/stx.c`). Phase 1 covers per-sector descriptor flags on
sector reads; phase 2 (raw MFM track images + READ TRACK/READ ADDRESS)
and phase 3 (variable-bit-rate timing records) remain open.

- **Descriptor flags** (sector status on read completion, WD1772 status
  register bits): `0x10` RNF (record not found — status bit 4, IRQ, and
  **no DMA write**: the sector carries no data and its ID fields may be
  garbage, e.g. size code 0xB7 on Maupiti Island; size/offset validation
  is skipped for RNF), `0x08` CRC error (bit 3, data still lands),
  `0x20` deleted data mark (bit 5, data lands). A new command clears the
  previous error bits. `0x01` (timing) and raw-track `0x40` tracks are
  still rejected with a clear error (phases 3/2).
- **Fuzzy bytes** (`0x80`): the track's fuzzy mask record (mask bytes
  between the descriptors and the data area, 512 bytes consumed per fuzzy
  non-RNF sector in descriptor order) is copied into a per-drive blob at
  open; each fuzzy byte read returns `(byte & mask) | (rand & ~mask)` —
  mask bit 1 = stable, 0 = randomized. The random source is a
  deterministic hash of the cycle count and byte position (not libc
  `rand()`), so runs stay reproducible and save-state compatible; two
  reads of the same sector at different times differ exactly in the
  unmasked bits.
- **Validation**: the mask record must fit inside its track record
  (garbage `fuzzyCount` rejected); total mask bytes present must cover
  what the fuzzy sectors consume; simple tracks (flags bit 0 clear)
  ignore the fuzzy field entirely, matching Hatari.
- **Metadata lifetime**: per-drive `stx_meta[]` (one `StxSectorMeta`
  {flags, fuzzy_off} per geometry sector) + `stx_fuzzy[]` blob are host
  state rebuilt from `img_name` on state load — **no serialized format
  change** (state stays v3, C/Pascal byte-identical). Eject/close/load
  free them via the new public `fdc_unload_image()`.
- **Known deviations** (intentional): sectors absent from the image still
  read as zero-filled success rather than RNF; STX stays read-only (no
  write save-buffer); multi-sector reads complete after one sector
  (pre-existing model).

**Verification**: `tests/test_fdc.c` gains `test_stx_protection()` — a
hand-built 9-sector protected track (plain, RNF with garbage size code,
CRC, deleted, two fuzzy sectors with complementary nibble masks) checking
status bits, the RNF no-DMA-write sentinel, fuzzy stable/varying nibbles
across two reads, mask-pointer advance between fuzzy sectors, state
round-trip (metadata rebuilt on load), eject freeing metadata, rejection
of an out-of-record fuzzy mask, and simple-track fuzzy-field ignore.
Pascal mirrored in `pascal/tests/test_fdc.pas`. Full `make test`: 12/12
suites pass, zero warnings, `build/emutos.img` md5 unchanged.

## 24. STX copy protection, phase 2 — raw track images + READ TRACK/READ ADDRESS (C + Pascal)

Second of three planned phases for `.STX` copy-protection emulation
(spec §17), semantics anchored against Hatari's `src/floppies/stx.c`
(`STX_BuildTrack`, `FDC_ReadTrack_STX`, `FDC_ReadAddress_STX`).
Phase 3 (variable-bit-rate timing records) remains open.

- **Raw MFM track images** (track flags `0x40`, optional sync word
  `0x80`): the track record carries a size word (plus a sync-position
  word when `0x80`) followed by the raw track bytes. Descriptor
  `DataOffset`s are relative to the track data start (after descriptors
  and fuzzy mask, before the image header — Pasti doc:
  `sector_data_position = track_data_position + dataOffset`), so sector
  data may sit inside or after the image. Image-only tracks (sector count 0)
  are accepted; a track with sectors and no descriptor block stays a
  simple track and ignores the image flags (Hatari `STX_BuildTrack`).
  Images are validated to fit their record; image bytes are copied into
  a per-drive blob with a per-track index (`StxTrackInfo`: offset, size,
  sync position, header `MFMSize`, simple flag) — host state rebuilt
  from `img_name` on load, **no save-state format change**.
- **READ TRACK (`0xE0`)**: waits for the index pulse, then streams the
  whole track via DMA at 32 us/byte. With a raw image, the image bytes
  are streamed exactly; without one, a standard-layout track is
  synthesized (Hatari `FDC_ReadTrack_STX`): GAP1 60×`4E`, then per
  sector GAP2 12×`00` + `A1 A1 A1 FE` + mastered ID field + stored ID
  CRC + GAP3a 22×`4E` + GAP3b 12×`00` + `A1 A1 A1 FB` + sector data +
  computed data CRC + GAP4 40×`4E`, padded with `4E` to the track size
  (raw image size, else header `MFMSize` — bits for simple tracks —
  else 6268). Sectors that would not fit are skipped (Hatari guard).
- **READ ADDRESS (`0xC0`)**: streams the 6 ID-field bytes (track, head,
  sector, size, CRC hi/lo) of the next ID field to rotate under the
  head (uniform sector model, consistent with `fdc_rot_latency`).
  Mastered ID fields come from the sector descriptor — which may
  deliberately disagree with the physical location; descriptor-less
  images get physical values with a computed CRC. An ID field with both
  RNF and CRC set reports the CRC error status bit (Hatari).
- **CRC-16/CCITT-FALSE** (poly `0x1021`, preset `0xFFFF`, MSB-first) for
  synthesized ID/data CRCs — the MFM CRC the WD1772 generates over
  address marks + data; verified against the standard check vector
  (`"123456789"` → `0x29B1`).
- **Metadata**: `StxSectorMeta` gains the mastered ID fields, bit
  position and an `id_valid` flag; the meta array is now allocated
  whenever the image has any descriptor block (not only when protection
  flags are used), so READ ADDRESS returns mastered IDs whenever the
  file carries them. Pascal init uses `FillChar` (GetMem is not calloc).
- **Known deviations** (documented): a save state taken mid-READ-ADDRESS
  resumes with the next sector approximated from the current rotational
  position (`dma_next_sector` is host state); synthesized tracks use the
  uniform sector model rather than descriptor bit positions; WRITE TRACK
  (`0xF0`) remains a stub (images are read-only); sectors absent from
  the image still read as zero-filled success.

**Verification**: `tests/test_fdc.c` gains `test_stx_rawtrack()` — a
4-record image (raw image, image+sync word, no image with `MFMSize=700`,
image-only track) checking geometry and the raw index, sector reads with
data after the image, READ TRACK streaming each raw image byte-exactly
(with sentinels proving exact lengths), the synthesized track layout
byte-by-byte (gaps, address marks, mastered ID + stored CRC, data,
computed data CRC, padding), READ ADDRESS mastered ID bytes and the
RNF+CRC status rule, the computed-CRC path on a descriptor-less track,
state round-trip (index rebuilt on load), eject cleanup, and rejection
of an image whose size word exceeds its record. Pascal mirrored in
`pascal/tests/test_fdc.pas`. Full `make test`: 12/12 suites pass, zero
warnings, `build/emutos.img` md5 unchanged; `make -C pascal
integration-pass` fully green under fpc 3.2.2; C/Pascal toolchain
parity byte-identical.

## 25. STX copy protection, phase 3 — variable bit rate (timing tables + ReadTime) (C + Pascal)

Final phase of `.STX` copy-protection emulation (spec §17), semantics
anchored against Hatari's `src/floppies/stx.c` (`FDC_ReadSector_STX`
timing distribution, `STX_BuildTrack` timing-record parsing) and the
Pasti format documentation (DrCoolZic v0.5). This phase also fixes a
phase-2 offset-base bug found during research: descriptor `DataOffset`s
are relative to the track data start (before the image header), not to
the end of the raw image — see the corrected §24 note above.

- **Revision-2 timing records** (sector descriptor flag `0x01`, file
  header revision byte = 2): the track carries a timing record after
  the sector data — at `track_data + MaxOffsetSectorEnd`, or just after
  the raw track image when all sector data sits inside it (Hatari
  `pTiming` correction). The record is a 4-byte descriptor (flags +
  size) followed by big-endian 16-bit words, 32 words (64 bytes) per
  timing-flagged non-RNF sector in descriptor order. Words are
  validated to fit the record and copied into a per-drive host-endian
  blob; each sector's `StxSectorMeta.timing_off` points at its table.
- **Revision-0 files** with the timing flag use Hatari's fixed
  `TimingDataDefault` table (Macrodos), embedded as a shared 32-word
  table in the blob — no timing data needed in the file.
- **Whole-sector ReadTime** (descriptor word at offset 6, microseconds;
  0 = standard): stored per sector and used when no block table exists.
- **Per-byte transfer delay** on type-II sector reads: block cycles =
  `word * 32 + 28` FDC cycles (8 MHz), distributed over the 16 bytes
  with rint (ties-to-even) rounding — implemented as integer
  `rint_shr()` so C and Pascal agree bit-for-bit; ReadTime distributes
  `read_time * 8` FDC cycles over the 512 bytes the same way. FDC
  cycles convert to CPU cycles at 0.125 us each. Writes, READ TRACK and
  READ ADDRESS keep the standard 32 us/byte. All timing state is host
  state rebuilt from `img_name` on load — **no save-state format
  change**.
- **Known deviations**: the first byte's delay is covered by the
  rotational-latency model (which uses standard byte times for the ID
  lead); READ TRACK synthesis ignores timing tables (Hatari does the
  same — a track needing precise timing carries a raw image).

**Verification**: `tests/test_fdc.c` gains `test_stx_timing()` — a
revision-2 track with a standard sector, a timing-table sector (word
0x100 → ~2x slow blocks) and a ReadTime sector (8192 us → ~0.5x rate),
checking blob/meta wiring, big-endian conversion, data integrity on
timed sectors, and measured transfer-rate ratios (first-DMA-byte → IRQ,
which cancels rotational latency): plain ≈ 257 cycles/byte, table ≈ 2x,
ReadTime ≈ 0.5x. A revision-0 image verifies the shared default table
(~standard average rate), and a revision-2 image whose timing data
exceeds its record is rejected. Pascal mirrored in
`pascal/tests/test_fdc.pas`. Full `make test`: 12/12 suites pass, zero
warnings, `build/emutos.img` md5 unchanged; `make -C pascal
integration-pass` fully green under fpc 3.2.2; C/Pascal toolchain
parity byte-identical. With this, all three planned STX
copy-protection phases are delivered.

## 26. FDC gaps — absent sectors (RNF) + WRITE TRACK save buffer (C + Pascal)

Closes the two remaining WD1772 command/format gaps against Hatari's
`src/floppies/fdc.c` + `stx.c`, completing the type-III command set.

- **Absent sectors on descriptor tracks**: an STX track record with a
  sector-descriptor block (`STX_TRACK_SECTORS`) now marks the track
  (`StxTrackInfo.has_descr`); a sector number with no descriptor is
  *absent from the image* and READ SECTOR reports **RNF** (status bit 4,
  IRQ, no DMA write) instead of returning zero-fill — Hatari's
  `STX_FindSector` fails the same way. READ ADDRESS skips absent sectors
  when locating the next ID field (bounded scan, wraps at spt), and READ
  TRACK synthesis emits only sectors that actually have descriptors.
  The rule is per-track, not per-drive: metadata is allocated
  drive-wide, so a per-drive rule would wrongly RNF simple-track sectors
  in mixed images. **Documented deviation**: simple tracks and non-STX
  images keep the zero-fill behavior (Hatari rejects those reads).
- **WRITE TRACK (0xF0)**: on `.STX` images the whole track is streamed
  via DMA into a per-drive save buffer (`Fdc.wt_buf/wt_size/wt_track/
  wt_side/wt_valid`, host state — not serialized, freed on
  unload/eject) after the index-pulse wait, mirroring READ TRACK's type
  III timing; a subsequent READ TRACK on the same track/side plays the
  buffer back byte-exactly and rewriting replaces it. This goes one step
  beyond Hatari, whose READ TRACK never serves written tracks back
  (`pDataRead = NULL` TODO). On `.ST`/`.MSA` images the command is
  rejected with **lost-data** status (0x04), Hatari-exact
  (`FDC_WriteTrack_ST`: "not supported with ST/MSA files").

**Verification**: `tests/test_fdc.c` gains `test_fdc_gaps()` — a
5-track image with a middle-gap descriptor track (sectors 1,3 present,
2 absent), a single-sector descriptor track, a simple track and two
raw-image tracks: absent-sector RNF with DMA sentinels, present-sector
reads, READ ADDRESS deterministically returning only present IDs
(4x on the single-sector track, 6x on the gap track), WRITE TRACK →
READ TRACK byte-exact read-back with exact-length sentinels, other
track/side unaffected, rewrite replacement, sector reads unaffected,
eject freeing the buffer, and `.ST` WRITE TRACK → lost-data with the
image still readable. Pascal mirrored in `pascal/tests/test_fdc.pas`.
Full `make test`: 12/12 suites pass, zero warnings, `build/emutos.img`
md5 unchanged; `make -C pascal integration-pass` fully green under
fpc 3.2.2. (The non-512-byte sector gap noted here was closed by §27 below.)
## 27. Variable sector sizes — 128 << (ID_Size & 3) (C + Pascal)

Last planned FDC format gap: STX descriptor tracks may carry sectors
of 128/256/512/1024 bytes (size codes 0-3). Semantics anchored against
Hatari's `stx.c` (`SectorSize = 128 << (ID_Size & FDC_SECTOR_SIZE_MASK)`,
high bits of the code masked off with only a warning there) and
`fdc.c` (DMA `BytesToTransfer = 128 << (Next_LEN & 3)`).

- **Layout pass**: when any descriptor exists, every slot gets an
  explicit `data_off`/`data_size` in the decoded temp image
  (`StxSectorMeta` gains both fields — host state, rebuilt on
  open/state-load, save-state format unchanged). Descriptor sectors
  get `128 << (code & 3)`; slots without a descriptor keep 512-byte
  zero fill. Without any descriptor the fixed .ST formula applies
  (simple tracks are 512-byte by definition). `sector_offset()` and
  the new `fdc_sector_size()` are meta-aware.
- **Everything follows the descriptor's size**: READ/WRITE SECTOR DMA
  length, fuzzy mask consumption (SectorSize bytes per fuzzy sector,
  descriptor order), timing-table words (SectorSize/16) and the
  timing-record position (`max_end = DataOffset + SectorSize`),
  ReadTime distribution shift (log2 of the size — all sizes are
  powers of two), and READ TRACK synthesis (per-sector data length,
  fit guard `102 + size`, data read at the slot's `data_off`).
- READ ADDRESS keeps returning the mastered size code byte (high bits
  included); only the size computation masks them. RNF sectors carry
  no data and skip size handling, Hatari-exact.

**Verification**: `tests/test_fdc.c` gains `test_stx_sectorsize()` — a
4-track image with 128/256/512/1024-byte sectors, a high-bit size code
(0x83 -> 1024 bytes, mastered code preserved), two fuzzy sectors
(128+512-byte masks), and a 128-byte timing sector (8 words, word
0x0100): layout offsets/sizes checked slot-by-slot, exact-length reads
with DMA sentinels for every size, fuzzy bit stability, READ ADDRESS
mastered size codes, READ TRACK synthesis checkpoints at the
size-dependent positions, and a measured ~2x transfer-rate ratio for
the timed 128-byte sector vs a plain one. The old "non-512 sector size
rejected" negative test now covers data shorter than its size code
(still rejected). Pascal mirrored in `pascal/tests/test_fdc.pas`.
Full `make test`: 12/12 suites pass, zero warnings, `build/emutos.img`
md5 unchanged; `make -C pascal integration-pass` fully green under
fpc 3.2.2. With this, all planned STX/FDC format features are
delivered.
## 28. Frontend extras - keypad scancodes, keymap file, gamepad, CRT filter (C host only)

Closes the remaining spec §13 frontend items on the optional SDL2 host
(`gui/`, `make gui`; the Pascal host stays headless). No emulator-core
change, no save-state impact.

- **Keypad scancodes**: the SDL->ST mapping is now a table
  (`gui/keymap.c`) instead of a switch, and gains the numeric keypad
  (EmuTOS `bios/ikbd.c`: `KEYPAD_START 0x67`..`KEYPAD_END 0x70` =
  7 8 9 4 5 6 1 2 3 0, `KEY_ENTER 0x72`) and the keypad operators
  (Hatari keymap tables, cross-checked against libretro/hatari
  `src/keymap.c` and ARAnyM `src/input.cpp`: DIVIDE 0x65, MULTIPLY
  0x66, MINUS 0x4A, PLUS 0x4E, PERIOD 0x71) plus HELP 0x62.
- **`--keymap FILE`** (config key `keymap`): per-line overrides
  `<SDL scancode name> <ST code>` - `#` comments, hex or decimal
  codes, 0 unmaps a key; names resolve via `SDL_GetScancodeFromName`
  so names with spaces ("Keypad 7") work (the parser splits on the
  LAST token). Bad lines are skipped with a warning; a missing file
  keeps the built-in defaults.
- **Gamepad**: the first SDL GameController (hotplug-aware) maps to
  IKBD joystick 0 - left stick and dpad drive the direction bits
  (repo convention: bit0 up, bit1 down, bit2 left, bit3 right; axis
  threshold 8000/32767), A button is fire. Disconnect recenters.
- **`--crt`** (config key `crt`, default off): software CRT filter
  over the RGBA framebuffer before texture upload - scanlines (odd
  rows x0.62), aperture grille (every 3rd column x0.85) and a
  separable quadratic vignette (precomputed 8.8 fixed-point
  row/column factors). SDL2 has no shader pipeline, so this is a
  host-side pixel loop; the unfiltered path and the PPM dump (which
  reads the shifter framebuffer directly) are byte-identical to
  before.

**Verification** (SDL2 from Debian `libsdl2-dev` headers + the
pysdl2-dll runtime, dummy video/audio drivers): headless `make test`
12/12 suites incl. new `test_host.c` cases for `--crt`/`--keymap`
parsing; a keymap unit harness (default table incl. all keypad
codes, file overrides, names with spaces, bad lines, unmap,
missing-file fallback) ALL PASS; a gamepad harness driving a real
SDL virtual joystick through `sdl_run` (stick left + dpad up + A
held -> `ikbd.joy[0] = 0x05`, `joy_buttons[0] = 1`) ALL PASS; a CRT
harness checking the filter math pixel-by-pixel (scanline/grille/
vignette/combined factors, alpha preserved, source framebuffer
untouched) ALL PASS; GUI smoke runs: default and `--crt` PPM md5
identical to the pre-change golden, keymap load/fallback and
gamepad/CRT log lines correct.
