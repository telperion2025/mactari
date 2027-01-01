{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ st_emu.pas — headless host: load flat binary/ROM, run frames (warp or
  realtime-paced), dump scaled PPM framebuffer and raw audio.
  Ported from src/main.c + src/host.c.  Configuration: defaults <
  --config FILE < command line.  Build: fpc -O2 st_emu.pas }
program st_emu;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_fdc, st_state, st_mfp;

const
  CLOCK_MONOTONIC = 1;
  EINTR = 4;
  MAX_SCALE = 8;

type
  timespec_t = record
    tv_sec: Int64;
    tv_nsec: Int64;
  end;
  PTimeSpec = ^timespec_t;

function clock_gettime(clk_id: LongInt; tp: PTimeSpec): LongInt;
  cdecl; external 'c' name 'clock_gettime';
function nanosleep(req, rem: PTimeSpec): LongInt;
  cdecl; external 'c' name 'nanosleep';
function errno_location: PLongInt;
  cdecl; external 'c' name '__errno_location';

var
  { host configuration (mirrors HostConfig in include/host.h; ram is in
    bytes here, the config file and --ram take KB like the C host) }
  pal: Integer;
  mono: Integer;
  ram: LongWord;
  rom, bin, ppm, audio: string;
  fl0, fl1, hd: string;
  save_state, load_state: string;
  serial_tx_path, serial_rx_path: string;
  serial_loopback: Integer;
  load_addr: LongWord;
  frames, cycles, bench: Int64;
  realtime, scale: Integer;
  { frame pacer state (mirrors HostPacer) }
  pacer_realtime: Integer;
  pacer_frame_seconds: Double;
  pacer_t0, pacer_next: timespec_t;
  { runtime }
  frame_count: Integer;
  g_audio: File;
  g_audio_open: Boolean;
  g_serial_tx: File;
  g_serial_tx_open: Boolean;

procedure usage(const p: string);
begin
  WriteLn(StdErr,
    'usage: ' + p + ' [--config FILE] [--pal|--ntsc] [--mono] [--ram KB] [--rom FILE] [--bin FILE --load ADDR]' + LineEnding +
    '          [--floppy0 FILE] [--floppy1 FILE] [--hd FILE]' + LineEnding +
    '          [--frames N] [--cycles N] [--ppm FILE] [--audio FILE] [--trace]' + LineEnding +
    '          [--save-state FILE] [--load-state FILE]' + LineEnding +
    '          [--serial-tx FILE] [--serial-rx FILE] [--serial-loopback]' + LineEnding +
    '          [--realtime|--warp] [--scale N]' + LineEnding +
    '          [--bench CYCLES]   run a DBRA stress loop and report emulated MHz' + LineEnding +
    'config file: key=value lines (# comments); keys match long options without "--"' + LineEnding +
    'precedence: defaults < config file < command line');
end;

procedure on_frame(m: PMachine);
begin
  Inc(frame_count);
end;

procedure on_audio(m: PMachine; buf: PInt16; n: Integer);
begin
  if g_audio_open then
    BlockWrite(g_audio, buf^, n * SizeOf(Int16));
end;

procedure on_serial_tx(m: PMachine; b: Byte);
begin
  if g_serial_tx_open then
    BlockWrite(g_serial_tx, b, 1);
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

{ strict numeric parse for config files: False on malformed input }
function parse_num_strict(const s: string; out v: Int64): Boolean;
var
  code: Integer;
begin
  if (Length(s) >= 1) and (s[1] = '$') then
    Val(s, v, code)
  else if (Length(s) >= 2) and (s[1] = '0') and ((s[2] = 'x') or (s[2] = 'X')) then
    Val('$' + Copy(s, 3, MaxInt), v, code)
  else
    Val(s, v, code);
  Result := code = 0;
end;

function parse_bool(const s: string; out v: Integer): Boolean;
begin
  if (s = '1') or (s = 'true') or (s = 'yes') or (s = 'on') then
  begin v := 1; Exit(True); end;
  if (s = '0') or (s = 'false') or (s = 'no') or (s = 'off') then
  begin v := 0; Exit(True); end;
  Exit(False);
