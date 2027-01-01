{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_compat.pas — M6 compatibility suite: hand-assembled demo programs
  plus the EmuTOS desktop, verified against the golden hashes in
  ../tests/golden/compat.txt (shared with the C suite tests/test_compat.c;
  both must produce identical values).

  Scenarios: bounce.f1..f10 (per-frame framebuffer hashes), sound.audio /
  sound.samples (PSG audio stream), keys.buf (IKBD echo buffer after
  scripted key input), emutos.f1500 (EmuTOS desktop framebuffer hash).

  Usage (from the pascal/ directory):
    ./tests/test_compat              compare against ../tests/golden/compat.txt
    ./tests/test_compat --generate   rewrite the golden file

  Ported from tests/test_compat.c. }
program test_compat;

{$mode objfpc}{$H+}
{$Q-} { FNV-1a relies on wrapping QWord multiplication }

uses
  SysUtils, st_types, st_sys, st_machine, st_state, st_ikbd;

const
  FNV_OFF   = QWord($cbf29ce484222325);
  FNV_PRIME = QWord($100000001b3);
  GOLDEN_PATH = '../tests/golden/compat.txt';

var
  failures: Integer = 0;
  results: array[0..63] of string;
  nresults: Integer = 0;
  audio_hash: QWord;
  audio_count: LongInt;

procedure Check(cond: Boolean; const what: string);
begin
  if not cond then
  begin
    WriteLn('FAIL: ' + what);
    Inc(failures);
  end;
end;

procedure emit(const s: string);
begin
  results[nresults] := s;
  Inc(nresults);
end;

procedure emit_hash(const key: string; h: QWord);
begin
  emit(key + ' ' + IntToHex(h, 16));
end;

procedure load_bin(m: PMachine; const path: string);
var
  f: File;
  n: Integer;
