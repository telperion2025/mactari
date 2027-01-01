{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_mfp.pas — MFP timer C 200 Hz interrupt test.  Ported from tests/test_mfp.c }
program test_mfp;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_mfp;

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

var
  m: PMachine;
  prog: array[0..2] of Word = ($46FC, $2300, $60FE);
  { handler at 0x2000: addq.l #1,$800 ; move.b #$DF,$FFFA11 (ISRB EOI) ; rte }
  hnd: array[0..15] of Byte = (
    $52, $B9, $00, $00, $08, $00,
    $13, $FC, $00, $DF, $00, $FF, $FA, $11,
    $4E, $73
  );
  i: Integer;
  count: LongWord;
begin
  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);       { reset SSP }
  bus_write32(m, 4, $1000);       { reset PC }
  bus_write32(m, $114, $2000);    { vector 0x45 (Timer C) -> handler }

  { main program at 0x1000: move.w #$2300,sr (IPL 3); bra.s * }
  for i := 0 to 2 do
    bus_write16(m, $1000 + i * 2, prog[i]);
  for i := 0 to 15 do
    bus_write8(m, $2000 + i, hnd[i]);
  machine_reset(m);

  mfp_write(m, MFP_BASE + MFP_VR, $48);     { vector base 0x40, software EOI }
  mfp_write(m, MFP_BASE + MFP_TCDCR, $50);  { Timer C prescale /64 }
  mfp_write(m, MFP_BASE + MFP_TCDR, 192);   { 2.4576 MHz / 64 / 192 = 200 Hz }
  mfp_write(m, MFP_BASE + MFP_IERB, $20);   { enable I5 (bit 5) }
  mfp_write(m, MFP_BASE + MFP_IMRB, $20);   { unmask I5 }

  machine_run(m, 802105); { ~0.1 s at 8.02105 MHz -> ~20 Timer C interrupts }

  count := bus_read32(m, $800);
  Check((count >= 15) and (count <= 25), 'interrupt count');
  Check((mfp_read(m, MFP_BASE + MFP_VR) and $F0) = $40, 'VR');
  { EOI cleared the in-service bit for I5 }
  Check((mfp_read(m, MFP_BASE + MFP_ISRB) and $20) = 0, 'ISRB EOI');
  if failures = 0 then
    WriteLn('test_mfp: ALL PASS (', count, ' timer C interrupts)');
  machine_destroy(m);
  if failures <> 0 then Halt(1);
end.
