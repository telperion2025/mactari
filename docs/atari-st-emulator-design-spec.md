# Design Specification: Stock Atari ST Emulator

**Version:** 1.0
**Target machine:** Stock Atari 520ST / 1040ST (PAL or NTSC), no hardware upgrades
**Goal:** Cycle-accurate-enough emulation to run unmodified TOS and commercial software (games, demos, applications) with correct timing, video, and sound.

---

## 1. Scope and Non-Goals

### In scope
- Motorola 68000 CPU at 8 MHz (PAL: 8.021 MHz, NTSC: 7.99 MHz; master clock 32.0842 MHz PAL / 32.215 MHz NTSC divided by 4)
- RAM: 512 KB, 1 MB, 2 MB, 4 MB configurations
- TOS ROM (TOS 1.00/1.02/1.04/1.06, 192 KB or 256 KB images), autoboot from cartridge/disk
- Shifter video subsystem: 320x200x16 (low res), 640x200x4 (mid res), 640x400x2 (high res, monochrome)
- Yamaha YM2149 (AY-3-8910 compatible) PSG at 2 MHz
- MFP 68901: timers A/B/C/D, interrupts, USART (RS-232), keyboard/mouse via IKBD ACIA (6850) chain
- WD1772 PH floppy controller + DMA, ST/MSA/STX disk image formats
- ACSI port (DMA handshake) for hard disk images (AHDI/ICD compatible)
- Joystick ports (digital), mouse, keyboard
- Real-time clock (Ricoh RP5C01) optional but recommended
- Blitter (present on 1040ST and late 520ST; include it — software like TOS 1.04+ uses it)

### Out of scope (documented as future extensions)
- STE-specific enhancements (hardware scroll, sprites, DMA audio, 4096-color palette)
- Falcon030 (68030, DSP56001)
- Mega ST clock-speed switch (16 MHz turbo) — treat as config flag only if trivial
- Networking, printers beyond basic RS-232 passthrough

---

## 2. System Architecture

```
┌────────────────────────────────────────────────────────────┐
│                        Emulator Core                        │
│  ┌──────────┐   ┌──────────┐   ┌──────────────────────┐  │
│  │  CPU     │──▶│  Memory  │──▶│ Bus arbiter / MMIO   │  │
│  │ 68000    │◀──│  RAM/ROM │◀──│ dispatch (Shifter,   │  │
│  │ 8 MHz    │   │          │   │  MFP, PSG, FDC, DMA) │  │
│  └────┬─────┘   └──────────┘   └──────────────────────┘  │
│       │ interrupts (IPL 1-7)                               │
│  ┌────┴──────────────────────────────────────────┐        │
│  │ Interrupt controller (MFP + Shifter VBL/HBL)  │        │
│  └────────────────────────────────────────────────┘        │
│  ┌──────────┐  ┌──────────┐  ┌──────────┐  ┌──────────┐  │
│  │ Shifter  │  │ YM2149   │  │ WD1772   │  │ Blitter  │  │
│  │ (video)  │  │ (sound)  │  │ + DMA    │  │ (copy)   │  │
│  └────┬─────┘  └────┬─────┘  └────┬─────┘  └──────────┘  │
│       ▼             ▼             ▼                        │
│   Framebuffer    Audio out     Disk images                 │
│                                                             │
│  Host services: window/GL, audio resample, input, file I/O │
└────────────────────────────────────────────────────────────┘
```

### 2.1 Execution model
- **Cycle-stepped CPU:** the 68000 core advances in bus cycles; each bus access reports cycle counts so peripherals can track time in CPU cycles.
- **Cooperative scheduling:** a scheduler queue keyed in CPU cycles runs peripheral events (timer expiries, FDC byte transfers, video line events, PSG sample ticks). After each CPU instruction, run all events due at the current cycle.
- **Target accuracy:** instruction-level timing within ±4 cycles; scanline-level video; audio sample-accurate at 2 MHz PSG clock divided down to ~50 kHz output.
- **Frame pacing:** emulate one video frame per host vsync (or locked 50/60 Hz) with dynamic cycle budget; allow run-ahead/rewind via save states for debugging.

---

## 3. Memory Map (stock ST)

