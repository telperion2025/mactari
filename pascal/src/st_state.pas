{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ st_state.pas — full machine save states.  Ported from src/state.c.
  Format: little-endian, versioned, field-by-field (no raw struct dumps) so
  the C and Pascal implementations produce byte-identical files.  See
  include/state.h for the encoding rules; the field order here must match
  state_serialize/state_parse in src/state.c exactly. }
unit st_state;

{$mode objfpc}{$H+}
{$Q-} { FNV-1a relies on wrapping QWord multiplication }

interface

uses
  st_types, st_sys, st_machine, st_fdc;

const
  STATE_VERSION = 3;

function machine_state_size(m: PMachine): SizeInt;
function machine_state_write(m: PMachine; buf: PByte; cap: SizeInt): Integer;
function machine_state_read(m: PMachine; buf: PByte; len: SizeInt): Integer;
function machine_save_state(m: PMachine; const path: string): Integer;
function machine_load_state(m: PMachine; const path: string): Integer;
function machine_state_hash(m: PMachine): QWord;
function machine_fb_hash(m: PMachine): QWord;

implementation

const
  FB_BYTES = 640 * 400 * 4;
  U64_NONE = QWord($FFFFFFFFFFFFFFFF);
  STATE_MAGIC: array[0..3] of Byte = (Ord('S'), Ord('T'), Ord('S'), Ord('T'));

type
  PSW = ^TSW;
  TSW = record
    buf: PByte;
    cap: SizeInt;
    len: SizeInt;
  end;
  PSR = ^TSR;
  TSR = record
    buf: PByte;
    len: SizeInt;
    pos: SizeInt;
    err: Integer;
  end;

procedure w_bytes(w: PSW; p: Pointer; n: SizeInt);
begin
  if (w^.buf <> nil) and (w^.len + n <= w^.cap) then
    Move(p^, w^.buf[w^.len], n);
  w^.len := w^.len + n;
end;

procedure w_u32(w: PSW; v: LongWord);
var
  b: array[0..3] of Byte;
begin
  b[0] := Byte(v); b[1] := Byte(v shr 8); b[2] := Byte(v shr 16); b[3] := Byte(v shr 24);
  w_bytes(w, @b[0], 4);
end;

procedure w_u64(w: PSW; v: QWord);
var
  b: array[0..7] of Byte;
  i: Integer;
begin
  for i := 0 to 7 do b[i] := Byte(v shr (8 * i));
  w_bytes(w, @b[0], 8);
end;

procedure w_u16(w: PSW; v: Word);
var
  b: array[0..1] of Byte;
begin
  b[0] := Byte(v); b[1] := Byte(v shr 8);
  w_bytes(w, @b[0], 2);
end;

procedure r_bytes(r: PSR; p: Pointer; n: SizeInt);
begin
  if (r^.err <> 0) or (r^.pos + n > r^.len) then begin r^.err := 1; Exit; end;
  Move(r^.buf[r^.pos], p^, n);
  r^.pos := r^.pos + n;
end;

function r_u32(r: PSR): LongWord;
var
  b: array[0..3] of Byte;
begin
  FillChar(b, SizeOf(b), 0);
  r_bytes(r, @b[0], 4);
  Result := LongWord(b[0]) or (LongWord(b[1]) shl 8) or
            (LongWord(b[2]) shl 16) or (LongWord(b[3]) shl 24);
end;

function r_u64(r: PSR): QWord;
var
  b: array[0..7] of Byte;
  i: Integer;
begin
  FillChar(b, SizeOf(b), 0);
  r_bytes(r, @b[0], 8);
  Result := 0;
  for i := 0 to 7 do Result := Result or (QWord(b[i]) shl (8 * i));
end;

function r_u16(r: PSR): Word;
var
  b: array[0..1] of Byte;
begin
  FillChar(b, SizeOf(b), 0);
  r_bytes(r, @b[0], 2);
  Result := Word(b[0]) or (Word(b[1]) shl 8);
end;

{ write a Pascal string as a fixed 512-byte zero-padded field }
procedure w_name512(w: PSW; const s: string);
var
  b: array[0..511] of Byte;
  n: SizeInt;