begin
  Assign(f, path);
  {$I-} Reset(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn('FAIL: cannot open ', path);
    Inc(failures);
    Exit;
  end;
  BlockRead(f, m^.ram^, Integer(m^.ram_size), n);
  Close(f);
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
    WriteLn('FAIL: cannot open ', path);
    Inc(failures);
    Exit;
  end;
  BlockRead(f, m^.rom[0], ROM_SIZE, n);
  Close(f);
  m^.rom_size := LongWord(n);
  m^.rom_loaded := 1;
  if m^.rom_size > 200000 then m^.rom_base := $E00000
  else m^.rom_base := $FC0000;
end;

{ ---- scenario: bouncing ball, per-frame framebuffer hashes ---- }
procedure run_bounce;
var
  m: PMachine;
  i: Integer;
begin
  m := machine_create(1, 1024 * 1024);
  load_bin(m, '../tests/demos/bounce.bin');
  machine_reset(m);
  for i := 1 to 10 do
  begin
    machine_run_frame(m);
    emit_hash('bounce.f' + IntToStr(i), machine_fb_hash(m));
  end;
  machine_destroy(m);
end;

{ ---- scenario: PSG audio stream hash ---- }
procedure on_audio(m: PMachine; buf: PInt16; n: Integer);
var
  i: Integer;
  v: Word;
begin
  for i := 0 to n - 1 do
  begin
    v := Word(buf[i]);
    audio_hash := (audio_hash xor (v and $FF)) * FNV_PRIME;
    audio_hash := (audio_hash xor (v shr 8)) * FNV_PRIME;
  end;
  Inc(audio_count, n);
end;

procedure run_sound;
var
  m: PMachine;
  i: Integer;
begin
  m := machine_create(1, 1024 * 1024);
  load_bin(m, '../tests/demos/sound.bin');
  machine_reset(m);
  audio_hash := FNV_OFF;
  audio_count := 0;
  m^.audio_samples := @on_audio;
  for i := 0 to 19 do machine_run_frame(m);
  emit_hash('sound.audio', audio_hash);
  emit('sound.samples ' + IntToStr(audio_count));
  Check(audio_count > 0, 'audio samples captured');
  machine_destroy(m);
end;

{ ---- scenario: IKBD keyboard echo with scripted input ---- }
procedure run_keys;
const
  CODES: array[0..3] of Byte = (30, 48, 158, 32);
var
  m: PMachine;
  i: Integer;
  hex: string;
begin
  m := machine_create(1, 1024 * 1024);
  load_bin(m, '../tests/demos/keys.bin');
  machine_reset(m);
  machine_run_frame(m);
  machine_run_frame(m);           { reach the polling loop }
  for i := 0 to 3 do ikbd_key(m, CODES[i], 1);
  machine_run_frame(m);
  machine_run_frame(m);           { deliver + store all four }
  hex := '';
  for i := 0 to 15 do
  begin
    if i > 0 then hex := hex + ' ';
    hex := hex + IntToHex(bus_read8(m, $4000 + LongWord(i)), 2);
  end;
  emit('keys.buf ' + hex);
  for i := 0 to 3 do
    Check(bus_read8(m, $4000 + LongWord(i)) = CODES[i],
      'keys byte ' + IntToStr(i));
  machine_destroy(m);
end;

{ ---- scenario: EmuTOS desktop golden (real software anchor) ---- }
procedure run_emutos;
var
  m: PMachine;
  i: Integer;
begin
  m := machine_create(1, 1024 * 1024);
  load_rom(m, '../build/emutos.img');
  machine_reset(m);
  for i := 0 to 1499 do machine_run_frame(m);
  emit_hash('emutos.f1500', machine_fb_hash(m));
  machine_destroy(m);
end;

{ ---- golden file ---- }
procedure split_line(const line: string; out key, val: string);
var
  p, l: Integer;
begin
  p := Pos(' ', line);
  if p = 0 then
  begin
    key := line;
    val := '';
    Exit;
  end;
  key := Copy(line, 1, p - 1);
  val := Copy(line, p + 1, MaxInt);
  l := Length(val);
  while (l > 0) and (val[l] in [' ', #9, #13, #10]) do
  begin
    SetLength(val, l - 1);
    Dec(l);
  end;
end;

function golden_compare: Boolean;
var
  f: TextFile;
  line, key, val, rkey, rval: string;
  n, i, found: Integer;
begin
  Assign(f, GOLDEN_PATH);
  {$I-} Reset(f); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn('FAIL: cannot open ', GOLDEN_PATH, ' (run with --generate)');
    golden_compare := False;
    Exit;
  end;
  n := 0;
  while not Eof(f) do
  begin
    ReadLn(f, line);
    if line = '' then Continue;
    split_line(line, key, val);
    found := 0;
    for i := 0 to nresults - 1 do
    begin
      split_line(results[i], rkey, rval);
      if rkey = key then
      begin
        found := 1;
        if rval <> val then
        begin
          WriteLn('FAIL golden ', key, ': got [', rval, '], expected [', val, ']');
          Inc(failures);
        end;
        Break;
      end;
    end;
    if found = 0 then
    begin
      WriteLn('FAIL golden ', key, ': scenario did not run');
      Inc(failures);
    end;
    Inc(n);
  end;
  Close(f);
  if n <> nresults then
  begin
    WriteLn('FAIL golden entry count: file has ', n,
      ', scenarios produced ', nresults);
    Inc(failures);
  end;
  golden_compare := failures = 0;
end;

function golden_write: Boolean;
var
  f: TextFile;
  i: Integer;
begin
  Assign(f, GOLDEN_PATH);
  {$I-} Rewrite(f); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn('FAIL: cannot write ', GOLDEN_PATH);
    golden_write := False;
    Exit;
  end;
  for i := 0 to nresults - 1 do WriteLn(f, results[i]);
  Close(f);
  WriteLn('wrote ', nresults, ' golden entries to ', GOLDEN_PATH);
  golden_write := True;
end;

begin
  run_bounce;
  run_sound;
  run_keys;
  run_emutos;
  if (ParamCount > 0) and (ParamStr(1) = '--generate') then
  begin
    if not golden_write then Halt(1);
    Exit;
  end;
  if not golden_compare then Halt(1);
  if failures = 0 then WriteLn('test_compat: ALL PASS (', nresults, ' golden entries)');
  if failures <> 0 then Halt(1);
end.