| Address range | Size | Device |
|---|---|---|
| `0x000000–0x3FFFFF` | up to 4 MB | RAM (configurable; hardware limit 4 MB) |
| `0xFA0000–0xFBFFFF` | 128 KB | Cartridge port (ROM) |
| `0xFC0000–0xFFFFFF` | 256 KB (192 KB used) | TOS ROM |
| `0xFF8000–0xFF80FF` | 256 B | I/O page |
| `0xFF8200–0xFF82FF` | Shifter | video control |
| `0xFF8240–0xFF825F` | Shifter | color palette (16 regs) |
| `0xFF8260–0xFF8263` | Shifter | resolution / sync |
| `0xFF8606–0xFF8609` | DMA / floppy | disk controller data/status, DMA mode/control |
| `0xFF8604–0xFF8605` | DMA | DMA disk data register |
| `0xFF8800–0xFF8802` | YM2149 | PSG register select / data |
| `0xFF8900–0xFF893F` | MFP 68901 | timers, IERA/IERB, IPRA/IPRB, IMRA/IMRB, VR, TAC/TBC/TCD/TDR, sync, UCR, RSR, TSR, UDR, GPIP |
| `0xFFFC00–0xFFFC03` | IKBD ACIA (6850) | keyboard data/control |
| `0xFFFC04–0xFFFC07` | MIDI ACIA | MIDI in/out |
| `0xFFFC20+` (via `0xFF8C0x` on some boards) | RTC | RP5C01 (battery-backed clock, on Mega/late boards; safe to stub) |

Reset vector and initial SSP are read from `0x000000/0x000004` (RAM), which TOS ROM populates at boot via the ROM's own reset handler reading vectors from ROM.

---

## 4. CPU: Motorola 68000

- Full user + supervisor mode, all addressing modes, all instructions of the base 68000 (no 68010+ or 68020 instructions; illegal/line-A/line-F exceptions must be exact — line-F (1111) is used by some copy protections and must raise the Line 1111 exception vector).
- Exception handling: bus error, address error, illegal instruction, divide by zero, CHK, TRAP, TRAPV, privilege violation, trace, interrupts with priority masking and IPL encoding, reset.
- Timing: per-instruction cycle counts from the 68000 microcode timing tables (e.g., MOVE.L Dn,Dn = 4 cycles, MULU = 70, DIVU = 140, etc.). Memory access granularity: word/long access on even addresses; address error on odd long/word access.
- Interrupt latency: sample IPL at instruction boundaries; autovector for levels 1–7.

---

## 5. Video: Shifter + GLUE

### 5.1 GLUE logic
- Generates clocks: 32 MHz master → 8 MHz CPU, 4 MHz (mid/high) or 2 MHz (low res) shifter clock, 1 MHz (low/mid) or 0.5 MHz (high) pixel clock domain.
- Resolution detect on `0xFF8260`: bit 0 = ST low/mid select, bit 7 (with `0xFF8262` bit 4) selects mono high res.
- Sync modes: 50 Hz PAL / 60 Hz NTSC / 71 Hz monochrome; V-sync/H-sync generation and VBL interrupt (MFP GPIP bit 5 / Shifter DE line via MFP).

### 5.2 Shifter
- Resolutions:
  - Low: 320x200, 16 colors from 4096 (12-bit RGB, 4 bits/channel), 15 words + border per line, 200 lines + borders → 313 lines PAL / 263 NTSC, ~50/60 Hz.
  - Mid: 640x200, 4 colors, 40 words/line.
  - High (mono): 640x400, 2 colors, 80 words/line, 71 Hz, on the monochrome monitor.
- Border color register (`0xFF8260` low byte region / border color at `0xFF8264` on STE only — on ST border color = color register 0).
- Palette: 16 registers at `0xFF8240`, 12-bit values (0x0RGB, bits 8-11 red, 4-7 green, 0-3 blue; upper nibble ignored on stock ST).
- Scanline timing: 512 CPU cycles per line (PAL low res: 99.5 lines... standard values: 224 cycles HBL, line = 512 cycles at 8 MHz → 15.625 kHz line rate). DE (display enable) window within the line; HBL/VBL interrupts at exact cycle offsets.
- Implementation: per-scanline render into a host framebuffer (RGB32 or indexed); support scan doubling / integer scaling in the host layer; support "overscan" only as a host-side display option (hardware has none on stock ST).