begin
  FillChar(b, SizeOf(b), 0);
  n := Length(s);
  if n > 511 then n := 511;
  if n > 0 then Move(s[1], b[0], n);
  w_bytes(w, @b[0], 512);
end;

{ read a fixed 512-byte field into a Pascal string (up to first NUL) }
procedure r_name512(r: PSR; out s: string);
var
  b: array[0..511] of Byte;
  n: Integer;
begin
  r_bytes(r, @b[0], 512);
  n := 0;
  while (n < 512) and (b[n] <> 0) do Inc(n);
  SetLength(s, n);
  if n > 0 then Move(b[0], s[1], n);
end;

function state_serialize(m: PMachine; buf: PByte; cap: SizeInt): SizeInt;
var
  w: TSW;
  c: PM68k;
  s: PShifter;
  f: PMfp;
  p: PPsg;
  d: PFdc;
  k: PIkbd;
  bl: PBlitter;
  i: Integer;
  bits: QWord;
  pos: QWord;
begin
  w.buf := buf; w.cap := cap; w.len := 0;
  w_bytes(@w, @STATE_MAGIC[0], 4);
  w_u32(@w, STATE_VERSION);

  { machine }
  w_u64(@w, m^.cycles);
  w_u32(@w, m^.ram_size);
  w_bytes(@w, m^.ram, m^.ram_size);
  w_u32(@w, m^.rom_size);
  w_u32(@w, m^.rom_base);
  w_u32(@w, LongWord(m^.rom_loaded));
  w_bytes(@w, @m^.rom[0], ROM_SIZE);
  w_u32(@w, LongWord(m^.machine_pal));
  w_u32(@w, LongWord(m^.low_rom_overlay));
  w_u32(@w, LongWord(m^.st_mmu_config));
  w_u32(@w, LongWord(m^.bus_error_pending));
  w_u32(@w, m^.bus_error_addr);
  w_u32(@w, LongWord(m^.bus_error_write));
  w_u32(@w, LongWord(m^.bus_error_size));

  { cpu }
  c := @m^.cpu;
  for i := 0 to 7 do w_u32(@w, c^.d[i]);
  for i := 0 to 7 do w_u32(@w, c^.a[i]);
  w_u32(@w, c^.usp);
  w_u32(@w, c^.ssp);
  w_u32(@w, c^.pc);
  w_u32(@w, c^.insn_pc);
  w_u32(@w, LongWord(c^.sr));
  w_u32(@w, LongWord(c^.stopped));
  w_u32(@w, LongWord(c^.halted));
  w_u64(@w, c^.cycles);
  w_u32(@w, LongWord(c^.ipl));

  { shifter }
  s := @m^.shifter;
  for i := 0 to 15 do w_u16(@w, s^.palette[i]);
  w_u32(@w, LongWord(s^.resolution));
  w_u32(@w, LongWord(s^.sync));
  w_u32(@w, LongWord(s^.line_offset));
  w_u32(@w, s^.base);
  w_u32(@w, LongWord(s^.line));
  w_u32(@w, LongWord(s^.cycle_in_line));
  w_u32(@w, LongWord(s^.frame));
  w_u32(@w, LongWord(s^.mono));
  w_u32(@w, LongWord(s^.de));
  w_u32(@w, LongWord(s^.hbl));
  w_u32(@w, LongWord(s^.vbl));
  w_u32(@w, LongWord(s^.vbl_pending));
  w_bytes(@w, @s^.fb[0], FB_BYTES);

  { mfp }
  f := @m^.mfp;
  w_bytes(@w, @f^.reg[0], 64);
  for i := 0 to 3 do w_u16(@w, f^.tdr[i]);
  w_u16(@w, f^.tcr);
  for i := 0 to 3 do w_u32(@w, LongWord(f^.tcount[i]));
  w_u32(@w, LongWord(f^.gpddr));
  w_u32(@w, LongWord(f^.gpireg));
  w_u32(@w, LongWord(f^.gpip_state));
  w_u64(@w, f^.next_timer_evt);
  w_u32(@w, LongWord(f^.irq_line));
  Move(f^.mfp_acc, bits, 8); { IEEE-754 double, bit-exact }
  w_u64(@w, bits);
  for i := 0 to 3 do w_u32(@w, LongWord(f^.psc[i]));

  { psg }
  p := @m^.psg;
  w_bytes(@w, @p^.reg[0], 16);
  w_u32(@w, LongWord(p^.selected));
  for i := 0 to 2 do w_u32(@w, p^.tone_cnt[i]);
  for i := 0 to 2 do w_u32(@w, LongWord(p^.tone_out[i]));
  w_u32(@w, p^.noise_cnt);
  w_u32(@w, p^.noise_lfsr);
  w_u32(@w, LongWord(p^.noise_out));
  w_u32(@w, p^.env_cnt);
  w_u32(@w, LongWord(p^.env_shape));
  w_u32(@w, LongWord(p^.env_pos));
  w_u32(@w, LongWord(p^.env_holding));
  w_u32(@w, p^.env_period);
  w_u32(@w, LongWord(p^.env_dir));
  w_u64(@w, p^.last_tick);
  w_u32(@w, LongWord(Word(p^.sample_acc)));
  w_u32(@w, LongWord(p^.samples_since_host));
  for i := 0 to 4095 do w_u16(@w, Word(p^.out_buf[i]));
  w_u32(@w, LongWord(p^.out_n));

  { fdc: image names + positions first so load can re-open before scalars }
  d := @m^.fdc;
  for i := 0 to 1 do
  begin
    w_name512(@w, d^.img_name[i]);
    if d^.present[i] <> 0 then pos := QWord(FilePos(d^.img[i])) else pos := U64_NONE;
    w_u64(@w, pos);
  end;
  w_name512(@w, d^.hd_name);
  if d^.hd_name <> '' then pos := QWord(FilePos(d^.hd_img)) else pos := U64_NONE;
  w_u64(@w, pos);
  w_u32(@w, LongWord(d^.cmd)); w_u32(@w, LongWord(d^.status));
  w_u32(@w, LongWord(d^.track)); w_u32(@w, LongWord(d^.sector));
  w_u32(@w, LongWord(d^.data));
  w_u32(@w, LongWord(d^.cmd_sel));
  w_u32(@w, LongWord(d^.motor));
  w_u32(@w, LongWord(d^.irq));
  w_u32(@w, LongWord(d^.drq));
  for i := 0 to 1 do w_u32(@w, LongWord(d^.present[i]));
  w_u32(@w, LongWord(d^.cur_drive));
  w_u32(@w, LongWord(d^.cur_side));
  w_u32(@w, LongWord(d^.selected));
  for i := 0 to 1 do w_u64(@w, QWord(d^.track_pos[i]));
  for i := 0 to 1 do w_u32(@w, LongWord(d^.geom_spt[i]));
  for i := 0 to 1 do w_u32(@w, LongWord(d^.geom_heads[i]));
  for i := 0 to 1 do w_u32(@w, LongWord(d^.geom_tracks[i]));
  w_u32(@w, d^.dma_addr);
  w_u32(@w, LongWord(d^.dma_mode));
  w_u32(@w, LongWord(d^.sector_count));
  w_u32(@w, LongWord(d^.dma_dir));
  w_u32(@w, LongWord(d^.dma_active));
  w_bytes(@w, @d^.acsi_cmd[0], 10);
  w_u32(@w, LongWord(d^.acsi_len));
  w_u32(@w, LongWord(d^.acsi_state));
  w_bytes(@w, @d^.acsi_buf[0], 1024);
  w_u32(@w, LongWord(d^.acsi_buf_len));
  w_u32(@w, LongWord(d^.acsi_buf_pos));
  w_u64(@w, d^.cmd_done_cycle);
  w_u32(@w, LongWord(d^.pending_cmd));
  w_u32(@w, LongWord(d^.sector_bytes_left));
  w_u64(@w, d^.byte_cycle);

  { ikbd }
  k := @m^.ikbd;
  w_u32(@w, LongWord(k^.ctrl));
  w_u32(@w, LongWord(k^.status));
  w_bytes(@w, @k^.rx_buf[0], IKBD_BUF);
  w_u32(@w, LongWord(k^.rx_n));
  w_bytes(@w, @k^.tx_buf[0], IKBD_BUF);
  w_u32(@w, LongWord(k^.tx_n));
  w_u32(@w, LongWord(k^.irq));
  w_u32(@w, LongWord(k^.mouse_x));
  w_u32(@w, LongWord(k^.mouse_y));
  w_u32(@w, LongWord(k^.mouse_buttons));
  for i := 0 to 1 do w_u32(@w, LongWord(k^.joy[i]));
  for i := 0 to 1 do w_u32(@w, LongWord(k^.joy_buttons[i]));
  w_u32(@w, LongWord(k^.abs_mode));
  w_u32(@w, LongWord(k^.abs_x));
  w_u32(@w, LongWord(k^.abs_y));
  w_u32(@w, LongWord(k^.abs_max_x));
  w_u32(@w, LongWord(k^.abs_max_y));
  for i := 0 to 5 do w_u32(@w, LongWord(k^.clock[i]));
  w_bytes(@w, @k^.pending[0], 32);
  w_u32(@w, LongWord(k^.pending_n));
  w_bytes(@w, @k^.host_keys[0], 128);
  w_u32(@w, LongWord(k^.host_keys_n));

  { blitter }
  bl := @m^.blitter;
  for i := 0 to 15 do w_u16(@w, bl^.halftone[i]);
  w_u32(@w, LongWord(Word(bl^.src_x_incr)));
  w_u32(@w, LongWord(Word(bl^.src_y_incr)));
  w_u32(@w, bl^.src_addr);
  w_u32(@w, LongWord(bl^.endmask_1));
  w_u32(@w, LongWord(bl^.endmask_2));
  w_u32(@w, LongWord(bl^.endmask_3));
  w_u32(@w, LongWord(Word(bl^.dst_x_incr)));
  w_u32(@w, LongWord(Word(bl^.dst_y_incr)));
  w_u32(@w, bl^.dst_addr);
  w_u32(@w, LongWord(bl^.x_count));
  w_u32(@w, LongWord(bl^.y_count));
  w_u32(@w, LongWord(bl^.hop));
  w_u32(@w, LongWord(bl^.op));
  w_u32(@w, LongWord(bl^.status));
  w_u32(@w, LongWord(bl^.skew));
  w_u32(@w, LongWord(bl^.done_pulse));

  { event queue: only nil callbacks exist today (no sched_add callers) }
  w_u32(@w, LongWord(m^.ev_count));
  for i := 0 to m^.ev_count - 1 do
  begin
    if m^.ev[i].fn <> nil then Exit(0); { unsupported: abort the save }
    w_u64(@w, m^.ev[i].cycle);
    w_u32(@w, 0); { fn id 0 = nil }
    w_u32(@w, LongWord(m^.ev[i].data));
  end;

  { usart (v2 tail) }
  w_u32(@w, LongWord(f^.rsr));
  w_u32(@w, LongWord(f^.tsr));
  w_u32(@w, LongWord(f^.rx_data));
  w_u32(@w, LongWord(f^.rx_full));
  w_u32(@w, LongWord(f^.tx_pending));
  w_u32(@w, LongWord(f^.tx_data));
  Move(f^.tx_timer, bits, 8); { IEEE-754 double, bit-exact }
  w_u64(@w, bits);
  { usart baud-accurate clocking (v3 tail) }
  w_u32(@w, LongWord(f^.tx_bitmode));
  w_u32(@w, LongWord(f^.tx_bits));
  w_u32(@w, LongWord(f^.tx_bits_needed));
  w_u32(@w, LongWord(f^.usart_div));
  w_u32(@w, LongWord(f^.rx_pend));
  w_u32(@w, LongWord(f^.rx_bits));
  w_u32(@w, LongWord(f^.rx_bits_needed));
  w_u32(@w, LongWord(f^.rx_pend_data));
  Result := w.len;
