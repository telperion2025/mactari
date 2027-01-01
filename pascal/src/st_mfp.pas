{ st_mfp.pas — Motorola 68901 MFP.  Ported from src/mfp.c. }
unit st_mfp;

{$mode objfpc}{$H+}

interface

uses
  st_types, st_sys;

const
  CPU_HZ_PAL  = 8021050.0;
  CPU_HZ_NTSC = 8053976.25;  { 32.215905 MHz NTSC master / 4 }

{ Per-machine MFP-clock ratio.  The PAL branch must stay bit-identical
  to the literal 2.4576 / 8.02105 (golden state hashes depend on that
  exact double). }
function mfp_cycles_per_cpu(m: PMachine): Double;

procedure mfp_reset(m: PMachine);
procedure mfp_write(m: PMachine; a: LongWord; v: Byte);
function  mfp_read(m: PMachine; a: LongWord): Byte;
procedure mfp_tick(m: PMachine);
procedure mfp_advance(m: PMachine; mfp_cycles: Double);
procedure mfp_set_gpip(m: PMachine; bit, level: Integer);
function  mfp_iack(m: PMachine): Integer;

implementation

const
  prescale_tab: array[0..7] of Integer = (0, 4, 10, 16, 50, 64, 100, 200);
  timer_source: array[0..3] of Integer = (13, 8, 5, 4);

procedure mfp_reset(m: PMachine);
var
  f: ^Mfp;
begin
  f := @m^.mfp;
  FillChar(f^, SizeOf(f^), 0);
  f^.reg[MFP_VR] := $40;
  f^.irq_line := 0;
  f^.gpireg := $FF;
  m^.cpu.ipl := 0;
end;

procedure mfp_update_irq(m: PMachine);
var
  f: ^Mfp;
  ipra, iprb, iera, ierb, imra, imrb: Byte;
  active: Boolean;
begin
  f := @m^.mfp;
  ipra := f^.reg[MFP_IPRA]; iprb := f^.reg[MFP_IPRB];
  iera := f^.reg[MFP_IERA]; ierb := f^.reg[MFP_IERB];
  imra := f^.reg[MFP_IMRA]; imrb := f^.reg[MFP_IMRB];
  active := ((ipra and iera and imra) <> 0) or ((iprb and ierb and imrb) <> 0);
  if active then f^.irq_line := 6 else f^.irq_line := 0;
  machine_update_ipl(m);
end;

procedure mfp_set_pending(m: PMachine; source: Integer; on_: Integer);
var
  f: ^Mfp;
  bit: Integer;
begin
  f := @m^.mfp;
  { IPRA covers sources 15..8, IPRB sources 7..0; bit position = source & 7 }
  if source >= 8 then
  begin
    bit := source - 8;
    if on_ <> 0 then f^.reg[MFP_IPRA] := f^.reg[MFP_IPRA] or Byte(1 shl bit)
    else             f^.reg[MFP_IPRA] := f^.reg[MFP_IPRA] and (not Byte(1 shl bit));
  end
  else
  begin
    bit := source;
    if on_ <> 0 then f^.reg[MFP_IPRB] := f^.reg[MFP_IPRB] or Byte(1 shl bit)
    else             f^.reg[MFP_IPRB] := f^.reg[MFP_IPRB] and (not Byte(1 shl bit));
  end;
  mfp_update_irq(m);
end;

function mfp_read(m: PMachine; a: LongWord): Byte;
var
  f: ^Mfp;
  idx: Integer;
begin
  f := @m^.mfp;
  idx := (a - MFP_BASE) and $3F;
  case idx of
    MFP_GPIPDDR: Exit(f^.gpireg);
    MFP_DDR: Exit(f^.gpddr);
    MFP_TADR: Exit(Byte(f^.tcount[0] and $FF));
    MFP_TBDR: Exit(Byte(f^.tcount[1] and $FF));
    MFP_TCDR: Exit(Byte(f^.tcount[2] and $FF));
    MFP_TDDR: Exit(Byte(f^.tcount[3] and $FF));
  else
    Result := f^.reg[idx];
  end;
end;

procedure mfp_write(m: PMachine; a: LongWord; v: Byte);
var
  f: ^Mfp;
  idx: Integer;
