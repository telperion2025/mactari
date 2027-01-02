# Atari ST Emulator (work in progress)

A from-scratch emulator core for a stock Atari 520ST/1040ST, implemented in C11
per [docs/atari-st-emulator-design-spec.md](docs/atari-st-emulator-design-spec.md).

## Status

Implemented and unit-tested:

- **MC68000 CPU core** — full base instruction set (data movement, arithmetic,
  logic, shifts/rotates, bit ops, branches, DBcc/Scc, MOVEM, MOVEP-less,
  exceptions incl. line-A/line-F, interrupt sampling with autovector/MFP
  vector acknowledge, STOP/RTE/RTS/RTR, privilege checks)
- **Bus + MMIO** — RAM up to 4 MB, TOS ROM window at `0xFC0000`, cartridge at
  `0xFA0000`, I/O page at `0xFF8000`
- **Shifter/GLUE video** — low/mid/high-res rendering, 16-entry 12-bit palette,
  PAL 313-line / NTSC 263-line frames at 512 cycles/line, HBL (IPL 2, `$68`)
  and VBL (IPL 4, `$70`) autovector pulses, RGBA framebuffer, and the **mono
  high-res 71 Hz mode** (`--mono`: GPIP7 mono detect, 224 cycles/line x 501
  lines ~71.5 Hz, 640x400 1bpp rendering — EmuTOS boots its mono desktop)
- **MFP 68901** — timers A–D with prescalers, GPIP lines, IER/IPR/IMR/ISR,
  vector base `$40` (Timer C 200 Hz = `$114`, FDC = `$11C`, ACIA = `$118`,
  Blitter done = `$10C`), level-6 IRQ with IACK vector, and the **USART
  (RS-232)**: UCR/RSR/TSR/UDR register semantics with tx/rx enable bits,
  buffer full/empty status, overrun detection, I10/I11/I12 interrupts,
  and a host bridge (`--serial-tx`/`--serial-rx`/`--serial-loopback`)
- **YM2149 PSG** — 3 tone + noise + envelope, AY logarithmic DAC table,
  per-frame sample buffer with host callback
- **WD1772 + DMA floppy** — type I/II commands, sector read/write via DMA
  against `.ST` images (A:/B:) and read-only `.MSA` (magic-detected,
  RLE-decoded) and `.STX` (Pasti; simple and sector-descriptor tracks
  decoded, RNF/CRC-error/deleted-mark status bits, fuzzy bytes, raw MFM
  track images, READ TRACK/READ ADDRESS, variable bit rate via timing
  tables and ReadTime, absent-sector RNF, WRITE TRACK with read-back,
  variable sector sizes 128-1024 bytes) images — write-protect error
  on write attempts — plus an ACSI hard-disk stub; precise timing:
  32 us/byte DRQ, 300 RPM rotational latency, seek/step and head-settle
  delays (DEVLOG §20/§21/§23/§24/§25/§26/§27)
- **IKBD** — 6850 ACIA at `0xFFFC00`, key/mouse/joystick injection, GPIP4 IRQ
- **Blitter** — functional copy with done interrupt on GPIP3
- **Save states** — versioned format, transactional load, `--save-state`/
  `--load-state`; deterministic resume (verified byte-identical re-runs)
- **Debugger** — `--debug` REPL: breakpoints (address/symbol/exception),
  disassembler, memory/register/peripheral viewers, cycle-stamped event
  log, in-REPL state save/load; asm68k `-s/--sym` symbol files
- **Headless host** — loads flat binaries or TOS ROM images, runs N frames or
  N cycles, dumps framebuffer to PPM and audio to raw s16le

