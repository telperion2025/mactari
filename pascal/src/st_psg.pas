{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ st_psg.pas — YM2149 PSG.  Ported from src/psg.c. }
unit st_psg;

{$mode objfpc}{$H+}

interface

uses
  st_types, st_sys;

procedure psg_reset(m: PMachine);
procedure psg_write(m: PMachine; a: LongWord; v: Byte);
function  psg_read(m: PMachine; a: LongWord): Byte;
procedure psg_tick(m: PMachine);
procedure psg_advance(m: PMachine; cpu_cycles: QWord);
procedure psg_set_envelope_shape(m: PMachine; shape: Integer);

implementation

uses
  st_fdc;

const
  ay_vol: array[0..15] of LongInt = (
    0, 248, 348, 474, 648, 890, 1218, 1678, 2298, 3160, 4352, 5984, 8192, 11264, 15472, 21280
  );

procedure psg_reset(m: PMachine);
var
  p: PPsg;
begin
  p := @m^.psg;
  FillChar(p^, SizeOf(p^), 0);
  p^.noise_lfsr := $1FFFF;
  p^.out_n := 0;
end;

procedure psg_write(m: PMachine; a: LongWord; v: Byte);
var
  p: PPsg;
  r: Integer;
begin
  p := @m^.psg;
  if a = $FF8800 then begin p^.selected := v and 15; Exit; end;
  if a = $FF8802 then
  begin
    r := p^.selected;
    p^.reg[r] := v;
    if r = 13 then
      psg_set_envelope_shape(m, v and 15);
    if r = 14 then
      fdc_set_porta(m, v); { port A: floppy drive/side select }
    Exit;
  end;
end;

function psg_read(m: PMachine; a: LongWord): Byte;
var
  p: PPsg;
  r: Integer;
begin
  p := @m^.psg;
  if a = $FF8800 then Exit(Byte(p^.selected));
  if (a = $FF8801) or (a = $FF8802) then
  begin
    r := p^.selected;
    if r = 14 then
      Exit($F0 or (p^.reg[14] and $0F));
    if r = 15 then
      Exit(p^.reg[15]);
    Exit(p^.reg[r]);
  end;
  Result := $FF;
end;

procedure psg_set_envelope_shape(m: PMachine; shape: Integer);
var
  p: PPsg;
begin
  p := @m^.psg;
  p^.env_shape := shape and 15;
  p^.env_pos := 0;
  p^.env_holding := 0;
  if ((shape and 4) <> 0) and ((shape and 8) = 0) then p^.env_dir := -1
  else p^.env_dir := 1;
  p^.env_cnt := 0;
end;

function env_level(p: PPsg): Integer;
var
  s, hold, alt, attack, cont, pos, lvl: Integer;
begin
  s := p^.env_shape;
  hold := s and 1; alt := s and 2; attack := s and 4; cont := s and 8;
  pos := p^.env_pos;
  if cont = 0 then
  begin
    if attack <> 0 then lvl := pos else lvl := 15 - pos;
    if pos >= 16 then lvl := 0;
    Exit(lvl);
  end;
  if hold = 0 then
  begin
    if attack <> 0 then lvl := pos else lvl := 15 - pos;
    if pos >= 16 then
    begin
      if alt <> 0 then
      begin
        p^.env_holding := 1; p^.env_pos := 0; p^.env_dir := -p^.env_dir;
        if attack <> 0 then
        begin
          if p^.env_dir > 0 then Exit(15) else Exit(0);
        end
        else Exit(0);
      end
      else
      begin
        lvl := 0;
        p^.env_holding := 1;
        Exit(0);
      end;
    end;
    Exit(lvl);
  end;
  { hold shapes 8-15 }
  if attack <> 0 then lvl := pos else lvl := 15 - pos;
  if pos >= 16 then
  begin
    if alt <> 0 then
    begin
      if attack <> 0 then lvl := 0 else lvl := 15;
    end
    else
    begin
      if attack <> 0 then lvl := 15 else lvl := 0;
    end;
  end;
  Result := lvl;
