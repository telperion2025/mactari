{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_emulator.pas — run the asm68k-assembled vbl_demo.bin on the Pascal
  Atari ST emulator and verify machine state.  Ported from test_emulator.c.
  Usage: test_emulator [path-to-vbl_demo.bin] }
program test_emulator;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine;

var
  failures: Integer = 0;
  frames: Integer = 0;

procedure Check(cond: Boolean; const what: string);
begin
  if not cond then
  begin
    WriteLn('FAIL: ' + what);
    Inc(failures);
  end;
end;

procedure on_frame(m: PMachine);
begin
  Inc(frames);
end;

procedure check_pixel(m: PMachine; row, col, r, g, b: Integer; const what: string);
var
  p: PByte;
begin
  p := @m^.shifter.fb[(row * FB_WIDTH + col) * 4];
  if (p[0] <> r) or (p[1] <> g) or (p[2] <> b) then
  begin
    WriteLn('FAIL pixel ' + what + ' (' + IntToStr(row) + ',' + IntToStr(col) + '): got ' +
      IntToHex(p[0], 2) + IntToHex(p[1], 2) + IntToHex(p[2], 2) + ', expected ' +
      IntToHex(r, 2) + IntToHex(g, 2) + IntToHex(b, 2));
    Inc(failures);
  end;
end;

var
  m: PMachine;
  f: File;
  n: Integer;
  path: string;
  i: Integer;
begin
  if ParamCount >= 1 then path := ParamStr(1)
  else path := 'build/vbl_demo.bin';
  m := machine_create(1, 1024 * 1024);
  m^.frame_done := @on_frame;

  Assign(f, path);
  {$I-} Reset(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn(StdErr, 'cannot open ' + path);
    Halt(1);
  end;
  BlockRead(f, m^.ram^, m^.ram_size, n);
  Close(f);
  WriteLn('loaded ' + IntToStr(n) + ' bytes of assembled code');
  Check(n = $1040, 'size 0x1040');

  machine_reset(m);
  Check(m^.cpu.pc = $1000, 'pc');
  Check(m^.cpu.ssp = $8000, 'ssp');

  for i := 1 to 3 do machine_run_frame(m);
  Check(frames = 3, 'frames=3');

  Check(bus_read32(m, $10000) = $11111111, 'row0');
  Check(bus_read32(m, $10000 + 24 * 160) = $11111111, 'row24');
  Check(bus_read32(m, $10000 + 25 * 160) = 0, 'row25');

  Check(m^.shifter.base = $10000, 'vbase');
  Check(m^.shifter.palette[0] = $000F, 'pal0');
  Check(m^.shifter.palette[1] = $0F00, 'pal1');

  check_pixel(m, 10, 100, 255, 0, 0, 'filled row 10');
  check_pixel(m, 24, 100, 255, 0, 0, 'filled row 24');
  check_pixel(m, 25, 100, 0, 0, 255, 'unfilled row 25');
  check_pixel(m, 70, 100, 0, 0, 255, 'unfilled row 70');
  check_pixel(m, 70, 400, 0, 0, 255, 'right border');
  check_pixel(m, 300, 100, 0, 0, 255, 'bottom border 300');
  check_pixel(m, 250, 100, 0, 0, 0, 'never-rendered 250');

  Check((m^.cpu.pc >= $1000) and (m^.cpu.pc < $1040), 'pc in range');
  Check(m^.cpu.halted = 0, 'not halted');

  WriteLn('pc=' + IntToHex(m^.cpu.pc, 6) + ' frames=' + IntToStr(frames));
  machine_destroy(m);
  if failures = 0 then WriteLn('test_emulator: ALL PASS');
  if failures <> 0 then Halt(1);
end.
