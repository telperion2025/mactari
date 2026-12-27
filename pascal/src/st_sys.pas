{ st_sys.pas — bus, I/O-page dispatch, scheduler, IPL aggregation, m68k_set_ipl.
  Ported from src/bus.c, src/io.c and the scheduler/IPL parts of src/machine.c
  and src/m68k_core.c.  Owns the cross-cutting functions that the device units
  need, so they can interface-use this unit without cycles. }
unit st_sys;

{$mode objfpc}{$H+}

interface

uses
  st_types;

{ ---- bus interface ---- }
function  bus_read8(m: PMachine; a: LongWord): Byte;
function  bus_read16(m: PMachine; a: LongWord): Word;
function  bus_read32(m: PMachine; a: LongWord): LongWord;
procedure bus_write8(m: PMachine; a: LongWord; v: Byte);
procedure bus_write16(m: PMachine; a: LongWord; v: Word);
procedure bus_write32(m: PMachine; a: LongWord; v: LongWord);

{ ---- I/O page ---- }
function  io_read8(m: PMachine; a: LongWord): Byte;
function  io_read16(m: PMachine; a: LongWord): Word;
procedure io_write8(m: PMachine; a: LongWord; v: Byte);
procedure io_write16(m: PMachine; a: LongWord; v: Word);

{ ---- scheduler ---- }
procedure sched_reset(m: PMachine);
procedure sched_add(m: PMachine; cycle: QWord; fn: TEventFn; data: Integer);
procedure sched_run_due(m: PMachine);

{ ---- misc ---- }
procedure machine_update_ipl(m: PMachine);

implementation

uses
  st_shifter, st_mfp, st_psg, st_fdc, st_ikbd, st_blitter;



{ ---------- bus ---------- }
function bus_read8(m: PMachine; a: LongWord): Byte;
begin
  a := a and $FFFFFF;
  if (a < 8) and (m^.low_rom_overlay <> 0) and (m^.rom_loaded <> 0) then
    Exit(m^.rom[a]);
  if a < m^.ram_size then
    Exit(m^.ram[a]);
  if (m^.rom_loaded <> 0) and (a >= m^.rom_base) and (a < m^.rom_base + m^.rom_size) then
    Exit(m^.rom[a - m^.rom_base]);
  if (a >= $FA0000) and (a < $FC0000) then
    Exit($FF); { cartridge: none }
  if a >= $FF8000 then
    Exit(io_read8(m, a));
  m^.bus_fault_addr := a;
  Result := $FF;
end;

function bus_read16(m: PMachine; a: LongWord): Word;
begin
  a := a and $FFFFFE;
  if (a < 8) and (m^.low_rom_overlay <> 0) and (m^.rom_loaded <> 0) then
    Exit(Word((m^.rom[a] shl 8) or m^.rom[a + 1]));
  if a < m^.ram_size - 1 then
    Exit(Word((m^.ram[a] shl 8) or m^.ram[a + 1]));
  if (m^.rom_loaded <> 0) and (a >= m^.rom_base) and (a < m^.rom_base + m^.rom_size) then
  begin
    Result := Word((m^.rom[a - m^.rom_base] shl 8) or m^.rom[a - m^.rom_base + 1]);
    Exit;
  end;
  if a >= $FF8000 then
    Exit(io_read16(m, a));
  Result := Word((bus_read8(m, a) shl 8) or bus_read8(m, a + 1));
end;

function bus_read32(m: PMachine; a: LongWord): LongWord;
begin
  Result := (LongWord(bus_read16(m, a)) shl 16) or bus_read16(m, a + 2);
end;

procedure bus_write8(m: PMachine; a: LongWord; v: Byte);
begin
  a := a and $FFFFFF;
  if a < 8 then
    m^.low_rom_overlay := 0;
  if a < m^.ram_size then
  begin
    m^.ram[a] := v;
    Exit;
  end;
  if a >= $FF8000 then
  begin
    io_write8(m, a, v);
    Exit;
  end;
  if (m^.rom_loaded <> 0) and (a >= m^.rom_base) and (a < m^.rom_base + m^.rom_size) then
    Exit;
  if (a >= $FA0000) and (a < $FC0000) then
    Exit;
  m^.bus_fault_addr := a;
end;

procedure bus_write16(m: PMachine; a: LongWord; v: Word);
begin
  a := a and $FFFFFE;
  if a < 8 then
    m^.low_rom_overlay := 0;
  if a < m^.ram_size - 1 then
  begin
    m^.ram[a] := v shr 8;
    m^.ram[a + 1] := v and $FF;
    Exit;
  end;
  if a >= $FF8000 then
  begin
    io_write16(m, a, v);
    Exit;
  end;
  if (m^.rom_loaded <> 0) and (a >= m^.rom_base) and (a < m^.rom_base + m^.rom_size) then
    Exit;
  if (a >= $FA0000) and (a < $FC0000) then
    Exit;
  m^.bus_fault_addr := a;
end;

procedure bus_write32(m: PMachine; a: LongWord; v: LongWord);
begin
  bus_write16(m, a, Word(v shr 16));
  bus_write16(m, a + 2, Word(v and $FFFF));
end;