end;

{ apply one config key=value pair; False on unknown key / bad value }
function config_set(const key, val: string): Boolean;
var
  b: Integer;
  n: Int64;
begin
  Result := True;
  if key = 'pal' then
  begin
    if not parse_bool(val, b) then Exit(False);
    pal := b;
  end
  else if key = 'mono' then
  begin
    if not parse_bool(val, b) then Exit(False);
    mono := b;
  end
  else if key = 'ram' then
  begin
    if not parse_num_strict(val, n) then Exit(False);
    ram := LongWord(n) * 1024;
  end
  else if key = 'rom' then rom := val
  else if key = 'bin' then bin := val
  else if key = 'load' then
  begin
    if not parse_num_strict(val, n) then Exit(False);
    load_addr := LongWord(n);
  end
  else if key = 'floppy0' then fl0 := val
  else if key = 'floppy1' then fl1 := val
  else if key = 'hd' then hd := val
  else if key = 'frames' then
  begin
    if not parse_num_strict(val, n) then Exit(False);
    frames := n;
  end
  else if key = 'cycles' then
  begin
    if not parse_num_strict(val, n) then Exit(False);
    if n < 0 then Exit(False);
    cycles := n;
  end
  else if key = 'ppm' then ppm := val
  else if key = 'audio' then audio := val
  else if key = 'save_state' then save_state := val
  else if key = 'load_state' then load_state := val
  else if key = 'serial_tx' then serial_tx_path := val
  else if key = 'serial_rx' then serial_rx_path := val
  else if key = 'serial_loopback' then
  begin
    if not parse_bool(val, b) then Exit(False);
    serial_loopback := b;
  end
  else if key = 'debug' then
  begin
    if not parse_bool(val, b) then Exit(False);
    if b <> 0 then
      WriteLn(StdErr, 'st-emu: warning: debug=1 ignored (Pascal host has no debugger)');
  end
  else if key = 'realtime' then
  begin
    if not parse_bool(val, b) then Exit(False);
    realtime := b;
  end
  else if key = 'scale' then
  begin
    if not parse_num_strict(val, n) then Exit(False);
    if (n < 1) or (n > MAX_SCALE) then Exit(False);
    scale := n;
  end
  else if key = 'bench' then
  begin
    if not parse_num_strict(val, n) then Exit(False);
    if n < 0 then Exit(False);
    bench := n;
  end
  else
    Exit(False);
end;

procedure load_config(const path: string);
var
  f: TextFile;
  line, key, val: string;
  p, lineno: Integer;
begin
  Assign(f, path);
  {$I-} Reset(f); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn(StdErr, 'st-emu: cannot open config ', path);
    Halt(1);
  end;
  lineno := 0;
  while not Eof(f) do
  begin
    ReadLn(f, line);
    Inc(lineno);
    line := Trim(line);
    if (line = '') or (line[1] = '#') then Continue;
    p := Pos('=', line);
    if p = 0 then
    begin
      WriteLn(StdErr, 'config ', path, ':', lineno, ': expected key=value');
      Close(f);
      Halt(1);
    end;
    key := Trim(Copy(line, 1, p - 1));
    val := Trim(Copy(line, p + 1, MaxInt));
    if not config_set(key, val) then
    begin
      WriteLn(StdErr, 'config ', path, ':', lineno, ': bad key or value: ', key);
      Close(f);
      Halt(1);
    end;
  end;
  Close(f);
end;

{ ---- frame pacer (mirrors HostPacer in src/host.c) ---- }

procedure pacer_init(rt: Integer; frame_seconds: Double);
begin
  pacer_realtime := rt;
  pacer_frame_seconds := frame_seconds;
  clock_gettime(CLOCK_MONOTONIC, @pacer_t0);
  pacer_next := pacer_t0;
end;

procedure pacer_frame;
var
  now, req: timespec_t;
  behind, remain: Double;