Verified against real software: EmuTOS 1.3 boots to a fully rendered AES
desktop (C and Pascal produce byte-identical framebuffers), plus a demo
suite (VBL bouncing ball, PSG audio, IKBD keyboard echo) checked against
golden hashes in `tests/golden/compat.txt`, and timing verification
(hz_200 = 200 Hz, VBL 50.05 Hz PAL / 59.81 Hz NTSC, floppy full-track
read at the 32 us/byte + rotational-latency model — ~1 revolution per
track like real hardware) in `tests/test_timing.c`.

## Build & test

```sh
make          # builds build/st-emu (auto-detects arm64 Apple Silicon)
make test     # builds and runs all 10 unit/integration suites
make demos    # regenerates tests/demos/*.bin from tools/asm68k/examples
```

### Apple Silicon optimization

On arm64 the Makefile builds with `-O3 -flto -mcpu=apple-m1 -mtune=<host>`
(e.g. `-mtune=apple-m4` on an M4). On top of that:

- **Computed-goto dispatch** in the 68000 interpreter (GCC/clang labels-as-values)
- **Bulk peripheral advance** — devices advance once per instruction instead of
  per CPU cycle (line-granular video, fractional-clock MFP, batched PSG)
- **NEON `vtbl` renderer** — low-res scanlines convert 16 pixels per 4 `vtbl`
  lookups against a 64-byte RGBA palette table (scalar fallback elsewhere)
- Central `machine_update_ipl()` keeps interrupt aggregation cheap

Benchmark (`./build/st-emu --bench 500000000`, DBRA stress loop on an M4):
**~360 emulated MHz ≈ 45× realtime** (vs ~223 MHz for a plain `-O2` build).

## Run

```sh
./build/st-emu --pal --ram 1024 --rom tos.img --floppy0 disk.st --frames 100 --ppm frame.ppm
./build/st-emu --bin myprog.bin --load 0 --frames 3 --ppm frame.ppm   # flat binary at 0
./build/st-emu --config machine.cfg                                     # config file
./build/st-emu --rom tos.img --frames 300 --realtime                   # paced to 50 Hz
./build/st-emu --rom tos.img --frames 100 --ppm big.ppm --scale 2       # 2x upscaled dump
```

Options: `--pal/--ntsc`, `--mono` (mono monitor: 71 Hz high-res video mode),
`--ram KB`, `--rom FILE`, `--bin FILE --load ADDR`,
`--floppy0/--floppy1 FILE`, `--hd FILE`, `--frames N`, `--cycles N`,
`--ppm FILE`, `--audio FILE`, `--save-state FILE`, `--load-state FILE`,
`--debug`, `--bench CYCLES`, plus M7 additions: `--config FILE`,
`--realtime` / `--warp`, `--scale N` (1..8), and the RS-232 host bridge:
`--serial-tx FILE` (ST→host bytes appended to FILE, flushed per byte),
`--serial-rx FILE` (bytes appended to FILE by the host are fed into the
ST receiver, one byte per ~2 ms poll), `--serial-loopback` (tx bytes also
loop back into the receiver).

**Configuration file** (`--config FILE`): `key=value` lines, `#` comments,
blank lines ignored. Keys match the long options without `--`: `pal`,
`ram` (KB), `rom`, `bin`, `load`, `floppy0`, `floppy1`, `hd`, `frames`,
`cycles`, `ppm`, `audio`, `save_state`, `load_state`, `debug`, `mono`,
`realtime`, `scale`, `bench`, `serial_tx`, `serial_rx`, `serial_loopback`.
Booleans accept `1/0/true/false/yes/no/on/off`.
Precedence: defaults < config file < command line (CLI always wins,
regardless of where `--config` appears).

**Frame pacing**: `--warp` (default) runs flat out; `--realtime` locks
presentation to the emulated video rate (50.05 Hz PAL / 59.81 Hz NTSC)
with a dynamic cycle budget — if the host falls more than one frame
behind, the deadline resyncs instead of spiralling. Every run reports
`pace: <mode>, <wall> s wall, <fps> fps (target <hz> Hz)`.

