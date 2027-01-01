{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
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

  { Test 7: MOVEM.L push/pop round-trip (predecrement mask is reversed:
    bit15=D0..bit0=A7; postincrement mask is normal: bit0=D0..bit15=A7) }
  m := mk;
  load(m, $1000, [$203C, $1111, $1111, $223C, $2222, $2222,
                  $207C, $AAAA, $0000, $227C, $BBBB, $0000,
                  $48E7, $C0C0, $4CDF, $0C0C], 16);
  boot(m, $2000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check(m^.cpu.d[2] = $11111111, 't7 d2');
  Check(m^.cpu.d[3] = $22222222, 't7 d3');
  Check(m^.cpu.a[2] = $AAAA0000, 't7 a2');
  Check(m^.cpu.a[3] = $BBBB0000, 't7 a3');
  Check(m^.cpu.ssp = $2000, 't7 ssp balanced');
  machine_destroy(m);

  { Test 8: LSR.W memory sets X — the lsr+addx idiom EmuTOS's text blit
    (vdi_tblit.S plane_loop) uses to pick per-plane logic-op stubs.
    Regression: missing glyphs when X was left stale by memory shifts. }
  m := mk;
  load(m, $1000, [$303C, $0001, $41F9, $0000, $2000, $30BC, $000F,
                  $E2D0, $40C1, $D140, $E2D0, $40C2, $D140,
                  $33C0, $0000, $2002, $4E75], 17);
  boot(m, $8000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check((m^.cpu.d[1] and SR_X) <> 0, 't8 lsr mem X');
  Check((m^.cpu.d[1] and SR_C) <> 0, 't8 lsr mem C');
  Check((m^.cpu.d[2] and SR_X) <> 0, 't8 lsr mem X 2');
  Check(m^.cpu.d[0] = 7, 't8 addx chain');
  Check(bus_read16(m, $2000) = 3, 't8 mem shifted');
  Check(bus_read16(m, $2002) = 7, 't8 stored');
  machine_destroy(m);

  { Test 9: register shifts set X; rotates preserve it }
  m := mk;
  load(m, $1000, [$303C, $8000, $E348, $E358, $40C1,
                  $303C, $0003, $E240, $40C2, $4E75], 10);
  boot(m, $8000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check(m^.cpu.d[0] = 1, 't9 d0');
  Check((m^.cpu.d[1] and SR_X) <> 0, 't9 rol preserves X');
  Check((m^.cpu.d[1] and SR_C) = 0, 't9 rol C');
  Check((m^.cpu.d[2] and SR_X) <> 0, 't9 asr X');
  Check((m^.cpu.d[2] and SR_C) <> 0, 't9 asr C');
  machine_destroy(m);

  { Test 10: DIVU/DIVS with absolute-long operands, 32-bit dividends,
    overflow and divide-by-zero (vector 5) }
  m := mk;
  load(m, $1000, [$203C, $0000, $0100, $80F9, $0000, $2000,
                  $23C0, $0000, $2002, $203C, $0000, $8000,
                  $81F9, $0000, $2010, $23C0, $0000, $2006,
                  $203C, $0001, $0000, $81F9, $0000, $2010,
                  $40C1, $23C0, $0000, $200A, $4E75], 29);
  bus_write16(m, $2000, 16);
  bus_write16(m, $2010, 2);
  boot(m, $8000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check(bus_read32(m, $2002) = $00000010, 't10 divu 256/16');
  Check(bus_read32(m, $2006) = $00004000, 't10 divs 32-bit dividend');
  Check(bus_read32(m, $200A) = $00010000, 't10 divs overflow unchanged');
  Check((m^.cpu.d[1] and SR_V) <> 0, 't10 divs overflow V');
  machine_destroy(m);

  { divide by zero raises vector 5 }
  m := mk;
  load(m, $1000, [$203C, $0000, $000A, $80F9, $0000, $2000, $4E75], 7);
  load(m, $3000, [$7055, $4E75], 2);
  bus_write32(m, $14, $3000); { vector 5 }
  bus_write16(m, $2000, 0);
  boot(m, $8000, $1000);
  m68k_step(@m^.cpu);
  m68k_step(@m^.cpu); { DIVU -> exception }
  Check(m^.cpu.pc = $3000, 't10 div0 vector');
  m68k_step(@m^.cpu);
  Check((m^.cpu.d[0] and $FF) = $55, 't10 div0 handler');
  machine_destroy(m);

  { Test 11: MOVEA does not affect flags (regression: EmuTOS AES queue
    read/write selector branched on Z across a MOVEA) }
  m := mk;
  load(m, $1000, [$7001, $303C, $FFFF, $3040, $40C1, $2008,
                  $23C0, $0000, $2000, $7000, $2040, $40C2, $4E75], 13);
  boot(m, $8000, $1000);
  for i := 1 to 20 do m68k_step(@m^.cpu);
  Check(bus_read32(m, $2000) = $FFFFFFFF, 't11 movea.w sign-extends');
  Check((m^.cpu.d[1] and SR_N) <> 0, 't11 N preserved');
  Check((m^.cpu.d[1] and SR_Z) = 0, 't11 Z preserved');
  Check((m^.cpu.d[2] and SR_Z) <> 0, 't11 movea.l Z preserved');
  Check((m^.cpu.d[2] and SR_N) = 0, 't11 movea.l N preserved');
  machine_destroy(m);

  { Test 12: CHK.W uses the real 68000 encoding (base $4180, bits 8-6=110;
    verified against Musashi). Regression: the decoder masked $4100
    (68020+ CHK.L), so real CHK.W opcodes executed as NEGX.L. }
  m := mk;
  load(m, $1000, [$7005, $720A, $4181, $4E75], 4);
  boot(m, $8000, $1000);
  for i := 1 to 10 do m68k_step(@m^.cpu);
  Check(m^.cpu.d[0] = 5, 't12 chk d0 unchanged');
  Check(m^.cpu.d[1] = 10, 't12 chk d1 unchanged (old bug: NEGX.L D1)');
  machine_destroy(m);

  { out of range (D0 > D1) raises vector 6 }
  m := mk;
  load(m, $1000, [$7014, $720A, $4181, $4E75], 4);
  load(m, $3000, [$7055, $4E75], 2);
  bus_write32(m, $18, $3000); { vector 6 }
  boot(m, $8000, $1000);
  m68k_step(@m^.cpu);
  m68k_step(@m^.cpu);
  m68k_step(@m^.cpu); { CHK -> exception }
  Check(m^.cpu.pc = $3000, 't12 chk out-of-range vector 6');
  m68k_step(@m^.cpu);
  Check((m^.cpu.d[0] and $FF) = $55, 't12 chk handler ran');
  machine_destroy(m);

  { negative D0 also raises vector 6 }
  m := mk;
  load(m, $1000, [$70FF, $720A, $4181, $4E75], 4);
  load(m, $3000, [$7055, $4E75], 2);
  bus_write32(m, $18, $3000);
  boot(m, $8000, $1000);
  m68k_step(@m^.cpu);
  m68k_step(@m^.cpu);
  m68k_step(@m^.cpu);
  Check(m^.cpu.pc = $3000, 't12 chk negative vector 6');
  machine_destroy(m);

  { Test 13: brief-format indexed EA (d8,An,Xn) sign-extends the 8-bit
    displacement. Regression: the displacement byte was widened unsigned
    (SmallInt(Byte(...)) instead of SmallInt(ShortInt(Byte(...)))), so
    -66 became +190 and every indexed access with displacement >= $80 hit
    the wrong address. Found by C-vs-Pascal EmuTOS desktop lockstep:
    move.b $BE(a6,d0.w),d0 read a different byte on each implementation. }
  m := mk;
  load(m, $1000, [$207C, $0000, $2000, $7000, $1030, $00BE, $4E75], 7);
  bus_write8(m, $2000 - 66, $5A);   { byte at A0-66 (correct target) }
  bus_write8(m, $2000 + 190, $A5);  { byte at A0+190 (unsigned bug target) }
  boot(m, $8000, $1000);
  for i := 1 to 10 do m68k_step(@m^.cpu);
  Check((m^.cpu.d[0] and $FF) = $5A, 't13 indexed d8 sign-extended');
  machine_destroy(m);

  { PC-indexed form (d8,PC,Xn) sign-extends too }
  m := mk;
  load(m, $1000, [$7000, $103B, $00BE, $4E75], 4);
  { PC base = address of the extension word = $1004; target $1004-66 }
  bus_write8(m, $1004 - 66, $3C);
  bus_write8(m, $1004 + 190, $C3);
  boot(m, $8000, $1000);
  for i := 1 to 10 do m68k_step(@m^.cpu);
  Check((m^.cpu.d[0] and $FF) = $3C, 't13 pc-indexed d8 sign-extended');
  machine_destroy(m);

  if failures = 0 then WriteLn('test_m68k: ALL PASS');
  if failures <> 0 then Halt(1);
end.