end;

function machine_state_size(m: PMachine): SizeInt;
begin
  Result := state_serialize(m, nil, 0);
end;

function machine_state_write(m: PMachine; buf: PByte; cap: SizeInt): Integer;
var
  need: SizeInt;
begin
  need := state_serialize(m, nil, 0);
  if (need = 0) or (cap < need) then Exit(-1);
  if state_serialize(m, buf, cap) = need then Result := 0 else Result := -1;
end;

function state_parse(m: PMachine; buf: PByte; len: SizeInt): Integer;
var
  r: TSR;
  magic: array[0..3] of Byte;
  c: PM68k;
  s: PShifter;
  f: PMfp;
  p: PPsg;
  d: PFdc;
  k: PIkbd;
  bl: PBlitter;
  i: Integer;
  ram_size: LongWord;
  bits: QWord;
  img_name: array[0..1] of string;
  hd_name: string;
  img_pos: array[0..1] of QWord;
  hd_pos: QWord;
  ev_count: Integer;
  cycle: QWord;
  fn_id, data: LongWord;
  version: LongWord;
begin
  r.buf := buf; r.len := len; r.pos := 0; r.err := 0;
  r_bytes(@r, @magic[0], 4);
  if (r.err <> 0) or (magic[0] <> Ord('S')) or (magic[1] <> Ord('T')) or
     (magic[2] <> Ord('S')) or (magic[3] <> Ord('T')) then Exit(-1);
  version := r_u32(@r);
  if (version <> 1) and (version <> 2) and (version <> STATE_VERSION) then Exit(-1);

  m^.cycles := r_u64(@r);
  ram_size := r_u32(@r);
  if ram_size > m^.ram_size then Exit(-1); { target machine too small }
  m^.ram_size := ram_size;
  r_bytes(@r, m^.ram, ram_size);
  m^.rom_size := r_u32(@r);
  m^.rom_base := r_u32(@r);
  m^.rom_loaded := Integer(r_u32(@r));
  r_bytes(@r, @m^.rom[0], ROM_SIZE);
  m^.machine_pal := Integer(r_u32(@r));
  m^.low_rom_overlay := Integer(r_u32(@r));
  m^.st_mmu_config := Byte(r_u32(@r));
  m^.bus_error_pending := Integer(r_u32(@r));
  m^.bus_error_addr := r_u32(@r);
  m^.bus_error_write := Integer(r_u32(@r));
  m^.bus_error_size := Integer(r_u32(@r));

  c := @m^.cpu;
  for i := 0 to 7 do c^.d[i] := r_u32(@r);
  for i := 0 to 7 do c^.a[i] := r_u32(@r);
  c^.usp := r_u32(@r);
  c^.ssp := r_u32(@r);
  c^.pc := r_u32(@r);
  c^.insn_pc := r_u32(@r);
  c^.sr := Word(r_u32(@r));
  c^.stopped := Integer(r_u32(@r));
  c^.halted := Integer(r_u32(@r));
  c^.cycles := r_u64(@r);
  c^.ipl := Integer(r_u32(@r));

  s := @m^.shifter;
  for i := 0 to 15 do s^.palette[i] := r_u16(@r);
  s^.resolution := Byte(r_u32(@r));
  s^.sync := Word(r_u32(@r));
  s^.line_offset := Byte(r_u32(@r));
  s^.base := r_u32(@r);
  s^.line := Integer(r_u32(@r));
  s^.cycle_in_line := Integer(r_u32(@r));
  s^.frame := Integer(r_u32(@r));
  s^.mono := Integer(r_u32(@r));
  s^.de := Integer(r_u32(@r));
  s^.hbl := Integer(r_u32(@r));
  s^.vbl := Integer(r_u32(@r));
  s^.vbl_pending := Integer(r_u32(@r));
  r_bytes(@r, @s^.fb[0], FB_BYTES);

  f := @m^.mfp;
  r_bytes(@r, @f^.reg[0], 64);
  for i := 0 to 3 do f^.tdr[i] := r_u16(@r);
  f^.tcr := r_u16(@r);
  for i := 0 to 3 do f^.tcount[i] := Integer(r_u32(@r));
  f^.gpddr := Byte(r_u32(@r));
  f^.gpireg := Byte(r_u32(@r));
  f^.gpip_state := Integer(r_u32(@r));
  f^.next_timer_evt := r_u64(@r);
  f^.irq_line := Integer(r_u32(@r));
  bits := r_u64(@r);
  Move(bits, f^.mfp_acc, 8);
  for i := 0 to 3 do f^.psc[i] := Integer(r_u32(@r));

  p := @m^.psg;
  r_bytes(@r, @p^.reg[0], 16);
  p^.selected := Integer(r_u32(@r));
  for i := 0 to 2 do p^.tone_cnt[i] := r_u32(@r);
  for i := 0 to 2 do p^.tone_out[i] := Integer(r_u32(@r));
  p^.noise_cnt := r_u32(@r);
  p^.noise_lfsr := r_u32(@r);
  p^.noise_out := Integer(r_u32(@r));
  p^.env_cnt := r_u32(@r);
  p^.env_shape := Integer(r_u32(@r));
  p^.env_pos := Integer(r_u32(@r));
  p^.env_holding := Integer(r_u32(@r));
  p^.env_period := r_u32(@r);
  p^.env_dir := Integer(r_u32(@r));
  p^.last_tick := r_u64(@r);
  p^.sample_acc := SmallInt(Word(r_u32(@r)));
  p^.samples_since_host := Integer(r_u32(@r));
  for i := 0 to 4095 do p^.out_buf[i] := SmallInt(r_u16(@r));
  p^.out_n := Integer(r_u32(@r));

  d := @m^.fdc;
  for i := 0 to 1 do begin r_name512(@r, img_name[i]); img_pos[i] := r_u64(@r); end;
  r_name512(@r, hd_name);
  hd_pos := r_u64(@r);
  { re-open images before loading scalars (open detects geometry, which the
    saved scalars then overwrite with the authoritative values) }
  for i := 0 to 1 do
  begin
    if d^.present[i] <> 0 then begin Close(d^.img[i]); d^.present[i] := 0; end;
    if (img_name[i] <> '') and (img_pos[i] <> U64_NONE) then
    begin
      if fdc_open_image(m, i, img_name[i]) = 0 then
        Seek(d^.img[i], Int64(img_pos[i]));
    end;
  end;
  if d^.hd_name <> '' then Close(d^.hd_img);
  d^.hd_name := '';
  if (hd_name <> '') and (hd_pos <> U64_NONE) then
  begin
    if fdc_open_hd(m, hd_name) = 0 then
      Seek(d^.hd_img, Int64(hd_pos));
  end;
  d^.cmd := Byte(r_u32(@r)); d^.status := Byte(r_u32(@r));
  d^.track := Byte(r_u32(@r)); d^.sector := Byte(r_u32(@r));
  d^.data := Byte(r_u32(@r));
  d^.cmd_sel := Integer(r_u32(@r));
  d^.motor := Integer(r_u32(@r));
  d^.irq := Integer(r_u32(@r));
  d^.drq := Integer(r_u32(@r));
  for i := 0 to 1 do d^.present[i] := Integer(r_u32(@r));
  d^.cur_drive := Integer(r_u32(@r));
  d^.cur_side := Integer(r_u32(@r));
  d^.selected := Integer(r_u32(@r));
  for i := 0 to 1 do d^.track_pos[i] := Int64(r_u64(@r));
  for i := 0 to 1 do d^.geom_spt[i] := Integer(r_u32(@r));
  for i := 0 to 1 do d^.geom_heads[i] := Integer(r_u32(@r));
  for i := 0 to 1 do d^.geom_tracks[i] := Integer(r_u32(@r));
  d^.dma_addr := r_u32(@r);
  d^.dma_mode := Word(r_u32(@r));
  d^.sector_count := Word(r_u32(@r));
  d^.dma_dir := Integer(r_u32(@r));
  d^.dma_active := Integer(r_u32(@r));
  r_bytes(@r, @d^.acsi_cmd[0], 10);
  d^.acsi_len := Integer(r_u32(@r));
  d^.acsi_state := Integer(r_u32(@r));
  r_bytes(@r, @d^.acsi_buf[0], 1024);
  d^.acsi_buf_len := Integer(r_u32(@r));
  d^.acsi_buf_pos := Integer(r_u32(@r));
  d^.cmd_done_cycle := r_u64(@r);
  d^.pending_cmd := Integer(r_u32(@r));
  d^.sector_bytes_left := Integer(r_u32(@r));
  d^.byte_cycle := r_u64(@r);

  k := @m^.ikbd;
  k^.ctrl := Byte(r_u32(@r));
  k^.status := Byte(r_u32(@r));
  r_bytes(@r, @k^.rx_buf[0], IKBD_BUF);
  k^.rx_n := Integer(r_u32(@r));
  r_bytes(@r, @k^.tx_buf[0], IKBD_BUF);
  k^.tx_n := Integer(r_u32(@r));
  k^.irq := Integer(r_u32(@r));
  k^.mouse_x := Integer(r_u32(@r));
  k^.mouse_y := Integer(r_u32(@r));
  k^.mouse_buttons := Integer(r_u32(@r));
  for i := 0 to 1 do k^.joy[i] := Integer(r_u32(@r));
  for i := 0 to 1 do k^.joy_buttons[i] := Integer(r_u32(@r));
  k^.abs_mode := Integer(r_u32(@r));
  k^.abs_x := Integer(r_u32(@r));
  k^.abs_y := Integer(r_u32(@r));
  k^.abs_max_x := Integer(r_u32(@r));
  k^.abs_max_y := Integer(r_u32(@r));
  for i := 0 to 5 do k^.clock[i] := Integer(r_u32(@r));
  r_bytes(@r, @k^.pending[0], 32);
  k^.pending_n := Integer(r_u32(@r));
  r_bytes(@r, @k^.host_keys[0], 128);
  k^.host_keys_n := Integer(r_u32(@r));

  bl := @m^.blitter;
  for i := 0 to 15 do bl^.halftone[i] := r_u16(@r);
  bl^.src_x_incr := SmallInt(Word(r_u32(@r)));
  bl^.src_y_incr := SmallInt(Word(r_u32(@r)));
  bl^.src_addr := r_u32(@r);
  bl^.endmask_1 := Word(r_u32(@r));
  bl^.endmask_2 := Word(r_u32(@r));
  bl^.endmask_3 := Word(r_u32(@r));
  bl^.dst_x_incr := SmallInt(Word(r_u32(@r)));
  bl^.dst_y_incr := SmallInt(Word(r_u32(@r)));
  bl^.dst_addr := r_u32(@r);
  bl^.x_count := Word(r_u32(@r));
  bl^.y_count := Word(r_u32(@r));
  bl^.hop := Byte(r_u32(@r));
  bl^.op := Byte(r_u32(@r));
  bl^.status := Byte(r_u32(@r));
  bl^.skew := Byte(r_u32(@r));
  bl^.done_pulse := Integer(r_u32(@r));

  ev_count := Integer(r_u32(@r));
  if (ev_count < 0) or (ev_count > 256) then Exit(-1);
  m^.ev_count := 0;
  for i := 0 to ev_count - 1 do
  begin
    cycle := r_u64(@r);
    fn_id := r_u32(@r);
    data := r_u32(@r);
    if fn_id <> 0 then Exit(-1); { no registered event callbacks }
    m^.ev[m^.ev_count].cycle := cycle;
    m^.ev[m^.ev_count].fn := nil;
    m^.ev[m^.ev_count].data := Integer(data);
    Inc(m^.ev_count);
  end;

  { usart (v2 tail; v1 files get power-on defaults) }
  if version >= 2 then
  begin
    f^.rsr := Byte(r_u32(@r));
    f^.tsr := Byte(r_u32(@r));
    f^.rx_data := Byte(r_u32(@r));
    f^.rx_full := Integer(r_u32(@r));
    f^.tx_pending := Integer(r_u32(@r));
    f^.tx_data := Byte(r_u32(@r));
    bits := r_u64(@r);
    Move(bits, f^.tx_timer, 8);
  end
  else
  begin
    f^.rsr := 0;
    f^.tsr := MFP_TSR_EMPTY;
    f^.rx_data := 0;
    f^.rx_full := 0;
    f^.tx_pending := 0;
    f^.tx_data := 0;
    f^.tx_timer := 0.0;
  end;
  { usart baud-accurate clocking (v3 tail; older files get defaults) }
  if version >= 3 then
  begin
    f^.tx_bitmode := Integer(r_u32(@r));
    f^.tx_bits := Integer(r_u32(@r));
    f^.tx_bits_needed := Integer(r_u32(@r));
    f^.usart_div := Integer(r_u32(@r));
    f^.rx_pend := Integer(r_u32(@r));
    f^.rx_bits := Integer(r_u32(@r));
    f^.rx_bits_needed := Integer(r_u32(@r));
    f^.rx_pend_data := Byte(r_u32(@r));
  end
  else
  begin
    f^.tx_bitmode := 0;
    f^.tx_bits := 0;
    f^.tx_bits_needed := 0;
    f^.usart_div := 0;
    f^.rx_pend := 0;
    f^.rx_bits := 0;
    f^.rx_bits_needed := 0;
    f^.rx_pend_data := 0;
  end;

  if (r.err <> 0) or (r.pos <> r.len) then Exit(-1);
  machine_relink_hooks(m);
  Result := 0;