begin
  if pacer_realtime = 0 then Exit;
  { advance the deadline by one frame }
  pacer_next.tv_nsec := pacer_next.tv_nsec + Trunc(pacer_frame_seconds * 1e9);
  while pacer_next.tv_nsec >= 1000000000 do
  begin
    pacer_next.tv_nsec := pacer_next.tv_nsec - 1000000000;
    pacer_next.tv_sec := pacer_next.tv_sec + 1;
  end;
  clock_gettime(CLOCK_MONOTONIC, @now);
  behind := (now.tv_sec - pacer_next.tv_sec) +
    (now.tv_nsec - pacer_next.tv_nsec) / 1e9;
  if behind > pacer_frame_seconds then
  begin
    { more than one frame behind: resync instead of spiralling }
    pacer_next := now;
    Exit;
  end;
  if behind < 0 then
  begin
    remain := -behind;
    req.tv_sec := Trunc(remain);
    req.tv_nsec := Trunc((remain - req.tv_sec) * 1e9);
    while (nanosleep(@req, @req) <> 0) and (errno_location^ = EINTR) do
      ;
  end;
end;

function pacer_elapsed: Double;
var
  now: timespec_t;
begin
  clock_gettime(CLOCK_MONOTONIC, @now);
  Result := (now.tv_sec - pacer_t0.tv_sec) +
    (now.tv_nsec - pacer_t0.tv_nsec) / 1e9;
end;

{ ---- integer-scaled PPM dump (mirrors host_write_ppm) ---- }

procedure write_ppm_scaled(mm: PMachine; const path: string; factor: Integer);
var
  f: File;
  hdr: string;
  row: array[0..FB_WIDTH * MAX_SCALE * 3 - 1] of Byte;
  x, y, sx, sy, w, p: Integer;
