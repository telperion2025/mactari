{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_timing.pas — M6 timing verification (spec section 15):
  hz_200 accuracy (MFP Timer C /64 x 192 = 200 Hz) over 10 emulated
  seconds on PAL and NTSC; VBL rate (PAL 50.05 Hz, NTSC 59.81 Hz at the
  NTSC CPU clock 8.05397625 MHz; the spec's 59.92 Hz uses 262.5
  interlaced lines, a < 0.2% documented deviation); floppy full-track
  read (9 sectors): precise FDC timing (DEVLOG section 20) — 32 us/byte
  transfer floor plus rotational latency, so a sequential full-track
  read takes ~1 revolution (200 ms at 300 RPM) like real hardware).

  Ported from tests/test_timing.c.  Run from the pascal/ directory. }
program test_timing;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_mfp, st_fdc;

var
  failures: Integer = 0;

procedure Check(cond: Boolean; const what: string);
begin
  if not cond then
  begin
    WriteLn('FAIL: ' + what);
    Inc(failures);
  end;
end;

function cpu_hz(m: PMachine): Double;
begin
  if m^.machine_pal <> 0 then cpu_hz := CPU_HZ_PAL
  else cpu_hz := CPU_HZ_NTSC;
end;

{ ---- 1. hz_200 (MFP Timer C) ---- }
procedure run_hz200(pal: Integer);
var
  m: PMachine;
  prog: array[0..2] of Word;
  hnd: array[0..15] of Byte;
  i: Integer;
  count: LongWord;
