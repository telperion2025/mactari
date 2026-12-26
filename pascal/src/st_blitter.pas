{ st_blitter.pas — Atari ST blitter (functional model).  Ported from src/blitter.c. }
unit st_blitter;

{$mode objfpc}{$H+}

interface

uses
  st_types, st_sys, st_mfp;

procedure blitter_reset(m: PMachine);
procedure blitter_write(m: PMachine; a: LongWord; v: Word);
function  blitter_read(m: PMachine; a: LongWord): Word;
procedure blitter_tick(m: PMachine);
procedure blitter_advance(m: PMachine; cpu_cycles: QWord);
procedure blitter_start(m: PMachine);

implementation

procedure blitter_reset(m: PMachine);
var
  b: PBlitter;
begin
  b := @m^.blitter;
  FillChar(b^, SizeOf(b^), 0);
  b^.busy := 0;
end;

function blitter_read(m: PMachine; a: LongWord): Word;
var
  b: PBlitter;
  idx: Integer;
begin
  b := @m^.blitter;
  idx := (a - $FF8A00) div 2;
  if (idx >= 16) and (idx < 32) then Exit(b^.halftone[idx - 16]);
  if idx < 32 then Exit(b^.reg[idx]);
  Result := $FFFF;
end;

procedure blitter_write(m: PMachine; a: LongWord; v: Word);
var
  b: PBlitter;
  idx: Integer;
begin
  b := @m^.blitter;
  idx := (a - $FF8A00) div 2;
  if (idx >= 16) and (idx < 32) then
  begin
    b^.halftone[idx - 16] := v;
    Exit;
  end;
  if idx < 32 then
  begin
    b^.reg[idx] := v;
    if idx = 31 then
      blitter_start(m);
  end;
end;

procedure blitter_start(m: PMachine);
var
  b: PBlitter;
  xcount, ycount, words, i: Integer;
  src, dst: LongWord;
  w: Word;
begin
  b := @m^.blitter;
  if b^.reg[27] <> 0 then xcount := b^.reg[27] else xcount := 64;
  if b^.reg[28] <> 0 then ycount := b^.reg[28] else ycount := 1;
  b^.cycles_left := LongWord(xcount * ycount * 4 + 64);
  b^.busy := 1;
  b^.done_cycle := m^.cycles + b^.cycles_left;
  src := (LongWord(b^.reg[17]) shl 16) or b^.reg[18];
  dst := (LongWord(b^.reg[23]) shl 16) or b^.reg[24];
  words := xcount * ycount;
  for i := 0 to words - 1 do
  begin
    w := bus_read16(m, (src + LongWord(i) * 2) and $FFFFFF);
    bus_write16(m, (dst + LongWord(i) * 2) and $FFFFFF, w);
  end;
end;

procedure blitter_advance(m: PMachine; cpu_cycles: QWord);
begin
  blitter_tick(m);
end;

procedure blitter_tick(m: PMachine);
var
  b: PBlitter;
begin
  b := @m^.blitter;
  if (b^.busy <> 0) and (m^.cycles >= b^.done_cycle) then
  begin
    b^.busy := 0;
    mfp_set_gpip(m, 3, 1);
  end;
end;

end.
