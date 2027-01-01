{ st_emu.pas — headless host: load flat binary/ROM, run frames, dump PPM.
  Ported from src/main.c.  Build: fpc -O2 st_emu.pas }
program st_emu;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_fdc, st_state;

const
  CLOCK_MONOTONIC = 1;

type
  timespec_t = record
    tv_sec: Int64;
    tv_nsec: Int64;
  end;
  PTimeSpec = ^timespec_t;

function clock_gettime(clk_id: LongInt; tp: PTimeSpec): LongInt;
  cdecl; external 'c' name 'clock_gettime';

procedure usage(const p: string);
begin
  WriteLn(StdErr,
    'usage: ' + p + ' [--pal|--ntsc] [--ram KB] [--rom FILE] [--bin FILE --load ADDR]' + LineEnding +
    '          [--floppy0 FILE] [--floppy1 FILE] [--hd FILE]' + LineEnding +
    '          [--frames N] [--cycles N] [--ppm FILE] [--audio FILE] [--trace]' + LineEnding +
    '          [--save-state FILE] [--load-state FILE]' + LineEnding +
    '          [--bench CYCLES]   run a DBRA stress loop and report emulated MHz');
end;

var
  frame_count: Integer;
  g_audio: File;
  g_audio_open: Boolean;

procedure on_frame(m: PMachine);
begin
  Inc(frame_count);
end;

procedure on_audio(m: PMachine; buf: PInt16; n: Integer);
begin
  if g_audio_open then
    BlockWrite(g_audio, buf^, n * SizeOf(Int16));
end;

function parse_num(const s: string): Int64;
begin
  { handles $hex, 0xhex, decimal (like strtoul base 0, plus $) }
  if (Length(s) >= 1) and (s[1] = '$') then
    Result := StrToInt64Def(s, 0)
  else if (Length(s) >= 2) and (s[1] = '0') and ((s[2] = 'x') or (s[2] = 'X')) then
    Result := StrToInt64Def('$' + Copy(s, 3, MaxInt), 0)
  else
    Result := StrToInt64Def(s, 0);
end;

var
  pal: Integer;
  ram: LongWord;
  rom, bin, ppm, audio: string;
  fl0, fl1, hd: string;
  save_state, load_state: string;
  load_addr: LongWord;
  frames, cycles, bench: Int64;
  i: Integer;
  m: PMachine;
  f: File;
  n: Integer;
  sz: Int64;
  t0, t1: timespec_t;
  wall, emu_mhz: Double;
  arg, hdr: string;
