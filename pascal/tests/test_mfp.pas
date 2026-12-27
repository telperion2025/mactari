{ test_mfp.pas — MFP timer C 200 Hz test.  Ported from tests/test_mfp.c }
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
begin
  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $4E73); { RTE }
  bus_write16(m, $1002, $4E75); { RTS }
  bus_write32(m, $114, $1000);  { vector 69 (Timer C) }
  machine_reset(m);

  mfp_write(m, $FF8900 + MFP_TCDCR, $50);
  mfp_write(m, $FF8900 + MFP_TCDR, 192);
  mfp_write(m, $FF8900 + MFP_IERB, $04);
  mfp_write(m, $FF8900 + MFP_IMRB, $04);

  machine_run(m, 802105);
  Check(m^.cycles >= 802105, 'cycles');
  Check((mfp_read(m, $FF8900 + MFP_VR) and $F0) = $40, 'VR');
  { GPIP idle: bit7=1, bit0=0 selects a color monitor in EmuTOS monitor detect }
  Check((mfp_read(m, $FFFA00 + MFP_GPIP) and $81) = $80, 'gpip color');
  machine_destroy(m);

  if failures = 0 then WriteLn('test_mfp: ALL PASS');
  if failures <> 0 then Halt(1);
end.
