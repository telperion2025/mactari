{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ st_shifter.pas — Shifter + GLUE video.  Ported from src/shifter.c.
  The C NEON path is intentionally omitted: the Pascal port uses the scalar
  renderer everywhere (portable baseline). }
unit st_shifter;

{$mode objfpc}{$H+}

interface

uses
  st_types, st_sys;

const
  CYCLES_PER_LINE = 512;
  { mono high-res video mode (mirrors include/shifter.h): 224 cycles per
    line, 501 lines per frame (~71.5 Hz at the PAL clock), visible lines
    34..433 = 400 rows of 640x1bpp }
  MONO_CYCLES_PER_LINE = 224;
  MONO_LINES = 501;
  MONO_VIS_TOP = 34;
  MONO_VIS_LINES = 400;

procedure shifter_reset(m: PMachine);
procedure shifter_write(m: PMachine; a: LongWord; v: Word);
function  shifter_read(m: PMachine; a: LongWord): Word;
procedure shifter_tick(m: PMachine);
procedure shifter_advance(m: PMachine; cycles: QWord);
function  shifter_lines(m: PMachine): Integer;
function  shifter_frame_cycles(m: PMachine): LongWord;
procedure shifter_render_line(m: PMachine);

implementation

function lines_for(m: PMachine): Integer;
begin
  if m^.shifter.mono <> 0 then Result := MONO_LINES
  else if m^.machine_pal <> 0 then Result := 313
  else Result := 263;
end;

function cycles_per_line(m: PMachine): Integer;
begin
  if m^.shifter.mono <> 0 then Result := MONO_CYCLES_PER_LINE
  else Result := CYCLES_PER_LINE;
end;

function shifter_lines(m: PMachine): Integer;
begin
  Result := lines_for(m);
end;

function shifter_frame_cycles(m: PMachine): LongWord;
begin
  Result := LongWord(lines_for(m)) * LongWord(cycles_per_line(m));
end;

procedure shifter_reset(m: PMachine);
var
  s: PShifter;
  i: Integer;
begin
  s := @m^.shifter;
  FillChar(s^, SizeOf(s^), 0);
  s^.resolution := 0;
  s^.base := $10000;
  s^.line := 0;
  s^.cycle_in_line := 0;
  s^.frame := 0;
  s^.mono := m^.machine_mono;  { mono monitor attached -> 71 Hz high-res mode }
  for i := 0 to 15 do
    s^.palette[i] := 0;
end;

function shifter_read(m: PMachine; a: LongWord): Word;
var
  s: PShifter;
begin
  s := @m^.shifter;
  if (a >= $FF8240) and (a < $FF8260) then
    Exit(s^.palette[(a - $FF8240) div 2] and $FFF);
  if a = $FF8260 then Exit(s^.resolution);
  if a = $FF8262 then Exit(s^.sync);
  if a = $FF8264 then Exit(0);
  if a = $FF8266 then Exit(0);
  if a = $FF8201 then Exit(Byte(s^.base shr 16));
  if a = $FF8203 then Exit(Byte(s^.base shr 8));
  if a = $FF8205 then Exit(Byte(s^.base));
  Result := $FFFF;
end;

procedure shifter_write(m: PMachine; a: LongWord; v: Word);
var
  s: PShifter;
begin
  s := @m^.shifter;
  if (a >= $FF8240) and (a < $FF8260) then
  begin
    s^.palette[(a - $FF8240) div 2] := v and $FFF;
    Exit;
  end;
  if a = $FF8260 then
  begin
    if s^.mono <> 0 then s^.resolution := v and 3
    else s^.resolution := v and 1;
    Exit;
  end;
  if a = $FF8262 then begin s^.sync := v and $FF; Exit; end;
  if a = $FF8201 then begin s^.base := (s^.base and $00FFFF) or (LongWord(v and $FF) shl 16); Exit; end;
  if a = $FF8203 then begin s^.base := (s^.base and $FF00FF) or (LongWord(v and $FF) shl 8); Exit; end;
  if a = $FF8205 then begin s^.base := (s^.base and $FFFF00) or (v and $FF); Exit; end;
end;

procedure rgb12(c: Word; p: PByte);
begin
  p[0] := Byte(((c shr 8) and $F) * 17);
  p[1] := Byte(((c shr 4) and $F) * 17);
  p[2] := Byte((c and $F) * 17);
  p[3] := 255;
end;

procedure shifter_render_line(m: PMachine);
var
  s: PShifter;
  line, vis_top, vis_lines, row, x, wordidx, shift, ci, width, y, sub, r, bit, on: Integer;
  addr: LongWord;
  w: Word;
  c: array[0..3] of Byte;