end;

function machine_state_read(m: PMachine; buf: PByte; len: SizeInt): Integer;
var
  tmp: PMachine;
begin
  { transactional via double parse: validate into a temporary machine first
    (avoids record-copy subtleties with managed string/File fields), then
    parse into the real machine — the second parse cannot fail }
  tmp := machine_create(m^.machine_pal, m^.ram_size);
  if tmp = nil then Exit(-1);
  if state_parse(tmp, buf, len) <> 0 then
  begin
    machine_destroy(tmp);
    Exit(-1);
  end;
  machine_destroy(tmp);
  Result := state_parse(m, buf, len);
end;

function machine_save_state(m: PMachine; const path: string): Integer;
var
  need: SizeInt;
  buf: PByte;
  f: File;
  rc: Integer;
begin
  need := machine_state_size(m);
  if need = 0 then Exit(-1);
  GetMem(buf, need);
  rc := machine_state_write(m, buf, need);
  if rc = 0 then
  begin
    Assign(f, path);
    {$I-} Rewrite(f, 1); {$I+}
    if IOResult <> 0 then rc := -1
    else begin
      BlockWrite(f, buf^, need);
      if IOResult <> 0 then rc := -1;
      Close(f);
    end;
  end;
  FreeMem(buf);
  Result := rc;
