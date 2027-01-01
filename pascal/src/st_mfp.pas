{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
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
{ USART host bridge: inject one host->ST byte into the receiver }
procedure serial_rx_push(m: PMachine; b: Byte);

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
  if m^.machine_mono <> 0 then f^.gpireg := Byte(f^.gpireg and $7F);  { GPIP7: mono monitor detected (active low) }
  f^.tsr := MFP_TSR_EMPTY;  { transmitter buffer empty (tx disabled) }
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

{ ---------- USART (RS-232) ----------
  Stub semantics (mirrors src/mfp.c; spec 12 "minimal viable"):
  UCR keeps the line format in reg[MFP_UCR]; RSR/TSR bit 0 are the
  receiver/transmitter enable bits; TSR bit7 (buffer empty) tracks
  tx_pending, RSR bit7 (buffer full) tracks rx_full.  A tx byte is
  delivered to the host (m^.serial_tx) and/or looped back after a fixed
  character time; writing UDR while a byte is in flight flushes the
  previous byte immediately.  Interrupts: I12 rx full, I11 rx overrun,
  I10 tx empty (I9 tx error not modelled). }

procedure serial_rx_push(m: PMachine; b: Byte);
var
  f: ^Mfp;
begin
  f := @m^.mfp;
  if (f^.rsr and MFP_RSR_ENABLE) = 0 then Exit;  { receiver disabled: drop }
  if f^.rx_full <> 0 then
  begin
    f^.rsr := Byte(f^.rsr or MFP_RSR_OVERRUN);
    mfp_set_pending(m, MFP_SRC_USART_RX_ERR, 1);
  end;
  f^.rx_data := b;
  f^.rx_full := 1;
  f^.rsr := Byte(f^.rsr or MFP_RSR_FULL);
  mfp_set_pending(m, MFP_SRC_USART_RX_FULL, 1);
end;

procedure serial_tx_deliver(m: PMachine);
var
  f: ^Mfp;
  b: Byte;
begin
  f := @m^.mfp;
  b := f^.tx_data;
  f^.tx_pending := 0;
  f^.tsr := Byte(f^.tsr or MFP_TSR_EMPTY);
  if Assigned(m^.serial_tx) then m^.serial_tx(m, b);
  if m^.serial_loopback <> 0 then serial_rx_push(m, b);
  mfp_set_pending(m, MFP_SRC_USART_TX_EMPTY, 1);
end;

{ host -> ST: feed one newly appended rx-file byte per poll tick (the
  receiver buffer is one byte deep, so a burst would overrun before the
  guest can read it) }
procedure serial_poll_rx_file(m: PMachine);
var
  size: Int64;
  b: Byte;
  n: Integer;
begin
  if m^.serial_rx_open = 0 then Exit;
  size := FileSize(m^.serial_rx_file);
  if (size < 0) or (QWord(size) <= m^.serial_rx_pos) then Exit;
  Seek(m^.serial_rx_file, Int64(m^.serial_rx_pos));
  BlockRead(m^.serial_rx_file, b, 1, n);
  if n <> 1 then Exit;
  Inc(m^.serial_rx_pos);
  serial_rx_push(m, b);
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
    MFP_RSR: Exit(f^.rsr);
    MFP_TSR: Exit(f^.tsr);
    MFP_UDR:
      begin
        { reading the data register consumes the received byte and clears
          the receiver status flags (enable bit kept) }
        f^.rx_full := 0;
        f^.rsr := Byte(f^.rsr and MFP_RSR_ENABLE);
        Exit(f^.rx_data);
      end;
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
    MFP_RSR:
      begin
        if (v and MFP_RSR_ENABLE) <> 0 then
          f^.rsr := Byte(f^.rsr or MFP_RSR_ENABLE)
        else
        begin
          f^.rsr := 0;      { disable clears all flags }
          f^.rx_full := 0;
        end;
        Exit;
      end;
    MFP_TSR:
      begin
        if (v and MFP_TSR_ENABLE) = 0 then f^.tx_pending := 0;  { disable aborts tx }
        if f^.tx_pending <> 0 then
          f^.tsr := Byte(v and MFP_TSR_ENABLE)
        else
          f^.tsr := Byte((v and MFP_TSR_ENABLE) or MFP_TSR_EMPTY);
        Exit;
      end;
    MFP_UDR:
      begin
        if (f^.tsr and MFP_TSR_ENABLE) = 0 then Exit;  { transmitter disabled }
        if f^.tx_pending <> 0 then serial_tx_deliver(m);  { flush in-flight byte }
        f^.tx_pending := 1;
        f^.tx_data := v;
        f^.tsr := f^.tsr and (not Byte(MFP_TSR_EMPTY));
        f^.tx_timer := SERIAL_CHAR_CPU_CYCLES * mfp_cycles_per_cpu(m);
        Exit;
      end;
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
  { USART: complete an in-flight transmission }
  if f^.tx_pending <> 0 then
  begin
    f^.tx_timer := f^.tx_timer - mfp_cycles;
    if f^.tx_timer <= 0.0 then serial_tx_deliver(m);
  end;
  { USART: poll the host rx file for newly appended bytes }
  if m^.serial_rx_open <> 0 then
  begin
    m^.serial_poll_acc := m^.serial_poll_acc + mfp_cycles;
    if m^.serial_poll_acc >= SERIAL_POLL_CPU_CYCLES * mfp_cycles_per_cpu(m) then
    begin
      m^.serial_poll_acc := 0.0;
      serial_poll_rx_file(m);
    end;
  end;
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