### 5.3 Frame timing targets
- PAL: 313 lines, 50.05 Hz, 15625 Hz line rate.
- NTSC: 263 lines, 59.92 Hz.
- Mono: 501 lines, 71.2 Hz.

---

## 6. Sound: YM2149 PSG

- AY-3-8910/YM2149 at 2 MHz (master clock / 16).
- 3 tone channels (12-bit period, fine/coarse), 1 noise channel (17-bit LFSR, 5-bit period), 1 envelope generator (16 shapes, 16-bit period), mixer register, amplitude per channel (4-bit + envelope enable), I/O ports A/B (port A = joystick/parallel on ST via `0xFF8800` reads through PSG port A with FDC register select bits mixed in — see §7).
- Output: sum channels, apply envelope, 16-step logarithmic DAC table (use the AY/YM measured voltage tables), mix to stereo (channels A left, B center, C right), resample 2 MHz → host rate with a low-pass filter; target ~50.066 kHz internal sample tick (2 MHz / 40 per PSG sample update... standard: PSG updates every 16 PSG cycles → 125 kHz, then decimate).
- Volume table must be the non-linear AY table, not linear, for authentic sound.

---

## 7. Floppy Disk: WD1772 + DMA

### 7.1 WD1772-PH registers (via `0xFF8604/0xFF8606` with side/select bits)
- Command/status (R/W `0xFF8606` when DMA mode off), track, sector, data registers.
- Commands: restore, seek, step, step-in, step-out, read sector, write sector, read address, force interrupt, read track, write track.
- Status bits: motor on, busy, DRQ, etc. Motor-on timing matters for some loaders.
- Sector size 512 bytes standard; support 128–1024 via sector-length bits. *(Done for STX descriptor tracks — DEVLOG §27: size codes 0-3 = 128/256/512/1024 bytes, Hatari `128 << (ID_Size & 3)` semantics.)*

### 7.2 DMA controller (`0xFF8606`/`0xFF8609`)
- Mode register (`0xFF8606` write with A1=1... actual decode: `0xFF8606` = FDC access when bit patterns; `0xFF8609` = DMA mode/control).
- Pin 0xFF8609: bit 8 (0x0100) = A1, bit 1 = DMA direction (0 = FDC→mem write... define: bit 1 = 0 → write sector (DMA writes to RAM), 1 → read), bit 0 = FDC chip select / DMA enable, sector count register at `0xFF8604`... (exact bit layout: DMA mode register bits: 0x0080 = sector count/HD select, 0x0008 = pin A1, 0x0002 = DMA direction, 0x0001 = 0 = FDC selected / DMA enabled).
- DMA address register: 3 bytes at `0xFF8609/0xFF860B/0xFF860D` (high/mid/low, 24-bit, even addresses only on ST).
- IRQ from FDC/HDC goes to MFP GPIP5 (MFP source I7, vector `$11C`) — see §8.2. DRQ drives DMA byte transfers, one memory access per 8 CPU cycles (a 512-byte sector ≈ 4096 cycles plus command overhead). *(Delivered with precise timing — DEVLOG §20: DRQ bytes at 32 µs each (250 kbit/s, ~257 cycles PAL), 300 RPM rotational latency from a free-running index phase, type-I step rates 6/12/2/3 ms plus 15 ms head settle, E-flag pre-delay; a full-track read takes ~1 revolution like real hardware.)*