end;

procedure psg_advance(m: PMachine; cpu_cycles: QWord);
var
  p: PPsg;
  ticks: QWord;
begin
  p := @m^.psg;
  p^.last_tick := p^.last_tick + cpu_cycles;
  ticks := p^.last_tick div 4;
  p^.last_tick := p^.last_tick mod 4;
  while ticks > 0 do
  begin
    Dec(ticks);
    psg_tick(m);
  end;
end;

procedure psg_tick(m: PMachine);
var
  p: PPsg;
  ch: Integer;
  period, nperiod, eperiod, mixer, tone_dis, noise_dis, amp_reg, lvl: Integer;
  gate: Boolean;
  bit: LongWord;
  sum: LongInt;
  sample: Int16;
  s, alt, cont: Integer;
begin
  p := @m^.psg;
  for ch := 0 to 2 do
  begin
    period := ((p^.reg[ch * 2 + 1] shl 8) or p^.reg[ch * 2]);
    if period = 0 then period := 1;
    Inc(p^.tone_cnt[ch]);
    if p^.tone_cnt[ch] >= LongWord(period) then
    begin
      p^.tone_cnt[ch] := 0;
      p^.tone_out[ch] := p^.tone_out[ch] xor 1;
    end;
  end;
  nperiod := p^.reg[6] and 31;
  if nperiod = 0 then nperiod := 1;
  Inc(p^.noise_cnt);
  if p^.noise_cnt >= LongWord(nperiod) then
  begin
    p^.noise_cnt := 0;
    bit := (p^.noise_lfsr xor (p^.noise_lfsr shr 3)) and 1;
    p^.noise_lfsr := (p^.noise_lfsr shr 1) or (bit shl 16);
    p^.noise_out := p^.noise_lfsr and 1;
  end;
  eperiod := (p^.reg[12] shl 8) or p^.reg[11];
  if eperiod = 0 then eperiod := 1;
  Inc(p^.env_cnt);
  if p^.env_cnt >= LongWord(eperiod) then
  begin
    p^.env_cnt := 0;
    if p^.env_holding = 0 then
    begin
      p^.env_pos := p^.env_pos + p^.env_dir;
      if p^.env_pos > 16 then
      begin
        s := p^.env_shape;
        alt := s and 2; cont := s and 8;
        if cont = 0 then
        begin
          p^.env_holding := 1; p^.env_pos := 16;
        end
        else if alt <> 0 then
        begin
          p^.env_dir := -p^.env_dir;
          if p^.env_dir > 0 then p^.env_pos := 0 else p^.env_pos := 15;
        end
        else
        begin
          p^.env_holding := 1; p^.env_pos := 0;
        end;
      end
      else if p^.env_pos < 0 then
      begin
        p^.env_holding := 1; p^.env_pos := 0;
      end;
    end;
  end;

  mixer := p^.reg[7];
  sum := 0;
  for ch := 0 to 2 do
  begin
    tone_dis := (mixer shr ch) and 1;
    noise_dis := (mixer shr (ch + 3)) and 1;
    gate := ((tone_dis = 0) or (p^.tone_out[ch] <> 0)) and
            ((noise_dis = 0) or (p^.noise_out <> 0));
    if not gate then
      Continue;
    amp_reg := p^.reg[8 + ch];
    if (amp_reg and $10) <> 0 then lvl := env_level(p)
    else lvl := amp_reg and 15;
    sum := sum + ay_vol[lvl];
  end;
  sample := Int16(sum div 2);
  if p^.out_n < 4096 then
  begin
    p^.out_buf[p^.out_n] := sample;
    Inc(p^.out_n);
  end;
  if (p^.out_n >= 2048) and Assigned(m^.audio_samples) then
  begin
    m^.audio_samples(m, @p^.out_buf[0], p^.out_n);
    p^.out_n := 0;
  end;
end;

end.