begin
  f := @m^.mfp;
  idx := (a - MFP_BASE) and $3F;
  case idx of
    MFP_GPIPDDR:
      { writes affect only output bits; external input lines keep their level }
      begin f^.gpireg := Byte((f^.gpireg and (not f^.gpddr)) or (v and f^.gpddr)); Exit; end;
    MFP_DDR: begin f^.gpddr := v; f^.reg[MFP_DDR] := v; Exit; end;
    MFP_TADR: begin f^.tdr[0] := (f^.tdr[0] and $FF00) or v; f^.tcount[0] := f^.tdr[0]; Exit; end;
    MFP_TBDR: begin f^.tdr[1] := (f^.tdr[1] and $FF00) or v; f^.tcount[1] := f^.tdr[1]; Exit; end;
    MFP_TCDR: begin f^.tdr[2] := (f^.tdr[2] and $FF00) or v; f^.tcount[2] := f^.tdr[2]; Exit; end;
    MFP_TDDR: begin f^.tdr[3] := (f^.tdr[3] and $FF00) or v; f^.tcount[3] := f^.tdr[3]; Exit; end;
    { in-service / pending clear: written 0 bits clear, 1 bits are ignored }
    MFP_ISRA: begin f^.reg[MFP_ISRA] := f^.reg[MFP_ISRA] and v; Exit; end;
    MFP_ISRB: begin f^.reg[MFP_ISRB] := f^.reg[MFP_ISRB] and v; mfp_update_irq(m); Exit; end;
    MFP_IPRA: begin f^.reg[MFP_IPRA] := f^.reg[MFP_IPRA] and v; mfp_update_irq(m); Exit; end;
    MFP_IPRB: begin f^.reg[MFP_IPRB] := f^.reg[MFP_IPRB] and v; mfp_update_irq(m); Exit; end;
  else
    f^.reg[idx] := v;
    mfp_update_irq(m);
    Exit;
  end;
end;

procedure mfp_set_gpip(m: PMachine; bit, level: Integer);
var
  f: ^Mfp;
  source, aer_bit: Integer;
  asserted: Boolean;
begin
  f := @m^.mfp;
  if bit = 3 then source := 3
  else if bit = 4 then source := 6
  else if bit = 5 then source := 7
  else source := bit;
  aer_bit := (f^.reg[MFP_AER] shr source) and 1;
  if level <> 0 then f^.gpireg := f^.gpireg and (not Byte(1 shl bit))
  else                f^.gpireg := f^.gpireg or Byte(1 shl bit);
  asserted := (level = 0); { active low }
  if asserted then
    mfp_set_pending(m, source, 1)
  else if aer_bit <> 0 then
    mfp_set_pending(m, source, 0);
end;

function mfp_cycles_per_cpu(m: PMachine): Double;
begin
  if m^.machine_pal <> 0 then
    mfp_cycles_per_cpu := 2.4576 / 8.02105
  else
    mfp_cycles_per_cpu := 2.4576 / 8.05397625;
end;

procedure mfp_tick(m: PMachine);
begin
  mfp_advance(m, mfp_cycles_per_cpu(m));
end;

procedure mfp_advance(m: PMachine; mfp_cycles: Double);
var
  f: ^Mfp;
  t, ps, event_mode, divv: Integer;
  tcr: Byte;
begin
  f := @m^.mfp;
  f^.mfp_acc := f^.mfp_acc + mfp_cycles;
  while f^.mfp_acc >= 1.0 do
  begin
    f^.mfp_acc := f^.mfp_acc - 1.0;
    for t := 0 to 3 do
    begin
      if t = 0 then tcr := f^.reg[MFP_TACR]
      else if t = 1 then tcr := f^.reg[MFP_TBCR]
      else if t = 2 then tcr := f^.reg[MFP_TCDCR] shr 4
      else tcr := f^.reg[MFP_TCDCR] and $F;
      ps := tcr and 7;
      event_mode := (tcr shr 3) and 1;
      if (ps = 0) or (event_mode <> 0) then
        Continue;
      divv := prescale_tab[ps];
      Inc(f^.psc[t]);
      if f^.psc[t] >= divv then
      begin
        f^.psc[t] := 0;
        if f^.tcount[t] > 0 then
          Dec(f^.tcount[t]);
        if f^.tcount[t] = 0 then
        begin
          if f^.tdr[t] <> 0 then f^.tcount[t] := f^.tdr[t] else f^.tcount[t] := 256;
          mfp_set_pending(m, timer_source[t], 1);
        end;
      end;
    end;
  end;
end;

function mfp_iack(m: PMachine): Integer;
var
  f: ^Mfp;
  ipra, iprb, iera, ierb, imra, imrb: Byte;
  src, bit: Integer;
  ipr, ier, imr: Byte;
begin
  f := @m^.mfp;
  ipra := f^.reg[MFP_IPRA]; iprb := f^.reg[MFP_IPRB];
  iera := f^.reg[MFP_IERA]; ierb := f^.reg[MFP_IERB];
  imra := f^.reg[MFP_IMRA]; imrb := f^.reg[MFP_IMRB];
  for src := 15 downto 0 do
  begin
    bit := src and 7;
    if src >= 8 then begin ipr := ipra; ier := iera; imr := imra; end
    else             begin ipr := iprb; ier := ierb; imr := imrb; end;
    if ((ipr and ier and imr) and Byte(1 shl bit)) <> 0 then
    begin
      if src >= 8 then
      begin
        f^.reg[MFP_ISRA] := f^.reg[MFP_ISRA] or Byte(1 shl bit);
        f^.reg[MFP_IPRA] := f^.reg[MFP_IPRA] and (not Byte(1 shl bit));
      end
      else
      begin
        f^.reg[MFP_ISRB] := f^.reg[MFP_ISRB] or Byte(1 shl bit);
        f^.reg[MFP_IPRB] := f^.reg[MFP_IPRB] and (not Byte(1 shl bit));
      end;
      mfp_update_irq(m);
      Exit((f^.reg[MFP_VR] and $F0) + src);
    end;
  end;
  Result := 24 + 6;
end;

end.