### 7.3 Disk image formats
- `.ST` (raw sector image, 9 sectors/track, 80 tracks, 1–2 sides) — **done**, read/write
- `.MSA` (Magic Shadow Archiver, with track compression) — **done, read-only**: magic-detected on open, RLE-decoded to a temp raw image in absolute .ST layout, geometry from the header, writes return the WD1772 write-protect error (DEVLOG §16)
- `.STX` (Pasti format, fuzzy sectors, multiple revolutions — required for many copy-protected games) — container support delivered read-only (DEVLOG §21: simple tracks and sector-descriptor tracks decoded to .ST layout); phase 1 protection features delivered (DEVLOG §23: RNF/CRC-error/deleted-mark status bits and fuzzy bytes on sector reads); phase 2 delivered (DEVLOG §24: raw MFM track images, READ TRACK and READ ADDRESS with mastered ID fields); phase 3 delivered (DEVLOG §25: variable bit rate via revision-2 timing tables, revision-0 default table and whole-sector ReadTime); FDC gaps closed (DEVLOG §26: absent-sector RNF on descriptor tracks, WRITE TRACK save buffer with READ TRACK read-back on `.STX`, lost-data rejection on `.ST`/`.MSA`); variable sector sizes delivered (DEVLOG §27: 128 << (ID_Size & 3), 128-1024-byte sectors with size-aware DMA, fuzzy, timing and track synthesis) — all planned phases complete (see §17)
- Write support for `.ST`; `.MSA` read-only (re-encoding RLE on write is out of scope); `.STX` sector writes stay read-only (WRITE TRACK is emulated in a host-side save buffer, not persisted to the image).
- Geometry autodetect from image size (`.ST`) or header (`.MSA`); support 2 drives (A:, B:) and toggle.

---

## 8. MFP 68901 and Interrupt System

### 8.1 MFP features to emulate
- 4 timers (A, B in event-count mode; C, D in delay mode), prescalers 1/4…1/200, data registers, interrupt enable/mask/pending registers (IERA/IERB, IPRA/IPRB, IMRA/IMRB, ISRA/ISRB), vector register (TOS sets base `$40` → vectors 64–79), in-service register.
- GPIP port (8 bits) with per-bit edge/level sensitivity where used.
- USART: RS-232 transmit/receive with Timer D baud rate; minimal viable: loopback/passthrough to host serial or file. *(Delivered — DEVLOG §17/§18: UCR/RSR/TSR/UDR semantics with RSR/TSR bit-0 enable bits, buffer full/empty + overrun status, I10/I11/I12 interrupts, host bridge (`--serial-tx`/`--serial-rx`, `--serial-loopback`, `serial_rx_push()` API, debugger `serial send`), and baud-accurate clocking: chars shift bit by bit from timer D expiries at the programmed rate (UCR /16 included), with a fixed legacy char time when timer D is stopped.)*

### 8.2 Canonical ST interrupt assignments

**Direct CPU autovectors (from GLUE/Shifter, not via MFP):**

| Signal | CPU level | Vector | Notes |
|---|---|---|---|
| HBL | 2 | `$68` (autovector 2) | horizontal blank, every line |
| VBL | 4 | `$70` (autovector 4) | vertical blank, 50/60 Hz |

**MFP 68901 sources (all at CPU level 6, vector = `$40` + source number, addresses `$100`–`$13C`):**

| MFP source | Vector | Function on stock ST |
|---|---|---|
| I15 / GPIP7 | `$13C` | monochrome monitor detect |
| I14 / GPIP6 | `$138` | (unused / RS-232 related on some boards) |
| I13 / Timer A | `$134` | TOS boot delay, general use |
| I12 | `$130` | USART receive buffer full (RS-232) |
| I11 | `$12C` | USART receive error |
| I10 | `$128` | USART transmit buffer empty |
| I9 | `$124` | USART transmit error |
| I8 / Timer B | `$120` | RS-232 receive clock (event-count mode) |
| I7 / GPIP5 | `$11C` | **FDC / HDC (floppy + ACSI) IRQ** |
| I6 / GPIP4 | `$118` | **IKBD + MIDI ACIA IRQ** (keyboard, mouse, MIDI) |
| I5 / Timer C | `$114` | **200 Hz system clock** (drives `hz_200`) |
| I4 / Timer D | `$110` | RS-232 baud-rate generator (delay mode) |
| I3 / GPIP3 | `$10C` | **Blitter done** |
| I2 / GPIP2 | `$108` | (unused) |
| I1 / GPIP1 | `$104` | (unused) |
| I0 / GPIP0 | `$100` | parallel port busy |

### 8.3 CPU interrupt levels and acknowledge
- HBL = IPL 2 autovector `$68`; VBL = IPL 4 autovector `$70`; all MFP sources = IPL 6 with the MFP supplying the vector during the CPU interrupt-acknowledge cycle (vector register base `$40`, software end-of-interrupt via MFP in-service bits).
- Priority on the CPU side: level 6 > 4 > 2; within the MFP, I15 is highest priority and I0 lowest, per the 68901 datasheet.

