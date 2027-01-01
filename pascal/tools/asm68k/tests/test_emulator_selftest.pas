{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_emulator_selftest.pas — assemble examples/selftest.s with the Pascal
  asm68k, run it on the Pascal emulator, verify the instruction self-test.
  Ported from test_emulator_selftest.c.
  Usage: test_emulator_selftest [path-to-selftest.bin] }
program test_emulator_selftest;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine;

const
  NUM_CHECKS = 37;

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
  f: File;
  n: Integer;
  path: string;
  checks, errs: LongWord;
begin
  if ParamCount >= 1 then path := ParamStr(1)
  else path := 'build/selftest.bin';
  m := machine_create(1, 1024 * 1024);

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
  Check(n > $1000, 'size');

  machine_reset(m);
  Check(m^.cpu.pc = $1000, 'pc');
  Check(m^.cpu.ssp = $8000, 'ssp');

  machine_run(m, 100000);

  checks := bus_read32(m, $3000);
  errs := bus_read32(m, $3004);
  WriteLn('checks=' + IntToStr(checks) + ' errors=' + IntToStr(errs) +
    ' pc=' + IntToHex(m^.cpu.pc, 6));
  Check(checks = NUM_CHECKS, 'checks=37');
  Check(errs = 0, 'errors=0');
  Check(m^.cpu.halted = 0, 'not halted');
  Check((m^.cpu.pc >= $1000) and (m^.cpu.pc < $2000), 'pc in spin');

  machine_destroy(m);
  if failures = 0 then WriteLn('test_emulator_selftest: ALL PASS');
  if failures <> 0 then Halt(1);
end.
