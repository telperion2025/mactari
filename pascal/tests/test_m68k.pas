{ test_m68k.pas — 68000 core unit tests.  Ported from tests/test_m68k.c }
program test_m68k;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_m68k;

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

function mk: PMachine;
begin
  Result := machine_create(1, 1024 * 1024);
end;

procedure load(m: PMachine; at: LongWord; const code: array of Word; nwords: Integer);
var
  i: Integer;
begin
  for i := 0 to nwords - 1 do
    bus_write16(m, at + LongWord(i) * 2, code[i]);
end;

procedure boot(m: PMachine; ssp, pc: LongWord);
begin
  bus_write32(m, 0, ssp);
  bus_write32(m, 4, pc);
  machine_reset(m);
end;

var
  m: PMachine;
  i: Integer;
begin
  { Test 1: MOVEQ/ADD/SUBQ/MOVE.L/RTS }
  m := mk;
  load(m, $1000, [$702A, $7201, $D240, $5341, $23C1, $0000, $1000, $4E75], 8);
  boot(m, $8000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check(m^.cpu.d[0] = 42, 't1 d0');
  Check(m^.cpu.d[1] = 42, 't1 d1');
  Check(bus_read32(m, $1000) = 42, 't1 mem');
  machine_destroy(m);

  { Test 2: CMP/BEQ branch skip }
  m := mk;
  load(m, $1000, [$7005, $0C00, $0005, $6700, $0004, $7601, $7802, $4E75], 8);
  boot(m, $8000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check(m^.cpu.d[3] = 0, 't2 d3');
  Check(m^.cpu.d[4] = 2, 't2 d4');
  machine_destroy(m);

  { Test 3: MULU }
  m := mk;
  load(m, $1000, [$7C07, $7005, $C0C6, $4E75], 4);
  boot(m, $8000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check(m^.cpu.d[0] = 35, 't3 mulu');
  machine_destroy(m);

  { Test 4: ILLEGAL raises exception vector 4 }
  m := mk;
  load(m, $1000, [$4AFC, $4E75], 2);
  load(m, $2000, [$70AA, $4E75], 2);
  bus_write32(m, $10, $2000);
  boot(m, $8000, $1000);
  m68k_step(@m^.cpu);
  Check(m^.cpu.pc = $2000, 't4 pc');
  m68k_step(@m^.cpu);
  Check(m^.cpu.pc = $2002, 't4 pc2');
  Check((m^.cpu.d[0] and $FF) = $AA, 't4 d0');
  machine_destroy(m);

  { Test 5: memory predecrement/postincrement }
  m := mk;
  load(m, $1000, [$303C, $0063, $41F9, $0000, $2000, $3080, $3610, $4E75], 7);
  boot(m, $8000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check(bus_read16(m, $2000) = 99, 't5 mem');
  Check(m^.cpu.d[3] = 99, 't5 d3');
  machine_destroy(m);

  if failures = 0 then WriteLn('test_m68k: ALL PASS');
  if failures <> 0 then Halt(1);
end.