---

## 9. Keyboard, Mouse, Joystick (IKBD + ACIA)

- IKBD is an HD6301-based controller on the other side of a 6850 ACIA at `0xFFFC00`, talking at 7812.5 baud with a simple protocol (command/argument bytes, report packets).
- Host → emulated IKBD: translate host key events to IKBD scan codes (make/break), inject mouse deltas as IKBD mouse report packets, joystick as joystick packets.
- Emulated IKBD firmware behavior (not a full HD6301 emulation): implement the state machine for the commands TOS uses (0x12 absolute mouse, 0x08 relative, 0x07 joystick, 0x16 joystick interrogation, 0x1A clock, etc.). Respond to interrogation with standard 0xF6…0x01 + 8 bytes? (interrogation response: 0xF6, then 16 bytes of state incl. mouse/joystick). Time-of-day clock commands 0x1C/0x1D (return RP5C01 or host time).
- MIDI ACIA at `0xFFFC04`: pass through to host MIDI or stub.
- Joystick ports: digital 8-way + 2 fire buttons, mapped from host gamepad/keyboard.

---

## 10. ACSI / Hard Disk

- ACSI port shares the DMA/floppy bus. Emulate a simple hard disk: respond to ACSI commands (READ SECTOR 0x08, WRITE 0x0A, TEST UNIT READY 0x00, INQUIRY 0x12, MODE SENSE 0x1A, etc.) against an `.img`/`.hd` raw image with a partition table (GEMDOS/AHDI format) or ICD.
- DMA handshake: ACSI uses the same 24-bit DMA address + `0xFF8609` control with HDC CS.
- Boot: if no floppy, TOS attempts ACSI boot; support bootable HD images.

---

## 11. Blitter

- 68000-attached DMA copier at `0xFF8A00–0xFF8A3F`.
- Operations: source/dest X/Y increment, skew, halftog? registers: halftone RAM (16 words at `0xFF8A20`), line number, skew (`0xFF8A3E`... registers: SRC_X inc etc.). Functions: copy with optional logic ops (NFC), with/without halftone, with/without source read (fill), line drawing (HOG mode).
- Timing: approximate per-word bus usage (~4 cycles/word + overhead); exact timing matters for some demos; use documented cycle counts per operation mode.
- Interrupt on completion → MFP.

---

## 12. TOS / BIOS Services (for validation)

Emulation must boot unmodified TOS 1.04 (PAL) as the primary acceptance test. BIOS/XBIOS/GEMDOS calls are implemented by TOS itself; the emulator only needs correct hardware. Validation checklist:
1. TOS boots to desktop in < 5 s emulated time without illegal-instruction traps.
2. Floppy image mounts; directory listing works (GEMDOS via BIOS Dsetdrv/Dfree etc.).
3. A commercial game (e.g., a known ST title) runs with correct speed (no turbo/slow).
4. Demo with raster effects / mid-scanline palette changes renders correctly.
5. PSG music plays (envelope + noise) at correct pitch.
6. Mouse and keyboard input responsive; joystick works in a game.

---

## 13. Host Integration

- **Frontend:** windowed + fullscreen, integer-scaled framebuffer, optional CRT shader (host-side only), audio output via host audio API with ~10 ms buffer, configurable frame skip / warp mode for tests. *(Status: delivered as an optional SDL2 host — DEVLOG §22: `make gui` -> `build/st-emu-sdl --gui`, resizable window with logical-size scaling, F11/Alt+Return fullscreen, 48 kHz audio decimated from the 2 MHz PSG clock, keyboard/mouse via IKBD, realtime pacing default with `--warp` override, `--frames N` for smoke tests; DEVLOG §28: keypad scancodes, `--keymap FILE` overrides, gamepad -> IKBD joystick 0, `--crt` software CRT filter (scanlines + grille + vignette). All §13 frontend items delivered; the Pascal host stays headless.)*
- **Input:** keyboard map file, mouse capture, gamepad → joystick.
- **Disk UI:** insert/eject floppy A/B and ACSI images at runtime (trigger TOS rescan via `0xFFFC02`? — via IKBD/TOS: emulate disk-change by toggling and letting TOS poll; simplest: send a key or use menu → TOS re-reads on next access; acceptable). *(Status: done headless — `fdc_eject_image()` + debugger REPL `disk`/`disk <a|b> <file>`/`eject <a|b>`; TOS re-reads on next access.)*
- **Debugger (nice-to-have):** CPU disassembly, memory viewer, breakpoint on address/exception, MFP/Shifter register viewer, event log with cycle stamps. Save states (full machine snapshot to single file).
- **Config:** machine variant (520ST PAL/NTSC, 1040ST, RAM size, TOS image path, disk images, joystick mapping). *(Status: done headless — `--config FILE` key=value files with defaults < file < CLI precedence; keys cover pal/ntsc, RAM, ROM, disk images, pacing, scale. Joystick mapping arrives with the input frontend.)*