**Runtime disk UI** (debugger REPL, `--debug`): `disk` shows floppy A/B
and ACSI hd status, `disk a FILE` / `disk b FILE` insert an image at
runtime, `eject a` / `eject b` eject (aborts any in-progress DMA on that
drive). TOS re-reads on its next access.

**RS-232 host bridge**: the MFP USART is virtualized as a serial link to
the host. `./build/st-emu --bin prog.bin --serial-tx out.bin
--serial-rx in.bin` runs a guest serial program while the host tails
`out.bin` (ST→host) and appends commands to `in.bin` (host→ST, delivered
one byte per ~2 ms poll — the receiver buffer is one byte deep, matching
the real 68901). In the debugger, `serial` shows USART status and
`serial send 41 42 0D` injects host→ST bytes. **Baud-accurate**: when
the guest programs timer D (like TOS Rsconf does), chars are clocked out
and in bit by bit from timer D expiries at the programmed rate (UCR /16
bit included); with timer D stopped a fixed ~1 ms legacy char time is
used. USART state is part of save states (format v3, v1/v2 files still
load).

**Frontend scope**: the host is headless (PPM/audio file output). The
windowed + fullscreen frontend with host audio from spec §13 is deferred
— it needs a display toolkit decision (see `docs/DEVLOG.md` §15).

## Layout

```
src/m68k_core.c  src/m68k_ops.c   68000 CPU
src/bus.c        src/io.c        memory map + I/O dispatch
src/machine.c                   scheduler + run loop
src/shifter.c    src/mfp.c       video, MFP
src/psg.c        src/fdc.c       sound, floppy/ACSI
src/ikbd.c       src/blitter.c   input, blitter
src/host.c                      config file/CLI, pacing, scaled PPM
src/main.c                      headless host
tests/                          unit + integration tests
tools/asm68k                    68000 cross-assembler (flat binary or .o68)
tools/ld68k                     linker: .o68 objects -> flat binary / TOS .PRG
docs/                           design spec + DEVLOG (decision record)
```

Write test programs in 68000 assembly instead of hand-encoding opcodes:

```sh
tools/asm68k/build/asm68k -o demo.bin tools/asm68k/examples/vbl_demo.s
./build/st-emu --bin demo.bin --load 0 --frames 3 --ppm frame.ppm
```

## Known limitations

- No real TOS ROM is bundled (copyright); boot-test with your own TOS image.
- FDC timing models the WD1772 wire behavior (32 us/byte, 300 RPM
  rotational latency, step/settle delays) but is not bit-level
  cycle-exact. `.STX` images load read-only with per-sector RNF/CRC/
  deleted-mark status bits, fuzzy bytes, raw MFM track images,
  READ TRACK/READ ADDRESS, variable bit rate, absent-sector RNF,
  WRITE TRACK with read-back and variable sector sizes 128-1024 bytes
  (DEVLOG §23/§24/§25/§26/§27 — all planned copy-protection phases,
  the type-III command set and format features delivered).
- CPU cycle counts are approximate per-instruction, not per-bus-cycle exact.
- Optional SDL2 windowed frontend (`make gui`, needs SDL2 dev headers):
  `./build/st-emu-sdl --rom tos.img --gui` — resizable window, F11/
  Alt+Return fullscreen, 48 kHz audio, keyboard/mouse via IKBD;
  runs until the window is closed (or `--frames N`), paced unless
  `--warp`. Extras: full keypad scancodes, `--keymap FILE` mapping
  overrides, gamepad -> IKBD joystick 0 (stick/dpad + A = fire), and
  `--crt` software CRT filter (scanlines + grille + vignette, default
  off). C host only; the headless binary remains the default
  (DEVLOG §22/§28).

## Licence

Copyright (c) 2026 Andrew Christison, under the GNU General Public License, version 2 or later: see [LICENSE](LICENSE). The blitter is based on EmuTOS's, which decides the licence: see [NOTICE](NOTICE).
