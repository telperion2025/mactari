{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_link.pas — assemble mod_main.s + mod_video.s with the Pascal asm68k,
  link with the Pascal ld68k, run on the Pascal emulator.  Ported from test_link.c.
  Usage: test_link [dir-with-linked_demo.bin/prg] }
program test_link;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine;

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

procedure check_pixel(m: PMachine; row, col, r, g, b: Integer; const what: string);
var
  p: PByte;
begin
  p := @m^.shifter.fb[(row * FB_WIDTH + col) * 4];
  if (p[0] <> r) or (p[1] <> g) or (p[2] <> b) then
  begin
    WriteLn('FAIL pixel ' + what);
    Inc(failures);
  end;
end;

var
  dir, path: string;
  f: File;
  hdr: array[0..27] of Byte;
  n: Integer;
  tsize: LongWord;
  m: PMachine;
  msg: LongWord;
  i: Integer;
begin
  if ParamCount >= 1 then dir := ParamStr(1) else dir := 'build';
  if (Length(dir) > 0) and (dir[Length(dir)] <> '/') then dir := dir + '/';

  { PRG header sanity }
  Assign(f, dir + 'linked_demo.prg');
  {$I-} Reset(f, 1); {$I+}
  if IOResult = 0 then
  begin
    BlockRead(f, hdr[0], 28, n);
    Close(f);
    Check(n = 28, 'prg hdr read');
    Check((hdr[0] = $60) and (hdr[1] = $1A), 'prg magic');
    tsize := (LongWord(hdr[2]) shl 24) or (LongWord(hdr[3]) shl 16) or
             (LongWord(hdr[4]) shl 8) or hdr[5];
    Check(tsize > 0, 'prg text size');
    WriteLn('prg: text=' + IntToStr(tsize) + ' data=' +
      IntToStr((LongWord(hdr[6]) shl 24) or (LongWord(hdr[7]) shl 16) or (LongWord(hdr[8]) shl 8) or hdr[9]) +
      ' bss=' + IntToStr((LongWord(hdr[10]) shl 24) or (LongWord(hdr[11]) shl 16) or (LongWord(hdr[12]) shl 8) or hdr[13]) +
      ' flags=' + IntToHex((hdr[22] shl 8) or hdr[23], 4));
    Check(((hdr[22] shl 8) or hdr[23]) = $0001, 'reloc table present');
  end
  else
    Check(False, 'open linked_demo.prg');

  m := machine_create(1, 1024 * 1024);
  Assign(f, dir + 'linked_demo.bin');
  {$I-} Reset(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn(StdErr, 'cannot open ' + dir + 'linked_demo.bin');
    Halt(1);
  end;
  BlockRead(f, m^.ram^, m^.ram_size, n);
  Close(f);
  WriteLn('loaded ' + IntToStr(n) + ' bytes of linked code');
  Check(n > $100, 'linked size');

  machine_reset(m);
  Check(m^.cpu.ssp = $8000, 'ssp');
  Check(m^.cpu.pc = $100, 'pc=$100');

  for i := 1 to 3 do machine_run_frame(m);

  Check(bus_read32(m, $10000) = $11111111, 'fill row0');
  Check(bus_read32(m, $10000 + 24 * 160) = $11111111, 'fill row24');
  Check(bus_read32(m, $10000 + 25 * 160) = 0, 'row25');

  Check(m^.shifter.palette[0] = $000F, 'pal0');
  Check(m^.shifter.palette[1] = $0F00, 'pal1');
  Check(m^.shifter.base = $10000, 'vbase');

  msg := bus_read32(m, $4000);
  WriteLn('msg at $' + IntToHex(msg, 6));
  Check((msg <> 0) and (msg >= $100), 'msg ptr');
  Check(bus_read8(m, msg) = Ord('O'), 'msg[0]');
  Check(bus_read8(m, msg + 1) = Ord('K'), 'msg[1]');
  Check(bus_read8(m, msg + 2) = 0, 'msg[2]');

  check_pixel(m, 10, 100, 255, 0, 0, 'filled row');
  check_pixel(m, 70, 100, 0, 0, 255, 'unfilled row');

  Check((m^.cpu.pc >= $100) and (m^.cpu.pc < $200), 'pc in mod_main');
  Check(m^.cpu.halted = 0, 'not halted');

  WriteLn('pc=' + IntToHex(m^.cpu.pc, 6));
  machine_destroy(m);
  if failures = 0 then WriteLn('test_link: ALL PASS');
  if failures <> 0 then Halt(1);
end.