begin
  s := @m^.shifter;
  line := s^.line;
  if s^.mono <> 0 then
  begin
    { high-res mono 640x400: visible lines 34..433 map to fb rows 0..399,
      80 bytes per line, 1 bit per pixel (bit set = black ink on white
      paper).  Border lines are outside the fb. }
    if (line < MONO_VIS_TOP) or (line >= MONO_VIS_TOP + MONO_VIS_LINES) then Exit;
    row := line - MONO_VIS_TOP;
    addr := s^.base + LongWord(row) * 80;
    for x := 0 to 639 do
    begin
      wordidx := x div 16;
      bit := 15 - (x mod 16);
      w := bus_read16(m, addr + LongWord(wordidx) * 2);
      on := (w shr bit) and 1;
      if on <> 0 then begin c[0] := 0; c[1] := 0; c[2] := 0; end
      else begin c[0] := 255; c[1] := 255; c[2] := 255; end;
      c[3] := 255;
      Move(c[0], s^.fb[(row * FB_WIDTH + x) * 4], 4);
    end;
    Exit;
  end;
  if m^.machine_pal <> 0 then vis_top := 63 else vis_top := 47;
  vis_lines := 200;
  if (line < vis_top) or (line >= vis_top + vis_lines) then
  begin
    rgb12(s^.palette[0], @c[0]);
    if s^.resolution = 2 then width := 640
    else if s^.resolution = 1 then width := 640
    else width := 320;
    y := line;
    if (y < 0) or (y >= FB_HEIGHT) then Exit;
    if width > FB_WIDTH then width := FB_WIDTH;
    for x := 0 to width - 1 do
      Move(c[0], s^.fb[(y * FB_WIDTH + x) * 4], 4);
    Exit;
  end;
  row := line - vis_top;
  if row >= FB_HEIGHT then Exit;
  if s^.resolution = 0 then
  begin
    { low res 320x200x16: 4 pixels per word }
    addr := s^.base + LongWord(row) * 160;
    for x := 0 to 319 do
    begin
      wordidx := x div 4;
      shift := 12 - 4 * (x mod 4);
      w := bus_read16(m, addr + LongWord(wordidx) * 2);
      ci := (w shr shift) and $F;
      rgb12(s^.palette[ci], @c[0]);
      Move(c[0], s^.fb[(row * FB_WIDTH + x) * 4], 4);
    end;
    rgb12(s^.palette[0], @c[0]);
    for x := 320 to FB_WIDTH - 1 do
      Move(c[0], s^.fb[(row * FB_WIDTH + x) * 4], 4);
  end
  else if s^.resolution = 1 then
  begin
    { mid res 640x200x4 }
    addr := s^.base + LongWord(row) * 160;
    for x := 0 to 639 do
    begin
      wordidx := x div 8;
      shift := 14 - 2 * (x mod 8);
      w := bus_read16(m, addr + LongWord(wordidx) * 2);
      ci := (w shr shift) and 3;
      rgb12(s^.palette[ci], @c[0]);
      Move(c[0], s^.fb[(row * FB_WIDTH + x) * 4], 4);
    end;
  end
  else
  begin
    { high res mono 640x400: render 2 lines per row }
    for sub := 0 to 1 do
    begin
      r := row * 2 + sub;
      if r >= FB_HEIGHT then Break;
      addr := s^.base + LongWord(r) * 80;
      for x := 0 to 639 do
      begin
        wordidx := x div 16;
        bit := 15 - (x mod 16);
        w := bus_read16(m, addr + LongWord(wordidx) * 2);
        on := (w shr bit) and 1;
        if on <> 0 then
        begin
          c[0] := 255; c[1] := 255; c[2] := 255; c[3] := 255;
        end
        else
        begin
          c[0] := 0; c[1] := 0; c[2] := 0; c[3] := 255;
        end;
        Move(c[0], s^.fb[(r * FB_WIDTH + x) * 4], 4);
      end;
    end;
  end;
end;

procedure shifter_line_end(m: PMachine);
var
  s: PShifter;
begin
  s := @m^.shifter;
  shifter_render_line(m);
  Inc(s^.line);
  if s^.line >= lines_for(m) then
  begin
    s^.line := 0;
    Inc(s^.frame);
    s^.vbl_pending := 1;
    machine_update_ipl(m);
    if Assigned(m^.frame_done) then
      m^.frame_done(m);
  end;
end;

procedure shifter_tick(m: PMachine);
begin
  shifter_advance(m, 1);
end;

procedure shifter_advance(m: PMachine; cycles: QWord);
var
  s: PShifter;
  to_line_end: Integer;
begin
  s := @m^.shifter;
  while cycles > 0 do
  begin
    to_line_end := cycles_per_line(m) - s^.cycle_in_line;
    if QWord(to_line_end) > cycles then
    begin
      Inc(s^.cycle_in_line, Integer(cycles));
      cycles := 0;
      Break;
    end;
    Dec(cycles, QWord(to_line_end));
    s^.cycle_in_line := 0;
    shifter_line_end(m);
  end;
end;

end.
