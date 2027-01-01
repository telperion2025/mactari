{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_state.pas — save states: memory + file round-trip, deterministic
  re-run after restore, and the spec's golden regression test (snapshot at
  EmuTOS desktop, restore, verify identical state hash).
  Ported from tests/test_state.c.  Run from the pascal/ directory via
  `make -C pascal test` (needs ../build/emutos.img). }
program test_state;

{$mode objfpc}{$H+}
{$Q-} { FNV-1a relies on wrapping QWord multiplication }

uses
  SysUtils, st_types, st_sys, st_machine, st_state;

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

procedure load_rom(m: PMachine; const path: string);
var
  f: File;
  n: Integer;
begin
  Assign(f, path);
  {$I-} Reset(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn('cannot open ', path);
    Halt(1);
  end;
  BlockRead(f, m^.rom[0], ROM_SIZE, n);
  Close(f);
  m^.rom_size := LongWord(n);
  m^.rom_loaded := 1;
  if m^.rom_size > 200000 then m^.rom_base := $E00000
  else m^.rom_base := $FC0000;
end;

{ small hand-assembled program: video fill + VBL counter (no ROM needed).
  Must match load_demo() in tests/test_state.c word for word. }
procedure load_demo(m: PMachine);
var
  prog: array[0..26] of Word;
  handler: array[0..3] of Word;
  i: Integer;
begin
  prog[0] := $46FC; prog[1] := $2000;                    { MOVE.W #$2000,SR }
  prog[2] := $41F9; prog[3] := $0001; prog[4] := $0000;  { LEA $10000,A0 }
  prog[5] := $203C; prog[6] := $AA55; prog[7] := $AA55;  { MOVE.L #$AA55AA55,D0 }
  prog[8] := $7264;                                      { MOVEQ #100,D1 }
  prog[9] := $20C0;                                      { loop: MOVE.L D0,(A0)+ }
  prog[10] := $51C9; prog[11] := $FFFC;                  { DBRA D1,loop }
  prog[12] := $33FC; prog[13] := $0F00; prog[14] := $00FF; prog[15] := $8242;
  prog[16] := $13FC; prog[17] := $01; prog[18] := $00; prog[19] := $00FF; prog[20] := $8201;
  prog[21] := $13FC; prog[22] := $00; prog[23] := $00; prog[24] := $00FF; prog[25] := $8203;
  prog[26] := $60FE;                                     { bra.s * }
  handler[0] := $52B9; handler[1] := $0000; handler[2] := $3000; handler[3] := $4E73;
  for i := 0 to 26 do
    bus_write16(m, $1000 + LongWord(i) * 2, prog[i]);
  for i := 0 to 3 do
    bus_write16(m, $2000 + LongWord(i) * 2, handler[i]);
  bus_write32(m, $00, $8000);
  bus_write32(m, $04, $1000);
  bus_write32(m, $70, $2000);
end;

procedure test_small_roundtrip;
var
  m, fresh: PMachine;
  need: SizeInt;
  buf: PByte;
  h1, h2, f1, f2, h_before: QWord;
  c2: LongWord;
  i: Integer;
  saved0: Byte;
begin
  m := machine_create(1, 1024 * 1024);
  load_demo(m);
  machine_reset(m);
  for i := 1 to 3 do machine_run_frame(m);
  machine_run(m, 1024);

  need := machine_state_size(m);
  Check(need > 1000000, 'state size > 1MB');
  GetMem(buf, need);
  Check(machine_state_write(m, buf, need) = 0, 'state write');
  Check(machine_state_write(m, buf, need - 1) = -1, 'state write too-small cap');

  h1 := machine_state_hash(m);
  f1 := machine_fb_hash(m);
  Check(h1 <> 0, 'h1 nonzero');

  for i := 1 to 2 do machine_run_frame(m);
  h2 := machine_state_hash(m);
  f2 := machine_fb_hash(m);
  c2 := bus_read32(m, $3000);
  Check(h2 <> h1, 'state changes when running on');

  Check(machine_state_read(m, buf, need) = 0, 'state read');
  Check(machine_state_hash(m) = h1, 'hash restored to h1');
  Check(machine_fb_hash(m) = f1, 'fb restored to f1');
  Check(bus_read32(m, $3000) = 3, 'VBL counter back at 3');

  for i := 1 to 2 do machine_run_frame(m);
  Check(machine_state_hash(m) = h2, 'deterministic re-run state');
  Check(machine_fb_hash(m) = f2, 'deterministic re-run fb');
  Check(bus_read32(m, $3000) = c2, 'deterministic re-run counter');

  Check(machine_save_state(m, '/tmp/test_state_small_pas.stst') = 0, 'save file');
  fresh := machine_create(1, 1024 * 1024);
  Check(machine_load_state(fresh, '/tmp/test_state_small_pas.stst') = 0, 'load file');
  Check(machine_state_hash(fresh) = h2, 'fresh machine hash h2');
  Check(machine_fb_hash(fresh) = f2, 'fresh machine fb f2');
  Check(fresh^.cpu.m = fresh, 'back-pointers re-linked');
  machine_run_frame(fresh);
  machine_run_frame(m);
  Check(machine_state_hash(fresh) = machine_state_hash(m), 'fresh runs identically');
  machine_destroy(fresh);

  h_before := machine_state_hash(m);
  saved0 := buf[0];
  buf[0] := Ord('X');
  Check(machine_state_read(m, buf, need) = -1, 'bad magic rejected');
  buf[0] := saved0;
  Check(machine_state_read(m, buf, need - 1) = -1, 'truncated rejected');
  Check(machine_state_hash(m) = h_before, 'failed load leaves machine untouched');

  FreeMem(buf);
  machine_destroy(m);
  WriteLn('small round-trip ok (state ', need, ' bytes)');
end;

procedure test_emutos_desktop_golden;
var
  m, fresh: PMachine;
  base: LongWord;
  fb_desktop, h1, f1, h2, f2: QWord;
  i: Integer;
begin
  m := machine_create(1, 1024 * 1024);
  load_rom(m, '../build/emutos.img');
  machine_reset(m);
  for i := 1 to 1500 do machine_run_frame(m);

  base := bus_read32(m, $44e) and $FFFFFF;
  Check(base = $0F8000, 'desktop video base');
  fb_desktop := machine_fb_hash(m);
  Check(fb_desktop <> 0, 'desktop fb nonzero');

  Check(machine_save_state(m, '/tmp/test_state_desktop_pas.stst') = 0, 'save desktop');
  h1 := machine_state_hash(m);
  f1 := machine_fb_hash(m);
  Check(f1 = fb_desktop, 'fb hash matches');

  for i := 1 to 60 do machine_run_frame(m);
  h2 := machine_state_hash(m);
  f2 := machine_fb_hash(m);
  Check(h2 <> h1, 'state advances');

  Check(machine_load_state(m, '/tmp/test_state_desktop_pas.stst') = 0, 'load desktop');
  Check(machine_state_hash(m) = h1, 'desktop state restored');
  Check(machine_fb_hash(m) = f1, 'desktop fb restored');

  for i := 1 to 60 do machine_run_frame(m);
  Check(machine_state_hash(m) = h2, 'desktop re-run state');
  Check(machine_fb_hash(m) = f2, 'desktop re-run fb');

  fresh := machine_create(1, 1024 * 1024);
  Check(machine_load_state(fresh, '/tmp/test_state_desktop_pas.stst') = 0, 'fresh load desktop');
  Check(machine_state_hash(fresh) = h1, 'fresh desktop state');
  Check(machine_fb_hash(fresh) = f1, 'fresh desktop fb');
  machine_destroy(fresh);

  WriteLn('emutos desktop golden ok: state=', IntToHex(h1, 16),
    ' fb=', IntToHex(f1, 16), ' (f1500), +60f state=', IntToHex(h2, 16),
    ' fb=', IntToHex(f2, 16));
  machine_destroy(m);
end;

begin
  test_small_roundtrip;
  test_emutos_desktop_golden;
  if failures = 0 then WriteLn('test_state: ALL PASS');
  if failures <> 0 then Halt(1);
end.