begin
  m := machine_create(pal, 512 * 1024);
  bus_write32(m, 0, $8000);       { reset SSP }
  bus_write32(m, 4, $1000);       { reset PC }
  bus_write32(m, $114, $2000);    { vector 0x45 (Timer C) -> handler }

  { main at 0x1000: move.w #$2300,sr (IPL 3); bra.s * }
  prog[0] := $46FC; prog[1] := $2300; prog[2] := $60FE;
  for i := 0 to 2 do bus_write16(m, $1000 + LongWord(i) * 2, prog[i]);

  { handler at 0x2000: addq.l #1,$800 ; move.b #$DF,$FFFA11 (ISRB EOI) ; rte }
  hnd[0] := $52; hnd[1] := $B9; hnd[2] := $00; hnd[3] := $00; hnd[4] := $08; hnd[5] := $00;
  hnd[6] := $13; hnd[7] := $FC; hnd[8] := $00; hnd[9] := $DF; hnd[10] := $00; hnd[11] := $FF;
  hnd[12] := $FA; hnd[13] := $11; hnd[14] := $4E; hnd[15] := $73;
  for i := 0 to 15 do bus_write8(m, $2000 + LongWord(i), hnd[i]);
  machine_reset(m);

  mfp_write(m, MFP_BASE + MFP_VR, $48);     { vector base 0x40, software EOI }
  mfp_write(m, MFP_BASE + MFP_TCDCR, $50);  { Timer C prescale /64 }
  mfp_write(m, MFP_BASE + MFP_TCDR, 192);   { 2.4576 MHz / 64 / 192 = 200 Hz }
  mfp_write(m, MFP_BASE + MFP_IERB, $20);   { enable I5 (bit 5) }
  mfp_write(m, MFP_BASE + MFP_IMRB, $20);   { unmask I5 }

  machine_run(m, QWord(trunc(cpu_hz(m) * 10.0))); { 10 emulated seconds }
  count := bus_read32(m, $800);
  if pal <> 0 then
    WriteLn('hz_200 PAL : ', count, ' Timer C interrupts in 10 s (expect 2000)')
  else
    WriteLn('hz_200 NTSC: ', count, ' Timer C interrupts in 10 s (expect 2000)');
  Check((count >= 1998) and (count <= 2002), 'hz_200 count');
  machine_destroy(m);
end;

{ ---- 2. VBL rate ---- }
procedure run_vbl(pal: Integer);
var
  m: PMachine;
  prog: array[0..2] of Word;
  hnd: array[0..7] of Byte;
  i: Integer;
  frame_cycles: LongWord;
  rate: Double;
  count, expect: LongWord;
begin
  m := machine_create(pal, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write32(m, $70, $2000);     { level-4 autovector (VBL) -> handler }

  { main at 0x1000: move.w #$2000,sr (IPL 0); bra.s * }
  prog[0] := $46FC; prog[1] := $2000; prog[2] := $60FE;
  for i := 0 to 2 do bus_write16(m, $1000 + LongWord(i) * 2, prog[i]);

  { handler at 0x2000: addq.l #1,$800 ; rte }
  hnd[0] := $52; hnd[1] := $B9; hnd[2] := $00; hnd[3] := $00;
  hnd[4] := $08; hnd[5] := $00; hnd[6] := $4E; hnd[7] := $73;
  for i := 0 to 7 do bus_write8(m, $2000 + LongWord(i), hnd[i]);
  machine_reset(m);

  frame_cycles := machine_frame_cycles(m);
  rate := cpu_hz(m) / frame_cycles;
  if pal <> 0 then
    WriteLn('VBL PAL : ', frame_cycles, ' cycles/frame -> ', rate:0:3, ' Hz')
  else
    WriteLn('VBL NTSC: ', frame_cycles, ' cycles/frame -> ', rate:0:3, ' Hz');
  if pal <> 0 then
  begin
    Check(frame_cycles = 160256, 'PAL frame cycles');       { 313 x 512 }
    Check((rate > 50.04) and (rate < 50.06), 'PAL VBL rate'); { spec: 50.05 Hz }
  end
  else
  begin
    Check(frame_cycles = 134656, 'NTSC frame cycles');      { 263 x 512 }
    Check((rate > 59.70) and (rate < 59.95), 'NTSC VBL rate'); { 59.81; spec 59.92 = 262.5 interlaced }
  end;

  machine_run(m, QWord(trunc(cpu_hz(m) * 10.0)));
  count := bus_read32(m, $800);
  expect := LongWord(trunc(rate * 10.0 + 0.5));
  if pal <> 0 then
    WriteLn('VBL PAL : ', count, ' interrupts in 10 s (expect ~', expect, ')')
  else
    WriteLn('VBL NTSC: ', count, ' interrupts in 10 s (expect ~', expect, ')');
  Check((count + 2 >= expect) and (count <= expect + 2), 'VBL count');
  machine_destroy(m);
end;

{ ---- 3. floppy full-track read cycle budget ---- }
procedure run_floppy_track;
var
  path: string;
  f: File;
  sector: array[0..511] of Byte;
  zero: array[0..511] of Byte;
  i: LongInt;
  a: LongWord;
  m: PMachine;
  fd: PFdc;
  t0, total, guard: QWord;
  s: Integer;
begin
  { 720KB .ST image; track 0 side 0 sectors 1..9 filled with 0xA5 }
  path := '/tmp/test_timing_pascal.st';
  FillChar(sector[0], 512, $A5);
  FillChar(zero[0], 512, 0);
  Assign(f, path);
  Rewrite(f, 1);
  for i := 0 to (80 * 1 * 9) - 1 do
  begin
    if i < 9 then BlockWrite(f, sector[0], 512)
    else BlockWrite(f, zero[0], 512);
  end;
  Close(f);

  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  { NOP sled 0x1000..0x1FFFF: 4-cycle instructions so the FDC's
    32 us/byte model (~257 cycles) is met exactly (max 1 byte per
    instruction) }
  a := $1000;
  while a < $20000 do
  begin
    bus_write16(m, a, $4E71);
    Inc(a, 2);
  end;
  machine_reset(m);
  Check(fdc_open_image(m, 0, path) = 0, 'open image');
  fd := @m^.fdc;

  { DMA buffer at $40000 (above the sled): high/mid/low = 04/00/00 }
  fdc_write(m, $FF8609, $04);           { dma addr high }
  fdc_write(m, $FF860B, $00);           { dma addr mid }
  fdc_write(m, $FF860D, $00);           { dma addr low }
  fdc_write(m, $FF8606, $82); fdc_write(m, $FF8604, 0); { track 0 }

  t0 := m^.cycles;
  for s := 1 to 9 do
  begin
    fdc_write(m, $FF8606, $84); fdc_write(m, $FF8604, Word(s));  { sector }
    fdc_write(m, $FF8606, $80); fdc_write(m, $FF8604, $80);       { READ SECTOR }
    guard := m^.cycles + 3000000; { up to 1 rev latency + transfer }
    while ((fd^.status and $01) <> 0) and (m^.cycles < guard) do
      machine_run(m, 128);
    Check((fd^.status and $01) = 0, 'sector completed');
  end;
  total := m^.cycles - t0;
  { precise timing (DEVLOG section 20): 9 sectors x 512 bytes at
    32 us/byte (257 cycles) = 1,184,256 cycles of transfer alone, plus
    rotational latency — a sequential full-track read takes ~1
    revolution (1,604,210 cycles at 300 RPM), like real hardware }
  WriteLn('floppy full track (9 sectors): ', total,
    ' cycles (32us/byte floor 1184256, ~1 rev = 1604210)');
  Check(total >= QWord(1184256), 'not faster than the 32 us/byte model');
  Check(total <= QWord(20000000), 'upper bound: worst case ~9 revolutions');

  { all 4608 bytes landed contiguously at $40000 }
  Check(bus_read8(m, $40000) = $A5, 'byte0');
  Check(bus_read8(m, $40000 + 4607) = $A5, 'byte4607');

  machine_destroy(m);
  DeleteFile(path);
end;

begin
  run_hz200(1);
  run_hz200(0);
  run_vbl(1);
  run_vbl(0);
  run_floppy_track;
  if failures = 0 then WriteLn('test_timing: ALL PASS');
  if failures <> 0 then Halt(1);
end.