begin
  if factor < 1 then factor := 1;
  if factor > MAX_SCALE then factor := MAX_SCALE;
  Assign(f, path);
  {$I-} Rewrite(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn(StdErr, 'st-emu: cannot write ppm ', path);
    Exit;
  end;
  w := FB_WIDTH * factor;
  hdr := 'P6' + LineEnding + IntToStr(w) + ' ' +
    IntToStr(FB_HEIGHT * factor) + LineEnding + '255' + LineEnding;
  BlockWrite(f, hdr[1], Length(hdr));
  for y := 0 to FB_HEIGHT - 1 do
  begin
    p := 0;
    for x := 0 to FB_WIDTH - 1 do
      for sx := 0 to factor - 1 do
      begin
        row[p] := mm^.shifter.fb[(y * FB_WIDTH + x) * 4];
        Inc(p);
        row[p] := mm^.shifter.fb[(y * FB_WIDTH + x) * 4 + 1];
        Inc(p);
        row[p] := mm^.shifter.fb[(y * FB_WIDTH + x) * 4 + 2];
        Inc(p);
      end;
    for sy := 0 to factor - 1 do
      BlockWrite(f, row[0], w * 3);
  end;
  Close(f);
end;

var
  i: Integer;
  m: PMachine;
  f: File;
  n: Integer;
  sz: Int64;
  n64: Int64;
  t0, t1: timespec_t;
  wall, emu_mhz: Double;
  cpu_hz, frame_seconds: Double;
  arg, pace_mode: string;
begin
  pal := 1;
  mono := 0;
  ram := 1024 * 1024;
  rom := ''; bin := ''; ppm := ''; audio := '';
  fl0 := ''; fl1 := ''; hd := '';
  save_state := ''; load_state := '';
  serial_tx_path := ''; serial_rx_path := ''; serial_loopback := 0;
  load_addr := 0;
  frames := 5; cycles := 0; bench := 0;
  realtime := 0; scale := 1;

  { pass 1: config files, so the command line always overrides }
  for i := 1 to ParamCount do
    if (ParamStr(i) = '--config') and (i < ParamCount) then
      load_config(ParamStr(i + 1));

  { pass 2: command line }
  i := 1;
  while i <= ParamCount do
  begin
    arg := ParamStr(i);
    if (arg = '--config') and (i + 1 <= ParamCount) then Inc(i)
    else if arg = '--pal' then pal := 1
    else if arg = '--ntsc' then pal := 0
    else if arg = '--mono' then mono := 1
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
    else if (arg = '--serial-tx') and (i + 1 <= ParamCount) then begin Inc(i); serial_tx_path := ParamStr(i); end
    else if (arg = '--serial-rx') and (i + 1 <= ParamCount) then begin Inc(i); serial_rx_path := ParamStr(i); end
    else if arg = '--serial-loopback' then serial_loopback := 1
    else if arg = '--trace' then
    else if arg = '--realtime' then realtime := 1
    else if arg = '--warp' then realtime := 0
    else if (arg = '--scale') and (i + 1 <= ParamCount) then
    begin
      Inc(i);
      if not parse_num_strict(ParamStr(i), n64) then begin usage(ParamStr(0)); Halt(1); end;
      if (n64 < 1) or (n64 > MAX_SCALE) then begin usage(ParamStr(0)); Halt(1); end;
      scale := n64;
    end
    else if (arg = '--bench') and (i + 1 <= ParamCount) then begin Inc(i); bench := StrToInt64Def(ParamStr(i), 0); end
    else begin usage(ParamStr(0)); Halt(1); end;
    Inc(i);
  end;

  m := machine_create(pal, ram);
  m^.machine_mono := mono;  { applied at reset; a loaded state carries its own video mode }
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

  { RS-232 host bridge: host state, so it applies on the load-state path
    too (unlike rom/bin/floppy options) }
  g_serial_tx_open := False;
  if serial_tx_path <> '' then
  begin
    Assign(g_serial_tx, serial_tx_path);
    {$I-} Reset(g_serial_tx, 1); {$I+}
    if IOResult <> 0 then
    begin
      { does not exist yet: create it }
      {$I-} Rewrite(g_serial_tx, 1); {$I+}
      if IOResult <> 0 then
      begin
        WriteLn(StdErr, 'st-emu: cannot open serial-tx ', serial_tx_path);
        Halt(1);
      end;
    end
    else
      Seek(g_serial_tx, FileSize(g_serial_tx));  { append like C "ab" }
    g_serial_tx_open := True;
    m^.serial_tx := @on_serial_tx;
  end;
  if serial_rx_path <> '' then
  begin
    Assign(m^.serial_rx_file, serial_rx_path);
    {$I-} Reset(m^.serial_rx_file, 1); {$I+}
    if IOResult <> 0 then
    begin
      WriteLn(StdErr, 'st-emu: cannot open serial-rx ', serial_rx_path);
      Halt(1);
    end;
    m^.serial_rx_open := 1;
    m^.serial_rx_pos := 0;  { deliver from the start of the file }
  end;
  if serial_loopback <> 0 then m^.serial_loopback := 1;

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

  cpu_hz := CPU_HZ_PAL;
  if m^.machine_pal = 0 then cpu_hz := CPU_HZ_NTSC;
  frame_seconds := machine_frame_cycles(m) / cpu_hz;

  if cycles > 0 then
  begin
    machine_run(m, QWord(cycles));
    WriteLn(StdErr, 'ran ' + IntToStr(m^.cycles) + ' cycles, ' +
      IntToStr(frame_count) + ' frames, pc=' + IntToHex(m^.cpu.pc, 6));
  end
  else
  begin
    pacer_init(realtime, frame_seconds);
    for i := 1 to frames do
    begin
      machine_run_frame(m);
      pacer_frame;
    end;
    wall := pacer_elapsed;
    WriteLn(StdErr, 'ran ' + IntToStr(m^.cycles) + ' cycles, ' +
      IntToStr(frame_count) + ' frames, pc=' + IntToHex(m^.cpu.pc, 6));
    if (frames > 0) and (wall > 0) then
    begin
      if realtime <> 0 then pace_mode := 'realtime' else pace_mode := 'warp';
      WriteLn(StdErr, 'pace: ' + pace_mode + ', ' + Format('%.3f', [wall]) +
        ' s wall, ' + Format('%.1f', [frames / wall]) + ' fps (target ' +
        Format('%.2f', [1.0 / frame_seconds]) + ' Hz)');
    end;
  end;

  if ppm <> '' then
    write_ppm_scaled(m, ppm, scale);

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
  if g_serial_tx_open then
    Close(g_serial_tx);
  machine_destroy(m);
end.