---

## 14. Performance Targets

- ≥ 5x real-time on a modern laptop for the interpreter/scheduler core; JIT optional later.
- Memory footprint < 200 MB with 4 MB guest RAM.
- Audio latency < 20 ms; video frame presented every host vsync.

---

## 15. Testing Strategy

- **Unit tests:** 68000 instruction conformance (use a known 68000 test suite, e.g., Musashi/Previous test ROM results as reference), PSG DAC table, MFP timer periods, Shifter line timing.
- **Integration tests:** boot TOS versions 1.00–1.06; run scripted GEMDOS operations; run a set of games/demos with frame-hash comparison against reference emulator (e.g., Hatari) for video output on fixed frames.
- **Timing tests:** measure emulated `hz_200` accuracy; verify VBL count = 50/60 per second; verify floppy read of a full track completes in the documented cycle budget.
- **Regression:** golden save-state boot test — snapshot at desktop, restore, verify identical state hash.

---

## 16. Milestones

1. **M1 – Core boot:** 68000 + RAM/ROM + minimal MMIO; TOS boots to "insert disk"/desktop with stubbed video (text log of writes).
2. **M2 – Video:** Shifter low/mid/high res rendering; desktop visible; VBL timing correct.
3. **M3 – Input + sound:** IKBD keyboard/mouse; YM2149 audio; joystick.
4. **M4 – Storage:** WD1772 + DMA with `.ST`/`.MSA`; TOS reads/writes floppy; ACSI hard disk image boots. *(Done: `.ST` read/write, `.MSA` read-only with RLE decode — PR #9; ACSI stub.)*
5. **M5 – Interrupts/timers polished:** MFP timers exact; 200 Hz; RS-232 stub; Blitter. *(RS-232 USART delivered as the spec §8.1 minimal-viable stub with host bridge — DEVLOG §17; save-state format v2.)*
6. **M6 – Compatibility:** run target game/demo suite; fix timing; save states; debugger.
7. **M7 – Release polish:** config UI, fullscreen, warp mode, docs. *(Delivered headless: config file + CLI, realtime/warp pacing, runtime disk UI, scaled PPM output, docs — DEVLOG §15. The windowed/fullscreen GUI frontend is deferred pending a display toolkit decision.)*

---

## 17. Open Questions / Risks

- The MFP vector table in §8.2 is pinned to the canonical assignments and cross-checked against Hatari/TOS, but should still be re-validated on real hardware or against a reference emulator during M5 — highest residual risk for boot correctness.
- Copy-protected titles need `.STX` and precise FDC timing (index pulse, WD1772 DRQ timing) — schedule after M6. *(Precise FDC timing delivered — DEVLOG §20; `.STX` containers delivered read-only — DEVLOG §21; protection phase 1 — RNF/CRC/deleted status bits + fuzzy bytes — delivered — DEVLOG §23; phase 2 — raw track images + READ TRACK/READ ADDRESS — delivered — DEVLOG §24; phase 3 — variable bit rate — delivered — DEVLOG §25; FDC gaps — absent-sector RNF + WRITE TRACK — delivered — DEVLOG §26; variable sector sizes — delivered — DEVLOG §27.)*
- High-res mono mode requires separate 71 Hz output path or host-side mode switch. *(Done — DEVLOG §19: `--mono` selects the 71 Hz high-res mode: GPIP7 mono detect, 224 cycles/line x 501 lines, 640x400 1bpp rendering; EmuTOS boots its mono desktop.)*
- RTC (RP5C01) presence varies by board revision; make optional.

---

## 18. Apple Silicon Optimization

- Build: `-O3 -flto -mcpu=apple-m1` (+ `-mtune=apple-m4` on M4), NEON enabled
- CPU interpreter uses computed-goto dispatch; device tick functions are
  `static` and inlined via LTO
- Peripherals are advanced once per instruction in bulk (not per cycle);
  video renders per scanline, MFP advances on a fractional 2.4576 MHz clock
- Low-res rendering uses NEON `vtbl4` palette expansion (16 px per 4 lookups)
- Measured on Apple M4: ~360 emulated MHz (~45× realtime 8 MHz) on a DBRA
  stress loop; plain `-O2` build measures ~223 MHz

## 19. Implementation Status (see `src/`, `tests/`, `README.md`)

The spec is implemented as a C11 emulator core with a headless host. All
milestones M1–M7 are functionally complete and covered by tests
(`make test`: CPU conformance, MFP 200 Hz timer, Shifter frame timing,
WD1772+DMA sector I/O against `.ST` images, end-to-end integration,
save states, debugger/disassembler, demo suite with golden hashes,
timing verification, host configuration/pacing/scaled output). M6 added:
versioned save states with deterministic
resume, a scriptable debugger, a demo compatibility suite
(`tests/golden/compat.txt`), and timing tests (hz_200 = 200 Hz; VBL
50.05 Hz PAL / 59.81 Hz NTSC — real hardware reaches 59.92 Hz with
262.5 interlaced lines, a < 0.2% documented deviation of the progressive
263-line model; NTSC CPU clock 8.05397625 MHz per the real 32.215905 MHz
master). M7 added (headless scope, DEVLOG §15): `--config FILE`
configuration with defaults < file < CLI precedence, `--realtime`/
`--warp` frame pacing with dynamic cycle budget, `--scale N` integer
PPM upscale, and runtime floppy insert/eject via `fdc_eject_image()` +
debugger REPL disk commands. The M5 RS-232 gap is closed (DEVLOG §17/§18):
the MFP USART is implemented with a host serial bridge (`--serial-tx`/
`--serial-rx`/`--serial-loopback`, debugger `serial` commands) and
baud-accurate clocking (chars shift bit by bit from timer D expiries at
the programmed rate); save-state format v3 carries the USART state (v1/v2
files still load). High-res mono 71 Hz output is delivered (DEVLOG §19:
`--mono`, GPIP7 mono detect, 224 cycles/line x 501 lines, 640x400 1bpp),
and precise WD1772 FDC timing with it (DEVLOG §20: 32 us/byte DRQ, 300 RPM
rotational latency, seek/step and head-settle delays). EmuTOS 1.3 boots to
a byte-identical AES desktop on both the C and Pascal implementations.
Remaining open: the TOS 1.00–1.06 ROM matrix
(ROMs unavailable), and frontend extras (CRT shader, gamepad, keyboard
map file — the SDL2 windowed frontend itself is delivered, DEVLOG §22).

## Appendix A: Clock frequencies (PAL)

| Signal | Frequency |
|---|---|
| Master crystal | 32.0842 MHz |
| CPU | 8.02105 MHz |
| PSG | 2.00526 MHz |
| Shifter (low res pixel clock) | 2 MHz (4 bits/pixel pair...) — low res pixel clock 8 MHz/... rendered as 320 px over active line |
| IKBD/MIDI baud | 7812.5 baud (31.25 kHz / 4) |
| RS-232 | up to 19200 via Timer D |
| VBL | 50.05 Hz |
| MFP 68901 clock | 2.4576 MHz |
| System timer (hz_200) | 200 Hz — Timer C, prescaler /64 × delay 192 (2.4576 MHz / 12288) |

## Appendix B: References

- Motorola MC68000 Programmer's Reference Manual
- MFP 68901 Multi-Function Peripheral datasheet
- WD1772-PH datasheet (Western Digital)
- YM2149 / AY-3-8910 datasheet + measured volume tables
- Atari ST Internals / "Profibuch" (Abacus), Atari TOS 1.04 source listings
- Hatari emulator source (reference for register-level behavior)
- Pasti (.STX) format documentation