end;

function machine_load_state(m: PMachine; const path: string): Integer;
var
  f: File;
  sz: Int64;
  buf: PByte;
  rc: Integer;
  n: SizeInt;
begin
  Assign(f, path);
  {$I-} Reset(f, 1); {$I+}
  if IOResult <> 0 then Exit(-1);
  sz := FileSize(f);
  if sz <= 0 then begin Close(f); Exit(-1); end;
  GetMem(buf, sz);
  BlockRead(f, buf^, sz, n);
  Close(f);
  if n <> sz then begin FreeMem(buf); Exit(-1); end;
  rc := machine_state_read(m, buf, sz);
  FreeMem(buf);
  Result := rc;
end;

function machine_state_hash(m: PMachine): QWord;
var
  need: SizeInt;
  buf: PByte;
  h: QWord;
  i: SizeInt;
begin
  need := machine_state_size(m);
  if need = 0 then Exit(0);
  GetMem(buf, need);
  h := QWord($cbf29ce484222325);
  if machine_state_write(m, buf, need) = 0 then
  begin
    for i := 0 to need - 1 do
    begin
      h := h xor QWord(buf[i]);
      h := h * QWord($100000001b3);
    end;
  end
  else h := 0;
  FreeMem(buf);
  Result := h;
end;

function machine_fb_hash(m: PMachine): QWord;
var
  h: QWord;
  i: SizeInt;
begin
  h := QWord($cbf29ce484222325);
  for i := 0 to FB_BYTES - 1 do
  begin
    h := h xor QWord(m^.shifter.fb[i]);
    h := h * QWord($100000001b3);
  end;
  Result := h;
end;

end.