begin
  pal := 1;
  ram := 1024 * 1024;
  rom := ''; bin := ''; ppm := ''; audio := '';
  fl0 := ''; fl1 := ''; hd := '';
  save_state := ''; load_state := '';
  load_addr := 0;
  frames := 5; cycles := 0; bench := 0;

  i := 1;
  while i <= ParamCount do
  begin
    arg := ParamStr(i);
    if arg = '--pal' then pal := 1
    else if arg = '--ntsc' then pal := 0
    else if (arg = '--ram') and (i + 1 <= ParamCount) then begin Inc(i); ram := LongWord(StrToInt64Def(ParamStr(i), 0)) * 1024; end
    else if (arg = '--rom') and (i + 1 <= ParamCount) then begin Inc(i); rom := ParamStr(i); end
    else if (arg = '--bin') and (i + 1 <= ParamCount) then begin Inc(i); bin := ParamStr(i); end
    else if (arg = '--load') and (i + 1 <= ParamCount) then begin Inc(i); load_addr := LongWord(parse_num(ParamStr(i))); end
    else if (arg = '--floppy0') and (i + 1 <= ParamCount) then begin Inc(i); fl0 := ParamStr(i); end
    else if (arg = '--floppy1') and (i + 1 <= ParamCount) then begin Inc(i); fl1 := ParamStr(i); end
    else if (arg = '--hd') and (i + 1 <= ParamCount) then begin Inc(i); hd := ParamStr(i); end
    else if (arg = '--frames') and (i + 1 <= ParamCount) then begin Inc(i); frames := StrToInt64Def(ParamStr(i), 0); end
    else if (arg = '--cycles') and (i + 1 <= ParamCount) then begin Inc(i); cycles := StrToInt64Def(ParamStr(i), 0); end
    else if (arg = '--ppm') and (i + 1 <= ParamCount) then begin Inc(i); ppm := ParamStr(i); end
    else if (arg = '--audio') and (i + 1 <= ParamCount) then begin Inc(i); audio := ParamStr(i); end
    else if (arg = '--save-state') and (i + 1 <= ParamCount) then begin Inc(i); save_state := ParamStr(i); end
    else if (arg = '--load-state') and (i + 1 <= ParamCount) then begin Inc(i); load_state := ParamStr(i); end
    else if arg = '--trace' then
    else if (arg = '--bench') and (i + 1 <= ParamCount) then begin Inc(i); bench := StrToInt64Def(ParamStr(i), 0); end
    else begin usage(ParamStr(0)); Halt(1); end;
    Inc(i);
  end;

  m := machine_create(pal, ram);
  m^.frame_done := @on_frame;

  if load_state <> '' then
  begin
    { resume from a snapshot: the state carries ROM, RAM and all device
      state, so no rom/bin/floppy options are applied }
    if machine_load_state(m, load_state) <> 0 then
    begin
      WriteLn(StdErr, 'st-emu: cannot load state ', load_state);
      Halt(1);
    end;
  end
  else
  begin
  if rom <> '' then
  begin
    Assign(f, rom);
    {$I-} Reset(f, 1); {$I+}
    if IOResult <> 0 then
    begin
      WriteLn(StdErr, 'st-emu: cannot open rom ', rom);
      Halt(1);
    end;
    BlockRead(f, m^.rom[0], ROM_SIZE, n);
    Close(f);
    m^.rom_size := LongWord(n);
    m^.rom_loaded := 1;
    if m^.rom_size > 200000 then m^.rom_base := $E00000
    else m^.rom_base := $FC0000;
    WriteLn(StdErr, 'rom: ' + IntToStr(m^.rom_size) + ' bytes at ' +
      IntToHex(m^.rom_base, 6));
  end;
  if bin <> '' then
  begin
    Assign(f, bin);
    {$I-} Reset(f, 1); {$I+}
    if IOResult <> 0 then
    begin
      WriteLn(StdErr, 'st-emu: cannot open bin ', bin);
      Halt(1);
    end;
    sz := FileSize(f);
    if Int64(load_addr) + sz > Int64(ram) then
    begin
      WriteLn(StdErr, 'bin too large');
      Halt(1);
    end;
    Seek(f, load_addr);
    BlockRead(f, m^.ram^, sz);
    Close(f);
  end;
  if fl0 <> '' then fdc_open_image(m, 0, fl0);
  if fl1 <> '' then fdc_open_image(m, 1, fl1);
  if hd <> '' then fdc_open_hd(m, hd);

  machine_reset(m);
  end;

  g_audio_open := False;
  if audio <> '' then
  begin
    Assign(g_audio, audio);
    {$I-} Rewrite(g_audio, 1); {$I+}
    if IOResult <> 0 then
    begin
      WriteLn(StdErr, 'st-emu: cannot open audio ', audio);
      Halt(1);
    end;
    g_audio_open := True;
    m^.audio_samples := @on_audio;
  end;

  if bench > 0 then
  begin
    bus_write32(m, 0, $8000);
    bus_write32(m, 4, $1000);
    bus_write16(m, $1000, $70FF);
    bus_write16(m, $1002, $51C8);
    bus_write16(m, $1004, $FFFC);
    machine_reset(m);
    clock_gettime(CLOCK_MONOTONIC, @t0);
    machine_run(m, QWord(bench));
    clock_gettime(CLOCK_MONOTONIC, @t1);
    wall := (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    emu_mhz := (m^.cycles / 1e6) / wall;
    WriteLn(StdErr, 'bench: ' + IntToStr(m^.cycles) + ' cycles in ' +
      Format('%.3f', [wall]) + ' s -> ' + Format('%.1f', [emu_mhz]) +
      ' emulated MHz (' + Format('%.1f', [emu_mhz / 8.021]) + 'x realtime 8MHz)');
    machine_destroy(m);
    Halt(0);
  end;

  if cycles > 0 then
    machine_run(m, QWord(cycles))
  else
    for i := 1 to frames do
      machine_run_frame(m);

  WriteLn(StdErr, 'ran ' + IntToStr(m^.cycles) + ' cycles, ' +
    IntToStr(frame_count) + ' frames, pc=' + IntToHex(m^.cpu.pc, 6));

  if ppm <> '' then
  begin
    Assign(f, ppm);
    {$I-} Rewrite(f, 1); {$I+}
    if IOResult = 0 then
    begin
      hdr := 'P6' + LineEnding + IntToStr(FB_WIDTH) + ' ' + IntToStr(FB_HEIGHT) +
             LineEnding + '255' + LineEnding;
      BlockWrite(f, hdr[1], Length(hdr));
      for i := 0 to FB_WIDTH * FB_HEIGHT - 1 do
        BlockWrite(f, m^.shifter.fb[i * 4], 3);
      Close(f);
    end;
  end;
  if save_state <> '' then
  begin
    if machine_save_state(m, save_state) <> 0 then
    begin
      WriteLn(StdErr, 'st-emu: cannot save state ', save_state);
      machine_destroy(m);
      Halt(1);
    end;
    WriteLn(StdErr, 'state saved to ' + save_state + ' (hash ' +
      IntToHex(machine_state_hash(m), 16) + ')');
  end;
  if g_audio_open then
    Close(g_audio);
  machine_destroy(m);
end.
