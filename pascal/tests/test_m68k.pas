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

  { Test 6: CMP/ADDI must not consume the X flag (EmuTOS boot loop regression) }
  m := mk;
  load(m, $1000, [$207C, $0000, $0200, $303C, $FFFF, $0640, $0001,
                  $B1FC, $0000, $0200, $40C0, $7200, $0641, $0000, $40C2, $4E75], 16);
  boot(m, $8000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check((m^.cpu.d[0] and $04) <> 0, 't6 cmpa Z with X=1');
  Check((m^.cpu.d[2] and $04) <> 0, 't6 addi Z with X=1');
  machine_destroy(m);

  { Test 7: MOVEM.L round-trips. Mask convention is the same for both directions
    (bit 0 = D0 .. bit 7 = D7, bit 8 = A0 .. bit 15 = A7); only predecrement
    reverses the memory order. }
  m := mk;
  load(m, $1000, [$203C, $1111, $1111, $223C, $2222, $2222,
                  $207C, $AAAA, $0000, $227C, $BBBB, $0000,
                  $48E7, $C0C0, $4CDF, $0C0C,
                  $2C7C, $0000, $3000, $48D6, $0C0C, $4CDE, $3030], 23);
  boot(m, $2000, $1000);
  for i := 1 to 30 do m68k_step(@m^.cpu);
  Check(m^.cpu.d[2] = $11111111, 't7 d2');
  Check(m^.cpu.d[3] = $22222222, 't7 d3');
  Check(m^.cpu.a[2] = $AAAA0000, 't7 a2');
  Check(m^.cpu.a[3] = $BBBB0000, 't7 a3');
  Check(m^.cpu.ssp = $2000, 't7 ssp balanced');
  Check(m^.cpu.d[4] = $11111111, 't7 d4');
  Check(m^.cpu.d[5] = $22222222, 't7 d5');
  Check(m^.cpu.a[4] = $AAAA0000, 't7 a4');
  Check(m^.cpu.a[5] = $BBBB0000, 't7 a5');
  machine_destroy(m);

  { Test 8: TRAP from user mode pushes the frame on the SSP (not USP), and
    RTE back to user mode restores A7 from USP. }
  m := mk;
  load(m, $1000, [$027C, $DFFF,          { ANDI.W #$DFFF,SR -> user mode }
                  $2E7C, $0000, $6000,   { MOVE.L #$6000,A7 -> USP }
                  $4E41,                 { TRAP #1 }
                  $23CF, $0000, $4008,   { MOVE.L A7,$4008 }
                  $4E75], 10);           { RTS }
  load(m, $2000, [$23CF, $0000, $4000,   { MOVE.L A7,$4000 (SSP) }
                  $4E68,                 { MOVE USP,A0 }
                  $23C8, $0000, $4004,   { MOVE.L A0,$4004 }
                  $4E73], 8);            { RTE }
  bus_write32(m, 33 * 4, $2000);
  boot(m, $8000, $1000);
  for i := 1 to 12 do m68k_step(@m^.cpu);
  Check(bus_read32(m, $4000) = $7FFA, 't8 frame on SSP');
  Check(bus_read32(m, $4004) = $6000, 't8 USP intact in handler');
  Check(bus_read32(m, $4008) = $6000, 't8 A7=USP after RTE');
  Check((m^.cpu.sr and $2000) = 0, 't8 back in user mode');
  Check(m^.cpu.usp = $6000, 't8 usp');
  machine_destroy(m);

  { Test 9: MULS/MULU/DIVU with non-Dn EA must not decode as AND/OR;
    ABCD/SBCD require bits 7-6 = 00 (else MULS Dn,Dn -> ABCD);
    LINK/UNLK are not privileged on the 68000. }
  m := mk;
  load(m, $1000, [$303C, $0008,          { MOVE.W #8,D0 }
                  $343C, $0009,          { MOVE.W #9,D2 }
                  $C5C0,                 { MULS.W D0,D2 -> 72 }
                  $23C2, $0000, $4000,   { MOVE.L D2,$4000 }
                  $303C, $FFF6,          { MOVE.W #-10,D0 }
                  $C1F9, $0000, $4010,   { MULS.W ($4010).l,D0 -> -30 }
                  $23C0, $0000, $4004,   { MOVE.L D0,$4004 }
                  $303C, $0040,          { MOVE.W #$40,D0 }
                  $323C, $0003,          { MOVE.W #3,D1 }
                  $80C1,                 { DIVU.W D1,D0 -> 0x00010015 }
                  $23C0, $0000, $4008,   { MOVE.L D0,$4008 }
                  $027C, $DFFF,          { ANDI.W #$DFFF,SR -> user }
                  $4E56, $FFF0,          { LINK A6,#-16 }
                  $4E58,                 { UNLK A6 }
                  $4E75], 30);           { RTS }
  bus_write16(m, $4010, 3);
  boot(m, $8000, $1000);
  for i := 1 to 16 do m68k_step(@m^.cpu);
  Check(bus_read32(m, $4000) = 72, 't9 muls dn');
  Check(Int32(bus_read32(m, $4004)) = -30, 't9 muls abs');
  Check(bus_read32(m, $4008) = $00010015, 't9 divu');
  Check((m^.cpu.sr and $2000) = 0, 't9 link user-mode');
  machine_destroy(m);

  if failures = 0 then WriteLn('test_m68k: ALL PASS');
  if failures <> 0 then Halt(1);
end.
