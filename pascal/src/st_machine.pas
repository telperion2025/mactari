{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ st_machine.pas — machine lifecycle, run loop.  Ported from src/machine.c. }
unit st_machine;

{$mode objfpc}{$H+}

interface

uses
  st_types, st_sys, st_m68k,
  st_shifter, st_mfp, st_psg, st_fdc, st_ikbd, st_blitter;

function  machine_create(pal: Integer; ram_size: LongWord): PMachine;
procedure machine_destroy(m: PMachine);
procedure machine_relink_hooks(m: PMachine);
procedure machine_reset(m: PMachine);
procedure machine_run(m: PMachine; cycles: QWord);
function  machine_run_frame(m: PMachine): Boolean;
function  machine_frame_cycles(m: PMachine): LongWord;

implementation

{ CPU interrupt acknowledge: MFP supplies the vector for level 6,
  other levels use the autovector }
function machine_iack(m: PMachine; level: Integer): Integer;
begin
  if level = 6 then Result := mfp_iack(m)
  else Result := 24 + level;
end;

function machine_create(pal: Integer; ram_size: LongWord): PMachine;
var
  m: PMachine;
begin
  New(m);
  FillChar(m^, SizeOf(m^), 0);
  if ram_size > RAM_MAX then
    ram_size := RAM_MAX;
  GetMem(m^.ram, ram_size);
  FillChar(m^.ram^, ram_size, 0);
  m^.ram_size := ram_size;
  m^.machine_pal := pal;
  m^.low_rom_overlay := 1;
  m^.rom_base := $FC0000;
  m^.rom_size := 0;
  m^.log := StdErr;
  m^.cpu.m := m;
  m^.cpu.iack := @machine_iack;
  Result := m;
end;

procedure machine_destroy(m: PMachine);
begin
  if m = nil then Exit;
  fdc_close(m);
  if m^.serial_rx_open <> 0 then Close(m^.serial_rx_file);
  FreeMem(m^.ram);
  Dispose(m);
end;

{ re-link CPU back-pointers after a state load (not serialized) }
procedure machine_relink_hooks(m: PMachine);
begin
  m^.cpu.m := m;
  m^.cpu.iack := @machine_iack;
end;

procedure machine_reset(m: PMachine);
begin
  sched_reset(m);
  shifter_reset(m);
  mfp_reset(m);
  psg_reset(m);
  fdc_reset(m);
  ikbd_reset(m);
  blitter_reset(m);
  m68k_reset(@m^.cpu, m);
  m^.cycles := 0;
end;

function machine_frame_cycles(m: PMachine): LongWord;
begin
  Result := shifter_frame_cycles(m);
end;

procedure machine_run(m: PMachine; cycles: QWord);
var
  target, before, used: QWord;
begin
  target := m^.cycles + cycles;
  while m^.cycles < target do
  begin
    before := m^.cycles;
    m68k_step(@m^.cpu);
    used := m^.cycles - before;
    if used = 0 then
      used := 4;
    sched_run_due(m);
    shifter_advance(m, used);
    mfp_advance(m, used * mfp_cycles_per_cpu(m));
    psg_advance(m, used);
    fdc_advance(m, used);
    ikbd_advance(m, used);
    blitter_advance(m, used);
  end;
end;

function machine_run_frame(m: PMachine): Boolean;
var
  start_frame, target, chunk: QWord;
begin
  start_frame := QWord(m^.shifter.frame);
  target := m^.cycles + machine_frame_cycles(m);
  while (m^.cycles < target) and (QWord(m^.shifter.frame) = start_frame) do
  begin
    chunk := target - m^.cycles;
    if chunk > 1024 then
      chunk := 1024;
    machine_run(m, chunk);
  end;
  Result := QWord(m^.shifter.frame) <> start_frame;
end;

end.