{ ---------- I/O page ---------- }
function io_read8(m: PMachine; a: LongWord): Byte;
begin
  if (a >= $FF8800) and (a < $FF8803) then Exit(psg_read(m, a));
  if (a >= $FF8900) and (a < $FF8940) then Exit(mfp_read(m, a));
  if (a >= $FFFA00) and (a < $FFFA60) then Exit(mfp_read(m, a));
  if (a >= $FFFC00) and (a < $FFFC08) then Exit(ikbd_read(m, a));
  if (a >= $FF8600) and (a < $FF8610) then Exit(Byte(fdc_read(m, a)));
  if (a >= $FF8A00) and (a < $FF8A40) then Exit(Byte(blitter_read(m, a)));
  if (a >= $FF8200) and (a < $FF8270) then Exit(Byte(shifter_read(m, a)));
  if a >= $FF9000 then m^.bus_fault_addr := a;
  Result := $FF;
end;

function io_read16(m: PMachine; a: LongWord): Word;
begin
  if (a >= $FF8800) and (a < $FF8802) then Exit(psg_read(m, a));
  if (a >= $FFFA00) and (a < $FFFA60) then Exit(mfp_read(m, a));
  if a >= $FF8900 then Exit(mfp_read(m, a));
  if (a >= $FFFC00) and (a < $FFFC08) then Exit(ikbd_read(m, a));
  if (a >= $FF8600) and (a < $FF8610) then Exit(fdc_read(m, a));
  if (a >= $FF8A00) and (a < $FF8A40) then Exit(blitter_read(m, a));
  if (a >= $FF8200) and (a < $FF8270) then Exit(shifter_read(m, a));
  if a >= $FF9000 then m^.bus_fault_addr := a;
  Result := $FFFF;
end;

procedure io_write8(m: PMachine; a: LongWord; v: Byte);
begin
  if (a >= $FF8800) and (a < $FF8803) then begin psg_write(m, a, v); Exit; end;
  if (a >= $FF8900) and (a < $FF8940) then begin mfp_write(m, a, v); Exit; end;
  if (a >= $FFFA00) and (a < $FFFA60) then begin mfp_write(m, a, v); Exit; end;
  if (a >= $FFFC00) and (a < $FFFC08) then begin ikbd_write(m, a, v); Exit; end;
  if (a >= $FF8600) and (a < $FF8610) then begin fdc_write(m, a, Word(v)); Exit; end;
  if (a >= $FF8A00) and (a < $FF8A40) then begin blitter_write(m, a, Word(v)); Exit; end;
  if (a >= $FF8200) and (a < $FF8270) then begin shifter_write(m, a, Word(v)); Exit; end;
  if a >= $FF9000 then m^.bus_fault_addr := a;
end;

procedure io_write16(m: PMachine; a: LongWord; v: Word);
begin
  if (a >= $FF8800) and (a < $FF8802) then begin psg_write(m, a, Byte(v)); Exit; end;
  if (a >= $FF8900) and (a < $FF8940) then begin mfp_write(m, a, Byte(v)); Exit; end;
  if (a >= $FFFA00) and (a < $FFFA60) then begin mfp_write(m, a, Byte(v)); Exit; end;
  if (a >= $FFFC00) and (a < $FFFC08) then begin ikbd_write(m, a, Byte(v)); Exit; end;
  if (a >= $FF8600) and (a < $FF8610) then begin fdc_write(m, a, v); Exit; end;
  if (a >= $FF8A00) and (a < $FF8A40) then begin blitter_write(m, a, v); Exit; end;
  if (a >= $FF8200) and (a < $FF8270) then begin shifter_write(m, a, v); Exit; end;
  if a >= $FF9000 then m^.bus_fault_addr := a;
end;

{ ---------- scheduler ---------- }
procedure sched_reset(m: PMachine);
begin
  m^.ev_count := 0;
end;

procedure sched_add(m: PMachine; cycle: QWord; fn: TEventFn; data: Integer);
begin
  if m^.ev_count >= 256 then
    Exit;
  m^.ev[m^.ev_count].cycle := cycle;
  m^.ev[m^.ev_count].fn := fn;
  m^.ev[m^.ev_count].data := data;
  Inc(m^.ev_count);
end;

procedure sched_run_due(m: PMachine);
var
  again: Boolean;
  i, w: Integer;
  fn: TEventFn;
  data: Integer;
begin
  again := True;
  while again do
  begin
    again := False;
    for i := 0 to m^.ev_count - 1 do
      if (m^.ev[i].fn <> nil) and (m^.ev[i].cycle <= m^.cycles) then
      begin
        fn := m^.ev[i].fn;
        data := m^.ev[i].data;
        m^.ev[i].fn := nil;
        fn(m, data);
        again := True;
      end;
  end;
  w := 0;
  for i := 0 to m^.ev_count - 1 do
    if m^.ev[i].fn <> nil then
    begin
      m^.ev[w] := m^.ev[i];
      Inc(w);
    end;
  m^.ev_count := w;
end;

{ ---------- IPL aggregation ---------- }
procedure machine_update_ipl(m: PMachine);
var
  ipl: Integer;
begin
  ipl := m^.mfp.irq_line;
  if (m^.shifter.vbl_pending <> 0) and (ipl < 4) then
    ipl := 4;
  m^.cpu.ipl := ipl and 7;
end;

end.
