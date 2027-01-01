{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_emulator_vbl.pas — run asm68k-assembled vbl_count.bin on the Pascal
  emulator; verify VBL interrupts.  Ported from test_emulator_vbl.c.
  Usage: test_emulator_vbl [path-to-vbl_count.bin] }
program test_emulator_vbl;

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

var
  m: PMachine;
  f: File;
  n: Integer;
  path: string;
  i: Integer;
  vbl_count: LongWord;
begin
  if ParamCount >= 1 then path := ParamStr(1)
  else path := 'build/vbl_count.bin';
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
  Check(n = $2006, 'size 0x2006');

  machine_reset(m);
  Check(m^.cpu.pc = $1000, 'pc');
  Check(m^.cpu.ssp = $8000, 'ssp');

  for i := 1 to 3 do machine_run_frame(m);
  machine_run(m, 4096);

  Check(frames = 3, 'frames=3');
  vbl_count := bus_read32(m, $3000);
  WriteLn('vbl_count=' + IntToStr(vbl_count) + ' frames=' + IntToStr(frames) +
    ' pc=' + IntToHex(m^.cpu.pc, 6) + ' ssp=' + IntToHex(m^.cpu.ssp, 6) +
    ' sr=' + IntToHex(m^.cpu.sr, 4) + ' stopped=' + IntToStr(m^.cpu.stopped));
  Check(vbl_count = 3, 'vbl_count=3');
  Check(m^.cpu.ssp = $8000, 'ssp balanced');
  Check((m^.cpu.pc >= $1000) and (m^.cpu.pc < $1006), 'pc in spin loop');
  Check(m^.cpu.halted = 0, 'not halted');

  machine_destroy(m);
  if failures = 0 then WriteLn('test_emulator_vbl: ALL PASS');
  if failures <> 0 then Halt(1);
end.
