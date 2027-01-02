{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ test_fdc.pas — WD1772 + DMA read sector from .ST, .MSA and .STX images.
  Ported from tests/test_fdc.c }
program test_fdc;

{$mode objfpc}{$H+}

uses
  SysUtils, st_types, st_sys, st_machine, st_fdc, st_state;

var
  failures: Integer = 0;

procedure Check(cond: Boolean; const what: string);
begin
  if not cond then
  begin
    WriteLn('FAIL: ' + what);
    Inc(failures);
  end;
end;

{ TOS-style sector read: select side/drive via PSG port A, program the
  DMA address (mid byte), track/sector registers, issue READ SECTOR. }
procedure fdc_read_sector(m: PMachine; porta, track, sector, dma_mid: Integer);
begin
  fdc_set_porta(m, porta);
  fdc_write(m, $FF8609, $00);
  fdc_write(m, $FF860B, Word(dma_mid));
  fdc_write(m, $FF860D, $00);
  fdc_write(m, $FF8606, $82); fdc_write(m, $FF8604, Word(track));
  fdc_write(m, $FF8606, $84); fdc_write(m, $FF8604, Word(sector));
  fdc_write(m, $FF8606, $80); fdc_write(m, $FF8604, $80);
  { precise timing: rotational latency up to one revolution (~1.6M
    cycles) + 512 bytes at 32 us/byte (~257 cycles each) + slack }
  machine_run(m, 3000000);
end;

{ ---- precise FDC timing (DEVLOG §20) ---- }
{ issue a command and run until the FDC IRQ fires; returns cycles used }
function cmd_wait_irq(m: PMachine; cmd: Byte; guard: QWord): QWord;
var
  t0: QWord;
begin
  m^.fdc.irq := 0;
  fdc_write(m, $FF8606, $80);
  fdc_write(m, $FF8604, cmd);
  t0 := m^.cycles;
  while (m^.fdc.irq = 0) and (m^.cycles - t0 < guard) do
    machine_run(m, 256);
  Result := m^.cycles - t0;
end;

{ ---- STX (Pasti) image support (DEVLOG §21) ---- }
procedure put16le(var f: File; v: Integer);
var
  b: array[0..1] of Byte;
begin
  b[0] := Byte(v and $FF);
  b[1] := Byte((v shr 8) and $FF);
  BlockWrite(f, b[0], 2);
end;

procedure put32le(var f: File; v: LongWord);
var
  b: array[0..3] of Byte;
begin
  b[0] := Byte(v and $FF);
  b[1] := Byte((v shr 8) and $FF);
  b[2] := Byte((v shr 16) and $FF);
  b[3] := Byte((v shr 24) and $FF);
  BlockWrite(f, b[0], 4);
end;

procedure stx_file_header(var f: File; track_count: Integer);
var
  magic: array[0..3] of Byte;
  b: Byte;
begin
  magic[0] := $52; magic[1] := $53; magic[2] := $59; magic[3] := 0;
  BlockWrite(f, magic[0], 4);
  put16le(f, 3);          { version }
  put16le(f, 1);          { tool: Pasti }
  put16le(f, 0);          { reserved }
  b := Byte(track_count);
  BlockWrite(f, b, 1);
  b := 2;                   { revision }
  BlockWrite(f, b, 1);
  put32le(f, 0);          { reserved }
end;

{ simple track: flags=0, sector data follows the header directly }
procedure stx_simple_track(var f: File; cyl, side, spt: Integer; first: Byte);
var
  sec: array[0..ST_SECTOR - 1] of Byte;
  i: Integer;
  nb1: Byte;
begin
  put32le(f, 16 + LongWord(spt) * ST_SECTOR);  { record size }
  put32le(f, 0);                                { fuzzy mask }
  put16le(f, spt);                             { sector count }
  put16le(f, 0);                                { flags: simple }
  put16le(f, 0);                                { track length }
  nb1 := Byte(cyl or (side shl 7));
  BlockWrite(f, nb1, 1);
  nb1 := 0;
  BlockWrite(f, nb1, 1);                        { type }
  FillChar(sec[0], ST_SECTOR, first);
  BlockWrite(f, sec[0], ST_SECTOR);
  FillChar(sec[0], ST_SECTOR, 0);
  for i := 1 to spt - 1 do
    BlockWrite(f, sec[0], ST_SECTOR);
end;

{ complex track: flags bit 0, sector descriptors + data area.
  reverse <> 0 stores the data area in reverse sector order. }
procedure stx_complex_track(var f: File; cyl, side, spt: Integer; first: Byte;
                            reverse: Integer; extra_flags: Integer;
                            sflags: Byte; scode: Integer);
var
  sec: array[0..ST_SECTOR - 1] of Byte;
  i, snum: Integer;
  off: LongWord;
  b: Byte;
begin
  put32le(f, 16 + LongWord(spt) * 16 + LongWord(spt) * ST_SECTOR);
  put32le(f, 0);
  put16le(f, spt);
  put16le(f, 1 or extra_flags);
  put16le(f, 0);
  b := Byte(cyl or (side shl 7));
  BlockWrite(f, b, 1);
  b := 0;
  BlockWrite(f, b, 1);
  for i := 0 to spt - 1 do
  begin
    snum := i + 1;
    if reverse <> 0 then off := LongWord(spt - snum) * ST_SECTOR
    else off := LongWord(i) * ST_SECTOR;
    put32le(f, off);       { data offset (relative to data area) }
    put16le(f, 0);         { bit position }
    put16le(f, 0);         { read time }
    b := Byte(cyl); BlockWrite(f, b, 1);
    b := Byte(side); BlockWrite(f, b, 1);
    b := Byte(snum); BlockWrite(f, b, 1);
    b := Byte(scode); BlockWrite(f, b, 1);
    put16le(f, 0);         { CRC }
    BlockWrite(f, sflags, 1);
    b := 0; BlockWrite(f, b, 1);
  end;
  for i := 0 to spt - 1 do
  begin
    if reverse <> 0 then snum := spt - i
    else snum := i + 1;
    if snum = 1 then FillChar(sec[0], ST_SECTOR, first)
    else FillChar(sec[0], ST_SECTOR, 0);
    BlockWrite(f, sec[0], ST_SECTOR);
  end;
end;

procedure test_stx;
var
  tpath, bad: string;
  tf: File;
  tm: PMachine;
  m2: PMachine;
  zb: Byte;
  hdr: array[0..3] of Byte;
begin
  zb := 0;
  tpath := '/tmp/test_fdc_pascal.stx';
  bad := '/tmp/test_fdc_bad_pascal.stx';

  { valid image: 2 cylinders x 2 sides x 9 sectors; t0 simple tracks,
    t1 complex tracks (side 0 reversed data area, side 1 with
    track-flags bit 5 set, which must be ignored) }
  Assign(tf, tpath);
  Rewrite(tf, 1);
  stx_file_header(tf, 4);
  stx_simple_track(tf, 0, 0, 9, $5A);
  stx_simple_track(tf, 0, 1, 9, $A5);
  stx_complex_track(tf, 1, 0, 9, $C3, 1, 0, 0, 2);
  stx_complex_track(tf, 1, 1, 9, $7E, 0, $20, 0, 2);
  Close(tf);

  tm := machine_create(1, 512 * 1024);
  bus_write32(tm, 0, $8000);
  bus_write32(tm, 4, $1000);
  bus_write16(tm, $1000, $60FE); { bra.s * }
  machine_reset(tm);

  Check(fdc_open_image(tm, 0, tpath) = 0, 'stx open');
  Check(tm^.fdc.present[0] = 1, 'stx present');
  Check(tm^.fdc.img_readonly[0] = 1, 'stx readonly');
  Check(tm^.fdc.img_name[0] = tpath, 'stx name');
  Check((tm^.fdc.geom_spt[0] = 9) and (tm^.fdc.geom_heads[0] = 2) and
        (tm^.fdc.geom_tracks[0] = 2), 'stx geom');

  { simple tracks (porta $01 = drive A side 0, $00 = side 1) }
  fdc_read_sector(tm, $01, 0, 1, $40);
  Check(bus_read8(tm, $4000) = $5A, 'stx t0s0 byte0');
  Check(bus_read8(tm, $4000 + 511) = $5A, 'stx t0s0 byte511');
  fdc_read_sector(tm, $00, 0, 1, $42);
  Check(bus_read8(tm, $4200) = $A5, 'stx t0s1 byte0');

  { complex tracks: descriptor offsets (reversed data area) and the
    ignored track-flags bit 5 }
  fdc_read_sector(tm, $01, 1, 1, $44);
  Check(bus_read8(tm, $4400) = $C3, 'stx t1s0 byte0');
  Check(bus_read8(tm, $4400 + 511) = $C3, 'stx t1s0 byte511');
  fdc_read_sector(tm, $00, 1, 1, $46);
  Check(bus_read8(tm, $4600) = $7E, 'stx t1s1 byte0');

  { zero-filled sectors }
  fdc_read_sector(tm, $01, 1, 9, $44);
  Check(bus_read8(tm, $4400) = $00, 'stx t1s0s9 zero');
  fdc_read_sector(tm, $01, 0, 9, $40);
  Check(bus_read8(tm, $4000) = $00, 'stx t0s0s9 zero');

  { write attempt on the read-only STX image: write-protect error }
  fdc_set_porta(tm, $01);
  fdc_write(tm, $FF8609, $00); fdc_write(tm, $FF860B, $48); fdc_write(tm, $FF860D, $00);
  fdc_write(tm, $FF8606, $82); fdc_write(tm, $FF8604, 0);
  fdc_write(tm, $FF8606, $84); fdc_write(tm, $FF8604, 1);
  fdc_write(tm, $FF8606, $80); fdc_write(tm, $FF8604, $A0);
  machine_run(tm, 1000);
  Check((tm^.fdc.status and $40) <> 0, 'stx write protect');
  fdc_read_sector(tm, $01, 0, 1, $40);
  Check(bus_read8(tm, $4000) = $5A, 'stx data untouched');

  { state round-trip: image re-opened (and re-decoded) on load }
  Check(machine_save_state(tm, '/tmp/test_fdc_stx_pas.stst') = 0, 'stx state save');
  m2 := machine_create(1, 512 * 1024);
  Check(machine_load_state(m2, '/tmp/test_fdc_stx_pas.stst') = 0, 'stx state load');
  Check(m2^.fdc.present[0] = 1, 'stx state present');
  Check(m2^.fdc.img_readonly[0] = 1, 'stx state readonly');
  Check(m2^.fdc.img_name[0] = tpath, 'stx state name');
  fdc_read_sector(m2, $01, 0, 1, $40);
  Check(bus_read8(m2, $4000) = $5A, 'stx state read simple');
  fdc_read_sector(m2, $01, 1, 1, $44);
  Check(bus_read8(m2, $4400) = $C3, 'stx state read complex');
  machine_destroy(m2);
  DeleteFile('/tmp/test_fdc_stx_pas.stst');

  { unsupported / corrupt files are rejected }
  Assign(tf, bad);
  Rewrite(tf, 1);
  hdr[0] := $52; hdr[1] := $53; hdr[2] := $59; hdr[3] := 0;
  BlockWrite(tf, hdr[0], 4);
  put16le(tf, 3);
  Close(tf);
  Check(fdc_open_image(tm, 0, bad) = -1, 'stx truncated rejected');

  Assign(tf, bad);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  put32le(tf, 16); put32le(tf, 0); put16le(tf, 0); put16le(tf, $40);
  put16le(tf, 0);
  BlockWrite(tf, zb, 1); BlockWrite(tf, zb, 1);
  Close(tf);
  Check(fdc_open_image(tm, 0, bad) = -1, 'stx track image rejected');

  Assign(tf, bad);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  put32le(tf, 16); put32le(tf, 4); put16le(tf, 0); put16le(tf, 0);
  put16le(tf, 0);
  BlockWrite(tf, zb, 1); BlockWrite(tf, zb, 1);
  Close(tf);
  Check(fdc_open_image(tm, 0, bad) = -1, 'stx fuzzy mask rejected');

  Assign(tf, bad);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  stx_complex_track(tf, 0, 0, 1, $5A, 0, 0, $80, 2);
  Close(tf);
  Check(fdc_open_image(tm, 0, bad) = -1, 'stx fuzzy mask too short rejected');

  { timing flag but no timing data }
  Assign(tf, bad);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  stx_complex_track(tf, 0, 0, 1, $5A, 0, 0, $01, 2);
  Close(tf);
  Check(fdc_open_image(tm, 0, bad) = -1, 'stx timing rejected');

  Assign(tf, bad);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  stx_complex_track(tf, 0, 0, 1, $5A, 0, 0, 0, 3);
  Close(tf);
  Check(fdc_open_image(tm, 0, bad) = -1, 'stx data shorter than size code rejected');

  Assign(tf, bad);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  put32le(tf, 8); put32le(tf, 0); put16le(tf, 0); put16le(tf, 0);
  put16le(tf, 0);
  BlockWrite(tf, zb, 1); BlockWrite(tf, zb, 1);
  Close(tf);
  Check(fdc_open_image(tm, 0, bad) = -1, 'stx bad record size rejected');

  Assign(tf, bad);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  stx_simple_track(tf, 0, 0, 0, 0);
  Close(tf);
  Check(fdc_open_image(tm, 0, bad) = -1, 'stx no sectors rejected');

  DeleteFile(bad);
  DeleteFile(tpath);
  machine_destroy(tm);
end;

{ ---- STX copy-protection phase 1: status bits + fuzzy bytes ---- }
type
  TProtSector = record
    num, scode, flags, fill: Byte;
  end;

{ complex track with per-sector descriptor flags and an optional fuzzy
  mask record between the descriptors and the data area.  RNF sectors
  get garbage size/offset fields (they carry no data). }
procedure stx_prot_track(var f: File; cyl, side: Integer;
                         const sec: array of TProtSector;
                         const mask: array of Byte);
var
  data_len, rec_size, off: LongWord;
  i, n: Integer;
  buf: array[0..ST_SECTOR - 1] of Byte;
  maskcopy: array of Byte;
  b: Byte;
begin
  n := Length(sec);
  data_len := 0;
  for i := 0 to n - 1 do
    if (sec[i].flags and STX_SECTOR_RNF) = 0 then
      data_len := data_len + ST_SECTOR;
  rec_size := 16 + LongWord(n) * 16 + LongWord(Length(mask)) + data_len;
  put32le(f, rec_size);
  put32le(f, LongWord(Length(mask)));
  put16le(f, n);
  put16le(f, 1);              { flags: sector descriptors }
  put16le(f, 0);
  b := Byte(cyl or (side shl 7));
  BlockWrite(f, b, 1);
  b := 0;
  BlockWrite(f, b, 1);
  off := 0;
  for i := 0 to n - 1 do
  begin
    if (sec[i].flags and STX_SECTOR_RNF) <> 0 then put32le(f, $DEADBEEF)
    else put32le(f, off);
    put16le(f, 0); put16le(f, 0);
    b := Byte(cyl); BlockWrite(f, b, 1);
    b := Byte(side); BlockWrite(f, b, 1);
    b := sec[i].num; BlockWrite(f, b, 1);
    b := sec[i].scode; BlockWrite(f, b, 1);
    put16le(f, 0);
    b := sec[i].flags; BlockWrite(f, b, 1);
    b := 0; BlockWrite(f, b, 1);
    if (sec[i].flags and STX_SECTOR_RNF) = 0 then off := off + ST_SECTOR;
  end;
  SetLength(maskcopy, Length(mask));
  if Length(mask) > 0 then Move(mask[0], maskcopy[0], Length(mask));
  if Length(maskcopy) > 0 then BlockWrite(f, maskcopy[0], Length(maskcopy));
  for i := 0 to n - 1 do
  begin
    if (sec[i].flags and STX_SECTOR_RNF) <> 0 then Continue;
    FillChar(buf[0], ST_SECTOR, sec[i].fill);
    BlockWrite(f, buf[0], ST_SECTOR);
  end;
end;

procedure test_stx_protection;
var
  tpath: string;
  tf: File;
  tm, m2: PMachine;
  i, diff: Integer;
  sec: array[0..8] of TProtSector;
  mask: array[0..1023] of Byte;
  buf512: array[0..511] of Byte;
  zero_byte, one_byte, two_byte, fuzzy_byte: Byte;
  a, b: Byte;
begin
  zero_byte := 0; one_byte := 1; two_byte := 2;
  fuzzy_byte := STX_SECTOR_FUZZY;
  tpath := '/tmp/test_fdc_prot_pascal.stx';
  sec[0].num := 1; sec[0].scode := 2; sec[0].flags := 0; sec[0].fill := $5A;
  sec[1].num := 2; sec[1].scode := $B7; sec[1].flags := STX_SECTOR_RNF; sec[1].fill := 0;
  sec[2].num := 3; sec[2].scode := 2; sec[2].flags := STX_SECTOR_CRC; sec[2].fill := $C3;
  sec[3].num := 4; sec[3].scode := 2; sec[3].flags := STX_SECTOR_DELETED; sec[3].fill := $7E;
  sec[4].num := 5; sec[4].scode := 2; sec[4].flags := STX_SECTOR_FUZZY; sec[4].fill := $AB;
  sec[5].num := 6; sec[5].scode := 2; sec[5].flags := STX_SECTOR_FUZZY; sec[5].fill := $CD;
  sec[6].num := 7; sec[6].scode := 2; sec[6].flags := 0; sec[6].fill := 0;
  sec[7].num := 8; sec[7].scode := 2; sec[7].flags := 0; sec[7].fill := 0;
  sec[8].num := 9; sec[8].scode := 2; sec[8].flags := 0; sec[8].fill := 0;
  FillChar(mask[0], 512, $0F);      { sector 5: low nibble stable }
  FillChar(mask[512], 512, $F0);    { sector 6: high nibble stable }

  Assign(tf, tpath);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  stx_prot_track(tf, 0, 0, sec, mask);
  Close(tf);

  tm := machine_create(1, 512 * 1024);
  bus_write32(tm, 0, $8000);
  bus_write32(tm, 4, $1000);
  bus_write16(tm, $1000, $60FE); { bra.s * }
  machine_reset(tm);

  Check(fdc_open_image(tm, 0, tpath) = 0, 'prot open');
  Check((tm^.fdc.geom_spt[0] = 9) and (tm^.fdc.geom_heads[0] = 1) and
        (tm^.fdc.geom_tracks[0] = 1), 'prot geom');
  Check(tm^.fdc.stx_meta[0] <> nil, 'prot meta allocated');

  { plain sector: data lands, no error bits }
  fdc_read_sector(tm, $01, 0, 1, $40);
  Check(bus_read8(tm, $4000) = $5A, 'prot plain data');
  Check((tm^.fdc.status and $38) = 0, 'prot plain no error bits');

  { RNF sector: status bit 4, IRQ, and NO data written to the buffer }
  for i := 0 to 511 do bus_write8(tm, $5000 + i, $EE);
  fdc_read_sector(tm, $01, 0, 2, $50);
  Check((tm^.fdc.status and STX_SECTOR_RNF) <> 0, 'prot RNF status');
  Check(tm^.fdc.irq = 1, 'prot RNF irq');
  for i := 0 to 511 do
    if bus_read8(tm, $5000 + i) <> $EE then begin Check(False, 'prot RNF no data'); Break; end;

  { CRC error sector: data lands AND status bit 3 at completion }
  fdc_read_sector(tm, $01, 0, 3, $42);
  Check(bus_read8(tm, $4200) = $C3, 'prot CRC data');
  Check((tm^.fdc.status and STX_SECTOR_CRC) <> 0, 'prot CRC status');

  { deleted data mark: status bit 5 }
  fdc_read_sector(tm, $01, 0, 4, $44);
  Check(bus_read8(tm, $4400) = $7E, 'prot deleted data');
  Check((tm^.fdc.status and STX_SECTOR_DELETED) <> 0, 'prot deleted status');

  { a new command clears the previous error bits }
  fdc_read_sector(tm, $01, 0, 1, $40);
  Check((tm^.fdc.status and $38) = 0, 'prot error bits cleared');
  Check(bus_read8(tm, $4000) = $5A, 'prot plain data again');

  { fuzzy sector 5 (mask 0x0F): low nibble stable, high nibble varies }
  fdc_read_sector(tm, $01, 0, 5, $50);
  fdc_read_sector(tm, $01, 0, 5, $52);
  diff := 0;
  for i := 0 to 511 do
  begin
    a := bus_read8(tm, $5000 + i);
    b := bus_read8(tm, $5200 + i);
    if ((a and $0F) <> $0B) or ((b and $0F) <> $0B) then
    begin Check(False, 'prot fuzzy5 stable nibble'); Break; end;
    if (a and $F0) <> (b and $F0) then diff := 1;
  end;
  Check(diff = 1, 'prot fuzzy5 varies');

  { fuzzy sector 6 (mask 0xF0): high nibble stable, low nibble varies —
    also proves the mask pointer advanced past sector 5's 512 bytes }
  fdc_read_sector(tm, $01, 0, 6, $50);
  fdc_read_sector(tm, $01, 0, 6, $52);
  diff := 0;
  for i := 0 to 511 do
  begin
    a := bus_read8(tm, $5000 + i);
    b := bus_read8(tm, $5200 + i);
    if ((a and $F0) <> $C0) or ((b and $F0) <> $C0) then
    begin Check(False, 'prot fuzzy6 stable nibble'); Break; end;
    if (a and $0F) <> (b and $0F) then diff := 1;
  end;
  Check(diff = 1, 'prot fuzzy6 varies');

  { state round-trip: metadata is rebuilt from img_name on load }
  Check(machine_save_state(tm, '/tmp/test_fdc_prot_pas.stst') = 0, 'prot state save');
  m2 := machine_create(1, 512 * 1024);
  Check(machine_load_state(m2, '/tmp/test_fdc_prot_pas.stst') = 0, 'prot state load');
  Check(m2^.fdc.stx_meta[0] <> nil, 'prot state meta rebuilt');
  fdc_read_sector(m2, $01, 0, 2, $50);
  Check((m2^.fdc.status and STX_SECTOR_RNF) <> 0, 'prot state RNF');
  fdc_read_sector(m2, $01, 0, 3, $42);
  Check((m2^.fdc.status and STX_SECTOR_CRC) <> 0, 'prot state CRC');
  Check(bus_read8(m2, $4200) = $C3, 'prot state CRC data');
  fdc_read_sector(m2, $01, 0, 5, $50);
  fdc_read_sector(m2, $01, 0, 5, $52);
  diff := 0;
  for i := 0 to 511 do
  begin
    a := bus_read8(m2, $5000 + i);
    b := bus_read8(m2, $5200 + i);
    if ((a and $0F) <> $0B) or ((b and $0F) <> $0B) then
    begin Check(False, 'prot state fuzzy stable'); Break; end;
    if (a and $F0) <> (b and $F0) then diff := 1;
  end;
  Check(diff = 1, 'prot state fuzzy varies');
  machine_destroy(m2);
  DeleteFile('/tmp/test_fdc_prot_pas.stst');

  { eject frees the metadata }
  Check(fdc_eject_image(tm, 0) = 0, 'prot eject');
  Check(tm^.fdc.stx_meta[0] = nil, 'prot eject frees meta');

  { a fuzzy mask record extending beyond the track record is corrupt }
  tpath := '/tmp/test_fdc_prot_bad_pascal.stx';
  Assign(tf, tpath);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  put32le(tf, 16 + 16 + 512);   { record: header + 1 descriptor + data }
  put32le(tf, $FFFF);           { fuzzy count far beyond the record }
  put16le(tf, 1);               { one sector }
  put16le(tf, 1);               { complex track }
  put16le(tf, 0);
  BlockWrite(tf, zero_byte, 1); BlockWrite(tf, zero_byte, 1);
  put32le(tf, 16 + 16);         { data offset }
  put16le(tf, 0); put16le(tf, 0);
  BlockWrite(tf, zero_byte, 1); BlockWrite(tf, zero_byte, 1);
  BlockWrite(tf, one_byte, 1);  { sector number 1 }
  BlockWrite(tf, two_byte, 1);  { size code 2 }
  put16le(tf, 0);
  BlockWrite(tf, fuzzy_byte, 1); BlockWrite(tf, zero_byte, 1);
  FillChar(buf512[0], 512, $55);
  BlockWrite(tf, buf512[0], 512);
  Close(tf);
  Check(fdc_open_image(tm, 0, tpath) = -1, 'prot bad fuzzy mask rejected');
  DeleteFile(tpath);

  { a simple track ignores the fuzzy field (Hatari behavior) }
  tpath := '/tmp/test_fdc_prot_simple_pascal.stx';
  Assign(tf, tpath);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  put32le(tf, 16 + 512);        { record: header + one sector }
  put32le(tf, 999);             { fuzzy field: must be ignored }
  put16le(tf, 1);               { one sector }
  put16le(tf, 0);               { simple track }
  put16le(tf, 0);
  BlockWrite(tf, zero_byte, 1); BlockWrite(tf, zero_byte, 1);
  FillChar(buf512[0], 512, $77);
  BlockWrite(tf, buf512[0], 512);
  Close(tf);
  Check(fdc_open_image(tm, 0, tpath) = 0, 'prot simple open');
  Check(tm^.fdc.stx_meta[0] = nil, 'prot simple no meta');
  fdc_read_sector(tm, $01, 0, 1, $40);
  Check(bus_read8(tm, $4000) = $77, 'prot simple data');
  Check((tm^.fdc.status and $38) = 0, 'prot simple no error bits');
  Check(fdc_eject_image(tm, 0) = 0, 'prot simple eject');
  DeleteFile(tpath);

  tpath := '/tmp/test_fdc_prot_pascal.stx';
  DeleteFile(tpath);
  machine_destroy(tm);
end;

{ ---- STX phase 2: raw track images + READ TRACK/READ ADDRESS (DEVLOG §24) ---- }
type
  TRawSector = record
    id_track, id_head, id_sector, id_size: Byte;
    id_crc: Word;
    flags, fill: Byte;
  end;

{ complex track with an optional raw MFM image between the descriptors
  and the sector data area (offsets relative to the end of the image,
  Hatari pSectorsImageData).  flags: bit0 descriptors, $40 image,
  $80 image preceded by a sync-position word. }
procedure stx_raw_track(var f: File; cyl, side, n: Integer;
                        const sec: array of TRawSector;
                        mfm_size, flags: Integer;
                        const image: array of Byte; image_len, sync_pos: Integer);
var
  data_len, rec_size, off: LongWord;
  hdr, i: Integer;
  buf: array[0..ST_SECTOR - 1] of Byte;
  b: Byte;
begin
  data_len := 0;
  for i := 0 to n - 1 do
    if (sec[i].flags and STX_SECTOR_RNF) = 0 then
      data_len := data_len + ST_SECTOR;
  if (flags and $80) <> 0 then hdr := 4 else hdr := 2;
  rec_size := 16 + LongWord(n) * 16 + data_len;
  if (flags and $40) <> 0 then
    rec_size := rec_size + LongWord(hdr + image_len);
  { DataOffsets are relative to track_data (before the image header) }
  if (flags and $40) <> 0 then off := LongWord(hdr + image_len) else off := 0;
  put32le(f, rec_size);
  put32le(f, 0);              { fuzzy mask }
  put16le(f, n);
  put16le(f, flags);
  put16le(f, mfm_size);
  b := Byte(cyl or (side shl 7)); BlockWrite(f, b, 1);
  b := 0; BlockWrite(f, b, 1);
  for i := 0 to n - 1 do
  begin
    if (sec[i].flags and STX_SECTOR_RNF) <> 0 then put32le(f, $DEADBEEF)
    else put32le(f, off);
    put16le(f, 100);          { bit position }
    put16le(f, 0);            { read time }
    b := sec[i].id_track; BlockWrite(f, b, 1);
    b := sec[i].id_head; BlockWrite(f, b, 1);
    b := sec[i].id_sector; BlockWrite(f, b, 1);
    b := sec[i].id_size; BlockWrite(f, b, 1);
    b := Byte(sec[i].id_crc shr 8); BlockWrite(f, b, 1);
    b := Byte(sec[i].id_crc and $FF); BlockWrite(f, b, 1);
    b := sec[i].flags; BlockWrite(f, b, 1);
    b := 0; BlockWrite(f, b, 1);
    if (sec[i].flags and STX_SECTOR_RNF) = 0 then off := off + ST_SECTOR;
  end;
  if (flags and $40) <> 0 then
  begin
    if (flags and $80) <> 0 then put16le(f, sync_pos);
    put16le(f, image_len);
    if image_len > 0 then BlockWrite(f, image[0], image_len);
  end;
  for i := 0 to n - 1 do
  begin
    if (sec[i].flags and STX_SECTOR_RNF) <> 0 then Continue;
    FillChar(buf[0], ST_SECTOR, sec[i].fill);
    BlockWrite(f, buf[0], ST_SECTOR);
  end;
end;

{ issue a type-III command with a DMA destination; returns cycles used }
function fdc_type3(m: PMachine; porta, track: Integer; cmd: Byte;
                   dma_mid: Integer; guard: QWord): QWord;
var
  t0: QWord;
begin
  fdc_set_porta(m, porta);
  fdc_write(m, $FF8609, $00);
  fdc_write(m, $FF860B, Word(dma_mid));
  fdc_write(m, $FF860D, $00);
  fdc_write(m, $FF8606, $82); fdc_write(m, $FF8604, Word(track));
  fdc_write(m, $FF8606, $84); fdc_write(m, $FF8604, 1);
  m^.fdc.irq := 0;
  fdc_write(m, $FF8606, $80);
  fdc_write(m, $FF8604, cmd);
  t0 := m^.cycles;
  while (m^.fdc.irq = 0) and (m^.cycles - t0 < guard) do
    machine_run(m, 256);
  Result := m^.cycles - t0;
end;

function test_crc16(crc: Word; b: Byte): Word;
var
  i: Integer;
begin
  crc := crc xor (Word(b) shl 8);
  for i := 0 to 7 do
    if (crc and $8000) <> 0 then crc := Word((crc shl 1) xor $1021)
    else crc := Word(crc shl 1);
  Result := crc;
end;

procedure test_stx_rawtrack;
var
  m, m2: PMachine;
  tf: File;
  i, j: Integer;
  img64: array[0..63] of Byte;
  img32: array[0..31] of Byte;
  img16: array[0..15] of Byte;
  s00, s01: array[0..1] of TRawSector;
  s10: array[0..0] of TRawSector;
  crc: Word;
  tpath, tsimp, tbad: string;
  id: array[0..3] of Byte;
  v: string;
  zb, ob, tb: Byte;
begin
  zb := 0; ob := 1; tb := 2;
  tpath := '/tmp/test_fdc_raw_pascal.stx';
  tsimp := '/tmp/test_fdc_raw_simple_pascal.stx';
  tbad := '/tmp/test_fdc_raw_bad_pascal.stx';

  { mastered ID track/head deliberately disagree with the record }
  s00[0].id_track := 5; s00[0].id_head := 1; s00[0].id_sector := 1;
  s00[0].id_size := 2; s00[0].id_crc := $BEEF; s00[0].flags := 0; s00[0].fill := $5A;
  s00[1].id_track := 0; s00[1].id_head := 0; s00[1].id_sector := 2;
  s00[1].id_size := 2; s00[1].id_crc := $1234;
  s00[1].flags := STX_SECTOR_CRC; s00[1].fill := $C3;
  s01[0].id_track := 0; s01[0].id_head := 1; s01[0].id_sector := 1;
  s01[0].id_size := 2; s01[0].id_crc := $7777; s01[0].flags := 0; s01[0].fill := $77;
  s01[1].id_track := 0; s01[1].id_head := 1; s01[1].id_sector := 2;
  s01[1].id_size := 2; s01[1].id_crc := $8888;
  s01[1].flags := STX_SECTOR_RNF or STX_SECTOR_CRC; s01[1].fill := 0;
  s10[0].id_track := 1; s10[0].id_head := 0; s10[0].id_sector := 1;
  s10[0].id_size := 2; s10[0].id_crc := $CAFE; s10[0].flags := 0; s10[0].fill := $99;

  for i := 0 to 63 do img64[i] := Byte(i);
  for i := 0 to 31 do img32[i] := Byte($A0 + i);
  for i := 0 to 15 do img16[i] := Byte($B0 + i);

  { CRC algorithm ground truth: CRC-16/CCITT-FALSE check vector }
  crc := $FFFF;
  v := '123456789';
  for i := 1 to 9 do crc := test_crc16(crc, Byte(v[i]));
  Check(crc = $29B1, 'raw crc16 check vector');

  Assign(tf, tpath);
  Rewrite(tf, 1);
  stx_file_header(tf, 4);
  stx_raw_track(tf, 0, 0, 2, s00, 6268, $41, img64, 64, 0);   { image }
  stx_raw_track(tf, 0, 1, 2, s01, 6268, $C1, img32, 32, 7);   { image+sync }
  stx_raw_track(tf, 1, 0, 1, s10, 700, $01, img16, 0, 0);      { no image }
  stx_raw_track(tf, 2, 0, 0, s10, 0, $40, img16, 16, 0);       { image only }
  Close(tf);

  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $60FE); { bra.s * }
  machine_reset(m);

  Check(fdc_open_image(m, 0, tpath) = 0, 'raw open');
  Check((m^.fdc.geom_spt[0] = 2) and (m^.fdc.geom_heads[0] = 2) and
        (m^.fdc.geom_tracks[0] = 3), 'raw geom');
  Check((m^.fdc.stx_raw[0] <> nil) and (m^.fdc.stx_raw_count[0] = 6), 'raw index');
  Check((m^.fdc.stx_raw[0][0].raw_size = 64) and
        (m^.fdc.stx_raw[0][0].sync_pos = 0), 'raw t0s0 info');
  Check((m^.fdc.stx_raw[0][1].raw_size = 32) and
        (m^.fdc.stx_raw[0][1].sync_pos = 7), 'raw t0s1 info');
  Check((m^.fdc.stx_raw[0][2].raw_off = STX_RAW_NONE) and
        (m^.fdc.stx_raw[0][2].mfm_size = 700), 'raw t1s0 info');
  Check(m^.fdc.stx_raw[0][4].raw_size = 16, 'raw t2s0 info');

  { sector reads: data lives after the raw image }
  fdc_read_sector(m, $01, 0, 1, $40);
  Check(bus_read8(m, $4000) = $5A, 'raw sector data after image');
  Check((m^.fdc.status and $38) = 0, 'raw sector no error');
  fdc_read_sector(m, $01, 0, 2, $42);
  Check(bus_read8(m, $4200) = $C3, 'raw sector2 data');
  Check((m^.fdc.status and STX_SECTOR_CRC) <> 0, 'raw sector2 crc');
  fdc_read_sector(m, $00, 0, 1, $44);   { side 1 }
  Check(bus_read8(m, $4400) = $77, 'raw side1 data');

  { READ TRACK t0s0: streams the 64 raw image bytes exactly }
  for i := 0 to 127 do bus_write8(m, $6000 + i, $EE);
  fdc_type3(m, $01, 0, $E0, $60, 4000000);
  Check(m^.fdc.irq = 1, 'raw readtrack irq');
  for i := 0 to 63 do
    if bus_read8(m, $6000 + i) <> Byte(i) then
    begin Check(False, 'raw readtrack image bytes'); Break; end;
  Check(bus_read8(m, $6000 + 64) = $EE, 'raw readtrack exactly 64');

  { READ TRACK t0s1 (image + sync word): 32 bytes }
  for i := 0 to 63 do bus_write8(m, $6000 + i, $EE);
  fdc_type3(m, $00, 0, $E0, $60, 4000000);
  for i := 0 to 31 do
    if bus_read8(m, $6000 + i) <> Byte($A0 + i) then
    begin Check(False, 'raw readtrack sync bytes'); Break; end;
  Check(bus_read8(m, $6000 + 32) = $EE, 'raw readtrack sync exactly 32');

  { READ TRACK t2s0 (image-only track): 16 bytes }
  for i := 0 to 31 do bus_write8(m, $6000 + i, $EE);
  fdc_type3(m, $01, 2, $E0, $60, 4000000);
  for i := 0 to 15 do
    if bus_read8(m, $6000 + i) <> Byte($B0 + i) then
    begin Check(False, 'raw readtrack imageonly bytes'); Break; end;
  Check(bus_read8(m, $6000 + 16) = $EE, 'raw readtrack imageonly exactly 16');

  { READ TRACK t1s0 (no image): synthesized standard track, mfm 700 }
  for i := 0 to 719 do bus_write8(m, $6000 + i, $EE);
  fdc_type3(m, $01, 1, $E0, $60, 4000000);
  Check(m^.fdc.irq = 1, 'raw synth irq');
  for i := 0 to 59 do
    if bus_read8(m, $6000 + i) <> $4E then
    begin Check(False, 'raw synth gap1'); Break; end;
  for i := 60 to 71 do
    if bus_read8(m, $6000 + i) <> $00 then
    begin Check(False, 'raw synth gap2'); Break; end;
  Check((bus_read8(m, $6000 + 72) = $A1) and
        (bus_read8(m, $6000 + 75) = $FE), 'raw synth idam');
  { mastered ID field + stored ID CRC }
  Check((bus_read8(m, $6000 + 76) = 1) and (bus_read8(m, $6000 + 77) = 0) and
        (bus_read8(m, $6000 + 78) = 1) and (bus_read8(m, $6000 + 79) = 2),
        'raw synth mastered id');
  Check((bus_read8(m, $6000 + 80) = $CA) and
        (bus_read8(m, $6000 + 81) = $FE), 'raw synth id crc');
  Check((bus_read8(m, $6000 + 116) = $A1) and
        (bus_read8(m, $6000 + 119) = $FB), 'raw synth datamark');
  for i := 120 to 631 do
    if bus_read8(m, $6000 + i) <> $99 then
    begin Check(False, 'raw synth data'); Break; end;
  { data CRC over A1 A1 A1 FB + 512 x $99 }
  crc := $FFFF;
  for j := 0 to 2 do crc := test_crc16(crc, $A1);
  crc := test_crc16(crc, $FB);
  for j := 0 to 511 do crc := test_crc16(crc, $99);
  Check(bus_read8(m, $6000 + 632) = Byte(crc shr 8), 'raw synth data crc hi');
  Check(bus_read8(m, $6000 + 633) = Byte(crc and $FF), 'raw synth data crc lo');
  for i := 634 to 699 do
    if bus_read8(m, $6000 + i) <> $4E then
    begin Check(False, 'raw synth gap4+5'); Break; end;
  Check(bus_read8(m, $6000 + 700) = $EE, 'raw synth exactly 700');

  { READ ADDRESS t0s0: 6 mastered ID bytes of the next sector }
  for i := 0 to 15 do bus_write8(m, $6000 + i, $EE);
  fdc_type3(m, $01, 0, $C0, $60, 4000000);
  Check(m^.fdc.irq = 1, 'raw readaddr irq');
  Check(bus_read8(m, $6000 + 6) = $EE, 'raw readaddr exactly 6');
  if m^.fdc.dma_next_sector = 1 then
  begin
    Check((bus_read8(m, $6000) = 5) and (bus_read8(m, $6001) = 1) and
          (bus_read8(m, $6002) = 1) and (bus_read8(m, $6003) = 2),
          'raw readaddr mastered id 1');
    Check((bus_read8(m, $6004) = $BE) and (bus_read8(m, $6005) = $EF),
          'raw readaddr mastered crc 1');
    Check((m^.fdc.status and STX_SECTOR_CRC) = 0, 'raw readaddr no crc 1');
  end
  else
  begin
    Check(m^.fdc.dma_next_sector = 2, 'raw readaddr next 2');
    Check((bus_read8(m, $6000) = 0) and (bus_read8(m, $6001) = 0) and
          (bus_read8(m, $6002) = 2) and (bus_read8(m, $6003) = 2),
          'raw readaddr mastered id 2');
    Check((bus_read8(m, $6004) = $12) and (bus_read8(m, $6005) = $34),
          'raw readaddr mastered crc 2');
    Check((m^.fdc.status and STX_SECTOR_CRC) <> 0, 'raw readaddr crc 2');
  end;

  { READ ADDRESS t0s1: RNF+CRC ID field reports the CRC error bit }
  fdc_type3(m, $00, 0, $C0, $60, 4000000);
  if m^.fdc.dma_next_sector = 2 then
    Check((m^.fdc.status and STX_SECTOR_CRC) <> 0, 'raw readaddr rnf+crc')
  else
    Check((m^.fdc.dma_next_sector = 1) and ((m^.fdc.status and $38) = 0),
      'raw readaddr side1 clean');

  { state round-trip: raw track index rebuilt from img_name on load }
  Check(machine_save_state(m, '/tmp/test_fdc_raw_pascal.stst') = 0, 'raw state save');
  m2 := machine_create(1, 512 * 1024);
  Check(machine_load_state(m2, '/tmp/test_fdc_raw_pascal.stst') = 0, 'raw state load');
  Check((m2^.fdc.stx_raw[0] <> nil) and
        (m2^.fdc.stx_raw[0][0].raw_size = 64), 'raw state index rebuilt');
  for i := 0 to 79 do bus_write8(m2, $6000 + i, $EE);
  fdc_type3(m2, $01, 0, $E0, $60, 4000000);
  for i := 0 to 63 do
    if bus_read8(m2, $6000 + i) <> Byte(i) then
    begin Check(False, 'raw state readtrack bytes'); Break; end;
  machine_destroy(m2);
  DeleteFile('/tmp/test_fdc_raw_pascal.stst');

  Check(fdc_eject_image(m, 0) = 0, 'raw eject');
  Check((m^.fdc.stx_raw[0] = nil) and (m^.fdc.stx_track_blob[0] = nil),
    'raw eject frees');
  machine_destroy(m);
  DeleteFile(tpath);

  { READ ADDRESS on a descriptor-less (simple) track: physical ID
    field with a computed CRC }
  Assign(tf, tsimp);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  stx_simple_track(tf, 0, 0, 1, $55);
  Close(tf);
  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $60FE);
  machine_reset(m);
  Check(fdc_open_image(m, 0, tsimp) = 0, 'raw simple open');
  for i := 0 to 15 do bus_write8(m, $6000 + i, $EE);
  fdc_type3(m, $01, 0, $C0, $60, 4000000);
  Check((bus_read8(m, $6000) = 0) and (bus_read8(m, $6001) = 0) and
        (bus_read8(m, $6002) = 1) and (bus_read8(m, $6003) = 2),
        'raw simple physical id');
  crc := $FFFF;
  id[0] := 0; id[1] := 0; id[2] := 1; id[3] := 2;
  for j := 0 to 2 do crc := test_crc16(crc, $A1);
  crc := test_crc16(crc, $FE);
  for j := 0 to 3 do crc := test_crc16(crc, id[j]);
  Check(bus_read8(m, $6004) = Byte(crc shr 8), 'raw simple crc hi');
  Check(bus_read8(m, $6005) = Byte(crc and $FF), 'raw simple crc lo');
  machine_destroy(m);
  DeleteFile(tsimp);

  { an image whose size word exceeds its record is corrupt }
  Assign(tf, tbad);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  put32le(tf, 16 + 16 + 2 + 4);   { record: header + 1 descr + hdr + 4 }
  put32le(tf, 0);
  put16le(tf, 1);
  put16le(tf, $41);               { descriptors + image }
  put16le(tf, 0);
  BlockWrite(tf, zb, 1); BlockWrite(tf, zb, 1);
  put32le(tf, 0);                 { data offset }
  put16le(tf, 0); put16le(tf, 0);
  BlockWrite(tf, zb, 1); BlockWrite(tf, zb, 1);
  BlockWrite(tf, ob, 1);          { sector number 1 }
  BlockWrite(tf, tb, 1);          { size code 2 }
  put16le(tf, 0);
  BlockWrite(tf, zb, 1); BlockWrite(tf, zb, 1);
  put16le(tf, 100);               { image size far beyond the record }
  BlockWrite(tf, zb, 4);
  Close(tf);
  m := machine_create(1, 512 * 1024);
  Check(fdc_open_image(m, 0, tbad) = -1, 'raw bad image rejected');
  machine_destroy(m);
  DeleteFile(tbad);
end;

{ ---- STX phase 3: variable bit rate — timing tables + ReadTime (DEVLOG §25) ---- }
type
  TTimingSector = record
    num, flags, fill: Byte;
    read_time: Word;     { us, 0 = standard }
    has_table: Integer;  { timing flag + 32-word table }
    table_word: Word;    { word value for all 32 blocks }
  end;

{ complex track (revision 2) with per-sector ReadTime and an optional
  timing record after the sector data (4-byte descriptor + big-endian
  words, 32 words per timing-flagged sector, in descriptor order) }
procedure stx_timing_track(var f: File; cyl, side, n: Integer;
                           const sec: array of TTimingSector);
var
  data_len, rec_size, off, timing_words: LongWord;
  i, w: Integer;
  buf: array[0..ST_SECTOR - 1] of Byte;
  b: Byte;
begin
  data_len := 0; timing_words := 0;
  for i := 0 to n - 1 do
  begin
    data_len := data_len + 512;
    if sec[i].has_table <> 0 then timing_words := timing_words + 32;
  end;
  rec_size := 16 + LongWord(n) * 16 + data_len;
  if timing_words <> 0 then
    rec_size := rec_size + 4 + timing_words * 2;
  put32le(f, rec_size);
  put32le(f, 0);              { fuzzy mask }
  put16le(f, n);
  put16le(f, 1);              { flags: sector descriptors }
  put16le(f, 6268);           { MFM size }
  b := Byte(cyl or (side shl 7)); BlockWrite(f, b, 1);
  b := 0; BlockWrite(f, b, 1);
  off := 0;
  for i := 0 to n - 1 do
  begin
    put32le(f, off);
    put16le(f, 100);          { bit position }
    put16le(f, sec[i].read_time);
    b := Byte(cyl); BlockWrite(f, b, 1);
    b := Byte(side); BlockWrite(f, b, 1);
    b := sec[i].num; BlockWrite(f, b, 1);
    b := 2; BlockWrite(f, b, 1);
    put16le(f, 0);            { ID CRC }
    b := sec[i].flags; BlockWrite(f, b, 1);
    b := 0; BlockWrite(f, b, 1);
    off := off + 512;
  end;
  for i := 0 to n - 1 do
  begin
    FillChar(buf[0], ST_SECTOR, sec[i].fill);
    BlockWrite(f, buf[0], ST_SECTOR);
  end;
  if timing_words <> 0 then
  begin
    put16le(f, 5);            { timing flags }
    put16le(f, Integer(timing_words * 2)); { timing size }
    for i := 0 to n - 1 do
    begin
      if sec[i].has_table = 0 then Continue;
      for w := 0 to 31 do
      begin
        b := Byte(sec[i].table_word shr 8); BlockWrite(f, b, 1); { big-endian }
        b := Byte(sec[i].table_word and $FF); BlockWrite(f, b, 1);
      end;
    end;
  end;
end;

{ read a sector and measure the transfer phase (first DMA byte -> IRQ),
  which cancels the rotational latency }
function measure_read(m: PMachine; porta, track, sector, dma_mid: Integer): QWord;
var
  t0, t1, guard: QWord;
  i: Integer;
begin
  for i := 0 to 511 do bus_write8(m, $6000 + i, $EE);
  fdc_set_porta(m, porta);
  fdc_write(m, $FF8609, $00);
  fdc_write(m, $FF860B, Word(dma_mid));
  fdc_write(m, $FF860D, $00);
  fdc_write(m, $FF8606, $82); fdc_write(m, $FF8604, Word(track));
  fdc_write(m, $FF8606, $84); fdc_write(m, $FF8604, Word(sector));
  m^.fdc.irq := 0;
  fdc_write(m, $FF8606, $80); fdc_write(m, $FF8604, $80);
  t0 := 0;
  guard := m^.cycles + 60000000;
  while (t0 = 0) and (m^.cycles < guard) do
  begin
    machine_run(m, 64);
    if bus_read8(m, $6000) <> $EE then t0 := m^.cycles;
  end;
  while (m^.fdc.irq = 0) and (m^.cycles < guard) do machine_run(m, 64);
  t1 := m^.cycles;
  Result := t1 - t0;
end;

procedure test_stx_timing;
var
  m: PMachine;
  tf: File;
  i: Integer;
  plain, timed, rt, rev0_rate: Double;
  sec: array[0..2] of TTimingSector;
  rsec: array[0..0] of TTimingSector;
  tpath, trev0, tbad: string;
  sz: LongWord;
  zb: Byte;
begin
  tpath := '/tmp/test_fdc_vbr_pascal.stx';
  trev0 := '/tmp/test_fdc_vbr_rev0_pascal.stx';
  tbad := '/tmp/test_fdc_vbr_bad_pascal.stx';
  zb := 0;

  sec[0].num := 1; sec[0].flags := 0; sec[0].fill := $5A;
  sec[0].read_time := 0; sec[0].has_table := 0; sec[0].table_word := 0;
  sec[1].num := 2; sec[1].flags := STX_SECTOR_TIMING; sec[1].fill := $C3;
  sec[1].read_time := 0; sec[1].has_table := 1; sec[1].table_word := $100;
  sec[2].num := 3; sec[2].flags := 0; sec[2].fill := $7E;
  sec[2].read_time := 8192; sec[2].has_table := 0; sec[2].table_word := 0;

  Assign(tf, tpath);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);      { writes revision 2 }
  stx_timing_track(tf, 0, 0, 3, sec);
  Close(tf);

  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $60FE); { bra.s * }
  machine_reset(m);

  Check(fdc_open_image(m, 0, tpath) = 0, 'vbr open');
  Check((m^.fdc.stx_timing[0] <> nil) and
        (m^.fdc.stx_timing_size[0] = 32), 'vbr timing blob');
  Check(m^.fdc.stx_meta[0] <> nil, 'vbr meta');
  Check(m^.fdc.stx_meta[0][0].timing_off = STX_NO_TIMING, 'vbr s1 no table');
  Check(m^.fdc.stx_meta[0][1].timing_off = 0, 'vbr s2 table off');
  Check(m^.fdc.stx_meta[0][1].read_time = 0, 'vbr s2 readtime');
  Check(m^.fdc.stx_meta[0][2].timing_off = STX_NO_TIMING, 'vbr s3 no table');
  Check(m^.fdc.stx_meta[0][2].read_time = 8192, 'vbr s3 readtime');
  Check(m^.fdc.stx_timing[0][0] = $100, 'vbr big-endian converted');

  { data still lands correctly on timed sectors }
  fdc_read_sector(m, $01, 0, 2, $40);
  Check(bus_read8(m, $4000) = $C3, 'vbr timed data');
  Check(bus_read8(m, $4000 + 511) = $C3, 'vbr timed data end');

  { transfer-rate ratios (rotational latency cancels out) }
  plain := measure_read(m, $01, 0, 1, $60) / 512.0;
  timed := measure_read(m, $01, 0, 2, $60) / 512.0;
  rt    := measure_read(m, $01, 0, 3, $60) / 512.0;
  Check((plain > 250.0) and (plain < 265.0), 'vbr plain rate');
  Check((timed / plain > 1.8) and (timed / plain < 2.2), 'vbr 2x rate');
  Check((rt / plain > 0.4) and (rt / plain < 0.6), 'vbr half rate');

  Check(fdc_eject_image(m, 0) = 0, 'vbr eject');
  Check(m^.fdc.stx_timing[0] = nil, 'vbr eject frees');
  machine_destroy(m);
  DeleteFile(tpath);

  { revision-0 file: timing flag uses the fixed default table
    (Hatari TimingDataDefault) and needs no timing data in the file }
  Assign(tf, trev0);
  Rewrite(tf, 1);
  BlockWrite(tf, 'RSY', 3); zb := 0; BlockWrite(tf, zb, 1);
  put16le(tf, 3); put16le(tf, 1); put16le(tf, 0);
  zb := 1; BlockWrite(tf, zb, 1);   { track count }
  zb := 0; BlockWrite(tf, zb, 1);   { revision 0 }
  put32le(tf, 0);
  rsec[0].num := 1; rsec[0].flags := STX_SECTOR_TIMING; rsec[0].fill := $99;
  rsec[0].read_time := 0; rsec[0].has_table := 1; rsec[0].table_word := 0;
  stx_timing_track(tf, 0, 0, 1, rsec);
  Close(tf);
  { patch the record size to exclude the timing record }
  Assign(tf, trev0);
  FileMode := 2;                   { read/write }
  Reset(tf, 1);
  Seek(tf, 16);
  sz := 16 + 16 + 512;             { header + 1 descriptor + data }
  put32le(tf, sz);
  Close(tf);
  FileMode := 0;
  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $60FE);
  machine_reset(m);
  Check(fdc_open_image(m, 0, trev0) = 0, 'vbr rev0 open');
  Check((m^.fdc.stx_timing[0] <> nil) and
        (m^.fdc.stx_timing_size[0] = 32), 'vbr rev0 blob');
  Check(m^.fdc.stx_meta[0][0].timing_off = 0, 'vbr rev0 shared table');
  Check(m^.fdc.stx_timing[0][0] = $7f, 'vbr rev0 default word');
  fdc_read_sector(m, $01, 0, 1, $40);
  Check(bus_read8(m, $4000) = $99, 'vbr rev0 data');
  rev0_rate := measure_read(m, $01, 0, 1, $60) / 512.0;
  Check((rev0_rate / plain > 0.8) and (rev0_rate / plain < 1.2),
    'vbr rev0 ~standard rate');
  machine_destroy(m);
  DeleteFile(trev0);

  { revision-2 image whose timing data exceeds the record: corrupt }
  Assign(tf, tbad);
  Rewrite(tf, 1);
  stx_file_header(tf, 1);
  put32le(tf, 16 + 16 + 512 + 4 + 8); { record claims 8 bytes of table }
  put32le(tf, 0);
  put16le(tf, 1);
  put16le(tf, 1);
  put16le(tf, 6268);
  BlockWrite(tf, zb, 1); BlockWrite(tf, zb, 1);
  put32le(tf, 0);                 { data offset }
  put16le(tf, 100); put16le(tf, 0);
  BlockWrite(tf, zb, 1); BlockWrite(tf, zb, 1);
  zb := 1; BlockWrite(tf, zb, 1);  { sector number 1 }
  zb := 2; BlockWrite(tf, zb, 1);  { size code 2 }
  put16le(tf, 0);
  zb := STX_SECTOR_TIMING; BlockWrite(tf, zb, 1);
  zb := 0; BlockWrite(tf, zb, 1);
  FillChar(sec[0], SizeOf(sec[0]), 0);
  for i := 0 to 511 do begin zb := $55; BlockWrite(tf, zb, 1); end;
  put16le(tf, 5); put16le(tf, 16); { timing descriptor }
  zb := 0;
  for i := 0 to 7 do BlockWrite(tf, zb, 1); { only 8 of 64 bytes }
  Close(tf);
  m := machine_create(1, 512 * 1024);
  Check(fdc_open_image(m, 0, tbad) = -1, 'vbr bad timing rejected');
  machine_destroy(m);
  DeleteFile(tbad);
end;

procedure test_precise_timing;
const
  REV = 1604210; { 200 ms PAL }
var
  tpath: string;
  tf: File;
  tsector: array[0..511] of Byte;
  tzero: array[0..511] of Byte;
  ti: LongInt;
  tm: PMachine;
  t1, t9, t_seek, t_v, t_e, t_empty, t0: QWord;
begin
  tpath := '/tmp/test_fdc_timing_pascal.st';
  FillChar(tsector[0], 512, $5A);
  FillChar(tzero[0], 512, 0);
  Assign(tf, tpath);
  Rewrite(tf, 1);
  for ti := 0 to 80 * 9 - 1 do
  begin
    if ti < 9 then BlockWrite(tf, tsector[0], 512)
    else BlockWrite(tf, tzero[0], 512);
  end;
  Close(tf);

  tm := machine_create(1, 512 * 1024);
  bus_write32(tm, 0, $8000);
  bus_write32(tm, 4, $1000);
  bus_write16(tm, $1000, $60FE); { bra.s * }
  machine_reset(tm);
  Check(fdc_open_image(tm, 0, tpath) = 0, 'timing open image');
  fdc_set_porta(tm, $01); { drive A side 0 }
  fdc_write(tm, $FF8609, $00);
  fdc_write(tm, $FF860B, $40);
  fdc_write(tm, $FF860D, $00);
  fdc_write(tm, $FF8606, $82); fdc_write(tm, $FF8604, 0); { track 0 }

  { 1. 32 us/byte transfer floor: sector 1 near the index pulse.
    512 bytes x 257 cycles = 131584 (old model: 4096). }
  fdc_write(tm, $FF8606, $84); fdc_write(tm, $FF8604, 1);
  t1 := cmd_wait_irq(tm, $80, 3000000);
  Check(t1 >= QWord(512 * 257), 't1 transfer floor');
  Check(t1 < QWord(REV div 2), 't1 no long wait');

  { 2. rotational latency: sector 9 (target 8/9 rev) takes much longer }
  fdc_write(tm, $FF8606, $84); fdc_write(tm, $FF8604, 9);
  t9 := cmd_wait_irq(tm, $80, 4000000);
  Check(t9 > t1 + QWord(REV div 2), 't9 rotational latency');
  Check(t9 < QWord(2 * REV), 't9 under 2 revs');

  { 3. E flag (bit 4) adds the 15 ms pre-execution delay }
  fdc_write(tm, $FF8606, $84); fdc_write(tm, $FF8604, 1);
  t_e := cmd_wait_irq(tm, $90, 4000000);
  Check(t_e >= QWord(512 * 257 + 120000), 'E flag 15 ms pre-delay');

  { 4. type-I seek timing with media: 10 tracks at rate 3 (3 ms) }
  fdc_write(tm, $FF8606, $86); fdc_write(tm, $FF8604, 10); { data = 10 }
  tm^.fdc.irq := 0;
  fdc_write(tm, $FF8606, $80);
  fdc_write(tm, $FF8604, $13); { seek, rate bits 3 = 3 ms/track }
  Check(tm^.fdc.track = 10, 'seek track updates immediately');
  Check(tm^.fdc.irq = 0, 'seek IRQ waits for the head');
  t0 := tm^.cycles;
  while (tm^.fdc.irq = 0) and (tm^.cycles - t0 < 1000000) do
    machine_run(tm, 256);
  t_seek := tm^.cycles - t0;
  Check((t_seek >= QWord(200000)) and (t_seek <= QWord(300000)),
    'seek 10 x 3 ms');

  { 5. verify flag (bit 2) adds the 15 ms head settle }
  fdc_write(tm, $FF8606, $86); fdc_write(tm, $FF8604, 11); { data = 11 }
  tm^.fdc.irq := 0;
  fdc_write(tm, $FF8606, $80);
  fdc_write(tm, $FF8604, $17); { seek + verify, rate 3 }
  t0 := tm^.cycles;
  while (tm^.fdc.irq = 0) and (tm^.cycles - t0 < 1000000) do
    machine_run(tm, 256);
  t_v := tm^.cycles - t0;
  Check((t_v >= QWord(120000)) and (t_v <= QWord(170000)),
    'verify 1 x 3 ms + 15 ms');

  { 6. no media: legacy instant completion (protects boot goldens) }
  Check(fdc_eject_image(tm, 0) = 0, 'timing eject');
  fdc_write(tm, $FF8606, $86); fdc_write(tm, $FF8604, 5);
  t_empty := cmd_wait_irq(tm, $13, 100000);
  Check(t_empty < QWord(10000), 'empty drive instant completion');

  { 7. the index-pulse log check is C-only (Pascal has no debug log) }

  machine_destroy(tm);
  DeleteFile(tpath);
end;

var
  path: string;
  f: File;
  sector: array[0..511] of Byte;
  zero: array[0..511] of Byte;
  i: LongInt;
  m: PMachine;
  fd: PFdc;
  { MSA test vars }
  mpath: string;
  mf: File;
  mhdr: array[0..9] of Byte;
  mlen: array[0..1] of Byte;
  mt24: array[0..23] of Byte;
  mt12: array[0..11] of Byte;

  m2: PMachine;
  bhdr: array[0..9] of Byte;

{ ---- FDC gaps: absent sectors + WRITE TRACK save buffer (DEVLOG §26) ---- }
{ descriptor track where only the listed sectors exist; sectors without a
  descriptor are absent from the image (Hatari STX_FindSector fails) }
procedure stx_sparse_track(var f: File; cyl, side: Integer;
                           const sectors: array of Integer;
                           const fills: array of Byte);
var
  sec: array[0..ST_SECTOR - 1] of Byte;
  i, n: Integer;
  b: Byte;
begin
  n := Length(sectors);
  put32le(f, 16 + LongWord(n) * 16 + LongWord(n) * ST_SECTOR);
  put32le(f, 0);              { fuzzy mask }
  put16le(f, n);              { sector count = descriptor count }
  put16le(f, 1);              { flags: sector descriptors }
  put16le(f, 0);              { track length }
  b := Byte(cyl or (side shl 7)); BlockWrite(f, b, 1);
  b := 0; BlockWrite(f, b, 1);  { type }
  for i := 0 to n - 1 do
  begin
    put32le(f, LongWord(i) * ST_SECTOR); { data offset rel. to track data }
    put16le(f, 0);             { bit position }
    put16le(f, 0);             { read time }
    b := Byte(cyl); BlockWrite(f, b, 1);
    b := Byte(side); BlockWrite(f, b, 1);
    b := Byte(sectors[i]); BlockWrite(f, b, 1);
    b := 2; BlockWrite(f, b, 1); { size code 2 = 512 bytes }
    put16le(f, 0);             { CRC }
    b := 0; BlockWrite(f, b, 1);
    b := 0; BlockWrite(f, b, 1);
  end;
  for i := 0 to n - 1 do
  begin
    FillChar(sec[0], ST_SECTOR, fills[i]);
    BlockWrite(f, sec[0], ST_SECTOR);
  end;
end;

procedure test_fdc_gaps;
const
  SP02: array[0..1] of Integer = (1, 3);   { t0s0: sector 2 absent }
  FL02: array[0..1] of Byte = ($11, $33);
  SP2: array[0..0] of Integer = (3);       { t2s0: only sector 3 }
  FL2: array[0..0] of Byte = ($55);
var
  m, m2: PMachine;
  tf: File;
  i, k: Integer;
  imgA: array[0..63] of Byte;
  imgB: array[0..31] of Byte;
  pat: array[0..63] of Byte;
  pat2: array[0..63] of Byte;
  sA, sB: array[0..0] of TRawSector;
  path, stpath: string;
  zero: array[0..ST_SECTOR - 1] of Byte;
begin
  path := '/tmp/test_fdc_gaps_pascal.stx';
  stpath := '/tmp/test_fdc_gaps_pascal.st';
  for i := 0 to 63 do
  begin
    imgA[i] := Byte(i * 3 + 1);
    pat[i] := Byte(i * 5 + 7);
    pat2[i] := Byte($80 + i);
  end;
  for i := 0 to 31 do imgB[i] := Byte($A0 + i);
  sA[0].id_track := 1; sA[0].id_head := 0; sA[0].id_sector := 1;
  sA[0].id_size := 2; sA[0].id_crc := $1234; sA[0].flags := 0; sA[0].fill := $99;
  sB[0].id_track := 1; sB[0].id_head := 1; sB[0].id_sector := 1;
  sB[0].id_size := 2; sB[0].id_crc := $5678; sB[0].flags := 0; sB[0].fill := $88;

  Assign(tf, path);
  Rewrite(tf, 1);
  stx_file_header(tf, 5);
  stx_sparse_track(tf, 0, 0, SP02, FL02);   { t0s0: 1,3 present }
  stx_simple_track(tf, 0, 1, 3, $77);       { t0s1: simple track }
  stx_raw_track(tf, 1, 0, 1, sA, 6268, $41, imgA, 64, 0); { t1s0 }
  stx_raw_track(tf, 1, 1, 1, sB, 6268, $41, imgB, 32, 0); { t1s1 }
  stx_sparse_track(tf, 2, 0, SP2, FL2);     { t2s0: only sector 3 }
  Close(tf);

  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $60FE); { bra.s * }
  machine_reset(m);

  Check(fdc_open_image(m, 0, path) = 0, 'gaps: open stx');
  Check((m^.fdc.geom_spt[0] = 3) and (m^.fdc.geom_heads[0] = 2) and
        (m^.fdc.geom_tracks[0] = 3), 'gaps: geometry');

  { absent sector (no descriptor) -> RNF, IRQ, no DMA write }
  for i := 0 to 511 do bus_write8(m, $4000 + i, $EE);
  fdc_read_sector(m, $01, 0, 2, $40);
  Check(m^.fdc.irq = 1, 'gaps: absent irq');
  Check((m^.fdc.status and STX_SECTOR_RNF) <> 0, 'gaps: absent rnf');
  Check((bus_read8(m, $4000) = $EE) and (bus_read8(m, $41FF) = $EE),
        'gaps: absent no dma write');

  { present sectors on the same track still read fine }
  fdc_read_sector(m, $01, 0, 1, $40);
  Check(bus_read8(m, $4000) = $11, 'gaps: sector 1 data');
  Check((m^.fdc.status and $38) = 0, 'gaps: sector 1 status');
  fdc_read_sector(m, $01, 0, 3, $40);
  Check(bus_read8(m, $4000) = $33, 'gaps: sector 3 data');
  Check((m^.fdc.status and $38) = 0, 'gaps: sector 3 status');

  { t2s0: sectors 1 and 2 absent, sector 3 present }
  fdc_read_sector(m, $01, 2, 1, $40);
  Check((m^.fdc.status and STX_SECTOR_RNF) <> 0, 'gaps: t2 sector 1 rnf');
  fdc_read_sector(m, $01, 2, 2, $40);
  Check((m^.fdc.status and STX_SECTOR_RNF) <> 0, 'gaps: t2 sector 2 rnf');
  fdc_read_sector(m, $01, 2, 3, $40);
  Check(bus_read8(m, $4000) = $55, 'gaps: t2 sector 3 data');
  Check((m^.fdc.status and $38) = 0, 'gaps: t2 sector 3 status');

  { simple tracks keep the zero-fill behavior (documented deviation) }
  fdc_read_sector(m, $00, 0, 2, $40);
  Check(bus_read8(m, $4000) = $00, 'gaps: simple zero fill');
  Check((m^.fdc.status and $38) = 0, 'gaps: simple status');
  Check(m^.fdc.irq = 1, 'gaps: simple irq');

  { READ ADDRESS on t2s0 must always return sector 3's ID field,
    whatever the rotational position (absent sectors are skipped) }
  for k := 0 to 3 do
  begin
    for i := 0 to 15 do bus_write8(m, $6000 + i, $EE);
    fdc_type3(m, $01, 2, $C0, $60, 4000000);
    Check(m^.fdc.irq = 1, 'gaps: readaddr t2 irq');
    Check(m^.fdc.dma_next_sector = 3, 'gaps: readaddr t2 next');
    Check(bus_read8(m, $6002) = 3, 'gaps: readaddr t2 id');
    Check(bus_read8(m, $6006) = $EE, 'gaps: readaddr t2 exactly 6');
  end;
  { READ ADDRESS on t0s0 never returns the absent sector 2 }
  for k := 0 to 5 do
  begin
    for i := 0 to 15 do bus_write8(m, $6000 + i, $EE);
    fdc_type3(m, $01, 0, $C0, $60, 4000000);
    Check(m^.fdc.irq = 1, 'gaps: readaddr t0 irq');
    Check(m^.fdc.dma_next_sector <> 2, 'gaps: readaddr t0 next');
    Check(bus_read8(m, $6002) <> 2, 'gaps: readaddr t0 id');
  end;

  { WRITE TRACK on STX (t1s0, 64-byte raw image): streams memory into
    the save buffer, then READ TRACK plays it back byte-exactly }
  for i := 0 to 63 do bus_write8(m, $6000 + i, pat[i]);
  fdc_type3(m, $01, 1, $F0, $60, 4000000);
  Check(m^.fdc.irq = 1, 'gaps: writetrack irq');
  Check((m^.fdc.status and $3C) = 0, 'gaps: writetrack status');
  Check((m^.fdc.wt_valid[0] = 1) and (m^.fdc.wt_size[0] = 64) and
        (m^.fdc.wt_track[0] = 1) and (m^.fdc.wt_side[0] = 0),
        'gaps: writetrack save buffer');
  for i := 0 to 127 do bus_write8(m, $6000 + i, $EE);
  fdc_type3(m, $01, 1, $E0, $60, 4000000);
  Check(m^.fdc.irq = 1, 'gaps: readback irq');
  for i := 0 to 63 do
    Check(bus_read8(m, $6000 + i) = pat[i], 'gaps: readback byte');
  Check(bus_read8(m, $6040) = $EE, 'gaps: readback exactly 64');

  { the written track shadows only its own track/side: t1s1 still
    streams its raw image }
  for i := 0 to 63 do bus_write8(m, $6000 + i, $EE);
  fdc_type3(m, $00, 1, $E0, $60, 4000000);
  Check(m^.fdc.irq = 1, 'gaps: other track irq');
  for i := 0 to 31 do
    Check(bus_read8(m, $6000 + i) = imgB[i], 'gaps: other track byte');
  Check(bus_read8(m, $6020) = $EE, 'gaps: other track exactly 32');

  { rewriting the same track replaces the save buffer }
  for i := 0 to 63 do bus_write8(m, $6000 + i, pat2[i]);
  fdc_type3(m, $01, 1, $F0, $60, 4000000);
  Check(m^.fdc.irq = 1, 'gaps: rewrite irq');
  Check((m^.fdc.status and $3C) = 0, 'gaps: rewrite status');
  for i := 0 to 127 do bus_write8(m, $6000 + i, $EE);
  fdc_type3(m, $01, 1, $E0, $60, 4000000);
  Check(m^.fdc.irq = 1, 'gaps: rewrite readback irq');
  for i := 0 to 63 do
    Check(bus_read8(m, $6000 + i) = pat2[i], 'gaps: rewrite readback byte');
  Check(bus_read8(m, $6040) = $EE, 'gaps: rewrite readback exactly 64');

  { sector reads are unaffected by the written track }
  fdc_read_sector(m, $01, 1, 1, $40);
  Check(bus_read8(m, $4000) = $99, 'gaps: sector read after writetrack');
  Check((m^.fdc.status and $38) = 0, 'gaps: sector read status');

  { eject frees the save buffer }
  Check(fdc_eject_image(m, 0) = 0, 'gaps: eject');
  Check((m^.fdc.wt_buf[0] = nil) and (m^.fdc.wt_valid[0] = 0),
        'gaps: eject frees save buffer');
  machine_destroy(m);

  { WRITE TRACK on a plain .ST image: not supported, lost-data status
    (Hatari FDC_WriteTrack_ST), no save buffer, image untouched }
  FillChar(zero[0], ST_SECTOR, 0);
  Assign(tf, stpath);
  Rewrite(tf, 1);
  for i := 0 to 2 * 9 - 1 do BlockWrite(tf, zero[0], ST_SECTOR);
  Close(tf);
  m2 := machine_create(1, 512 * 1024);
  bus_write32(m2, 0, $8000);
  bus_write32(m2, 4, $1000);
  bus_write16(m2, $1000, $60FE);
  machine_reset(m2);
  Check(fdc_open_image(m2, 0, stpath) = 0, 'gaps: open st');
  for i := 0 to 63 do bus_write8(m2, $6000 + i, $5A);
  fdc_type3(m2, $01, 0, $F0, $60, 4000000);
  Check(m2^.fdc.irq = 1, 'gaps: st writetrack irq');
  Check((m2^.fdc.status and $04) <> 0, 'gaps: st writetrack lost data');
  Check((m2^.fdc.wt_valid[0] = 0) and (m2^.fdc.wt_buf[0] = nil),
        'gaps: st writetrack no save buffer');
  { the image still reads back normally afterwards }
  fdc_read_sector(m2, $01, 0, 1, $40);
  Check(m2^.fdc.irq = 1, 'gaps: st read after irq');
  Check((m2^.fdc.status and $3C) = 0, 'gaps: st read after status');
  machine_destroy(m2);

  DeleteFile(path);
  DeleteFile(stpath);
end;

{ ---- variable sector sizes: 128 << (ID_Size and 3) (DEVLOG §27) ---- }
{ descriptor track with per-sector size codes; data offsets pack each
  sector's 128 << (code and 3) bytes; optional fuzzy mask between the
  descriptors and the data area }
procedure stx_sized_track(var f: File; cyl, side, n: Integer;
                          const codes, fills, sflags: array of Byte;
                          const mask: array of Byte; mask_len: LongWord);
var
  data_len, rec_size, off, sz: LongWord;
  buf: array[0..1023] of Byte;
  i: Integer;
  b: Byte;
begin
  data_len := 0; off := 0;
  for i := 0 to n - 1 do
    if (sflags[i] and STX_SECTOR_RNF) = 0 then
      data_len := data_len + (LongWord(128) shl (codes[i] and 3));
  rec_size := 16 + LongWord(n) * 16 + mask_len + data_len;
  put32le(f, rec_size);
  put32le(f, mask_len);
  put16le(f, n);
  put16le(f, 1);              { flags: sector descriptors }
  put16le(f, 0);              { track length }
  b := Byte(cyl or (side shl 7)); BlockWrite(f, b, 1);
  b := 0; BlockWrite(f, b, 1);
  for i := 0 to n - 1 do
  begin
    if (sflags[i] and STX_SECTOR_RNF) <> 0 then put32le(f, $DEADBEEF)
    else put32le(f, off);
    put16le(f, 0); put16le(f, 0);
    b := Byte(cyl); BlockWrite(f, b, 1);
    b := Byte(side); BlockWrite(f, b, 1);
    b := Byte(i + 1); BlockWrite(f, b, 1);
    b := codes[i]; BlockWrite(f, b, 1);
    put16le(f, 0);
    b := sflags[i]; BlockWrite(f, b, 1);
    b := 0; BlockWrite(f, b, 1);
    if (sflags[i] and STX_SECTOR_RNF) = 0 then
      off := off + (LongWord(128) shl (codes[i] and 3));
  end;
  if mask_len <> 0 then BlockWrite(f, mask[0], mask_len);
  for i := 0 to n - 1 do
  begin
    if (sflags[i] and STX_SECTOR_RNF) <> 0 then Continue;
    sz := LongWord(128) shl (codes[i] and 3);
    FillChar(buf[0], sz, fills[i]);
    BlockWrite(f, buf[0], sz);
  end;
end;

procedure clear_sent(m: PMachine; addr: LongWord; len: Integer);
var
  i: Integer;
begin
  for i := 0 to len - 1 do bus_write8(m, addr + LongWord(i), $EE);
end;

procedure test_stx_sectorsize;
const
  CODES4: array[0..3] of Byte = (0, 1, 2, 3);
  FILLS4: array[0..3] of Byte = ($11, $22, $33, $44);
  SFLAGS4: array[0..3] of Byte = (0, 0, 0, 0);
  CODE1: array[0..0] of Byte = ($83); { high bits masked: and 3 -> 1024 }
  FILL1: array[0..0] of Byte = ($55);
  SFLAGS1: array[0..0] of Byte = (0);
  CODES2: array[0..1] of Byte = (0, 2);
  FILLS2: array[0..1] of Byte = ($AB, $CD);
  SFLAGS2: array[0..1] of Byte = (STX_SECTOR_FUZZY, STX_SECTOR_FUZZY);
var
  m: PMachine;
  tf: File;
  i, k, next: Integer;
  plain, timed: Double;
  mask: array[0..639] of Byte;
  buf: array[0..1023] of Byte;
  b: Byte;
  meta: PStxSectorMeta;
  path: string;
begin
  path := '/tmp/test_fdc_size_pascal.stx';
  FillChar(mask[0], 128, $0F);        { sector 1: low nibble stable }
  FillChar(mask[128], 512, $F0);      { sector 2: high nibble stable }

  Assign(tf, path);
  Rewrite(tf, 1);
  stx_file_header(tf, 4);
  stx_sized_track(tf, 0, 0, 4, CODES4, FILLS4, SFLAGS4, mask, 0);   { t0s0 }
  stx_sized_track(tf, 1, 0, 1, CODE1, FILL1, SFLAGS1, mask, 0);     { t1s0 }
  stx_sized_track(tf, 2, 0, 2, CODES2, FILLS2, SFLAGS2, mask, 640); { t2s0 }
  { t3s0: one 128-byte sector with an 8-word timing table (word
    $0100 -> ~2x slow blocks), record at track_data + max_end(128) }
  put32le(tf, 16 + 16 + 128 + 4 + 16);
  put32le(tf, 0);
  put16le(tf, 1);
  put16le(tf, 1);
  put16le(tf, 0);
  b := 3; BlockWrite(tf, b, 1);
  b := 0; BlockWrite(tf, b, 1);
  put32le(tf, 0);                 { data offset }
  put16le(tf, 0); put16le(tf, 0);
  b := 3; BlockWrite(tf, b, 1);
  b := 0; BlockWrite(tf, b, 1);
  b := 1; BlockWrite(tf, b, 1);
  b := 0; BlockWrite(tf, b, 1);   { size code 0 }
  put16le(tf, 0);
  b := STX_SECTOR_TIMING; BlockWrite(tf, b, 1);
  b := 0; BlockWrite(tf, b, 1);
  FillChar(buf[0], 128, $66); BlockWrite(tf, buf[0], 128);
  put16le(tf, 5); put16le(tf, 16); { timing descriptor: 8 words }
  for i := 0 to 7 do
  begin
    b := $01; BlockWrite(tf, b, 1);
    b := $00; BlockWrite(tf, b, 1);
  end;
  Close(tf);

  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $60FE); { bra.s * }
  machine_reset(m);

  Check(fdc_open_image(m, 0, path) = 0, 'size: open');
  Check((m^.fdc.geom_spt[0] = 4) and (m^.fdc.geom_heads[0] = 1) and
        (m^.fdc.geom_tracks[0] = 4), 'size: geometry');

  { layout pass: per-slot offset+size in the decoded temp image
    (slot idx = cyl*4 + sector-1; heads=1, spt=4) }
  meta := m^.fdc.stx_meta[0];
  Check((meta <> nil) and (m^.fdc.stx_meta_count[0] = 16), 'size: meta');
  Check((meta[0].data_size = 128) and (meta[0].data_off = 0), 'size: slot0');
  Check((meta[1].data_size = 256) and (meta[1].data_off = 128), 'size: slot1');
  Check((meta[2].data_size = 512) and (meta[2].data_off = 384), 'size: slot2');
  Check((meta[3].data_size = 1024) and (meta[3].data_off = 896), 'size: slot3');
  Check((meta[4].data_size = 1024) and (meta[4].data_off = 1920), 'size: slot4');
  Check(meta[4].id_size = $83, 'size: mastered code kept');
  Check((meta[8].data_size = 128) and (meta[8].data_off = 4480), 'size: slot8');
  Check((meta[9].data_size = 512) and (meta[9].data_off = 4608), 'size: slot9');
  Check((meta[12].data_size = 128) and (meta[12].data_off = 6144), 'size: slot12');
  { fuzzy mask consumed SectorSize bytes per fuzzy sector (Hatari) }
  Check((meta[8].fuzzy_off = 0) and (meta[9].fuzzy_off = 128), 'size: fuzzy offs');
  { timing table: 128/16 = 8 words for the 128-byte sector }
  Check((m^.fdc.stx_timing_size[0] = 8) and (meta[12].timing_off = 0),
    'size: timing words');

  { reads transfer exactly the descriptor's size }
  clear_sent(m, $4000, $1800);
  fdc_read_sector(m, $01, 0, 1, $40);         { 128 bytes }
  for i := 0 to 127 do
    Check(bus_read8(m, $4000 + i) = $11, 'size: read 128');
  Check(bus_read8(m, $4080) = $EE, 'size: read 128 len');
  Check((m^.fdc.status and $38) = 0, 'size: read 128 status');
  Check(m^.fdc.irq = 1, 'size: read 128 irq');

  clear_sent(m, $4000, $1800);
  fdc_read_sector(m, $01, 0, 2, $40);         { 256 bytes }
  for i := 0 to 255 do
    Check(bus_read8(m, $4000 + i) = $22, 'size: read 256');
  Check(bus_read8(m, $4100) = $EE, 'size: read 256 len');
  Check((m^.fdc.status and $38) = 0, 'size: read 256 status');

  clear_sent(m, $4000, $1800);
  fdc_read_sector(m, $01, 0, 3, $40);         { 512 bytes }
  for i := 0 to 511 do
    Check(bus_read8(m, $4000 + i) = $33, 'size: read 512');
  Check(bus_read8(m, $4200) = $EE, 'size: read 512 len');
  Check((m^.fdc.status and $38) = 0, 'size: read 512 status');

  clear_sent(m, $4000, $1800);
  fdc_read_sector(m, $01, 0, 4, $40);         { 1024 bytes }
  for i := 0 to 1023 do
    Check(bus_read8(m, $4000 + i) = $44, 'size: read 1024');
  Check(bus_read8(m, $4400) = $EE, 'size: read 1024 len');
  Check((m^.fdc.status and $38) = 0, 'size: read 1024 status');

  clear_sent(m, $4000, $1800);
  fdc_read_sector(m, $01, 1, 1, $40);         { t1s0: 1024 bytes }
  for i := 0 to 1023 do
    Check(bus_read8(m, $4000 + i) = $55, 'size: read t1');
  Check(bus_read8(m, $4400) = $EE, 'size: read t1 len');
  Check((m^.fdc.status and $38) = 0, 'size: read t1 status');

  { fuzzy sectors: exact length + masked bits stable }
  clear_sent(m, $4000, $1800);
  fdc_read_sector(m, $01, 2, 1, $40);         { 128-byte fuzzy }
  for i := 0 to 127 do
    Check((bus_read8(m, $4000 + i) and $0F) = $0B, 'size: fuzzy 128');
  Check(bus_read8(m, $4080) = $EE, 'size: fuzzy 128 len');
  Check((m^.fdc.status and $38) = 0, 'size: fuzzy 128 status');

  clear_sent(m, $4000, $1800);
  fdc_read_sector(m, $01, 2, 2, $40);         { 512-byte fuzzy }
  for i := 0 to 511 do
    Check((bus_read8(m, $4000 + i) and $F0) = $C0, 'size: fuzzy 512');
  Check(bus_read8(m, $4200) = $EE, 'size: fuzzy 512 len');
  Check((m^.fdc.status and $38) = 0, 'size: fuzzy 512 status');

  clear_sent(m, $4000, $1800);
  fdc_read_sector(m, $01, 3, 1, $40);         { timing sector }
  for i := 0 to 127 do
    Check(bus_read8(m, $4000 + i) = $66, 'size: read timing');
  Check(bus_read8(m, $4080) = $EE, 'size: read timing len');
  Check((m^.fdc.status and $38) = 0, 'size: read timing status');

  { READ ADDRESS returns the mastered size code of the next sector }
  for k := 0 to 3 do
  begin
    clear_sent(m, $6000, 16);
    fdc_type3(m, $01, 0, $C0, $60, 4000000);
    Check(m^.fdc.irq = 1, 'size: readaddr irq');
    next := m^.fdc.dma_next_sector;
    Check((next >= 1) and (next <= 4), 'size: readaddr next');
    Check(bus_read8(m, $6002) = next, 'size: readaddr sector');
    Check(bus_read8(m, $6003) = CODES4[next - 1], 'size: readaddr code');
  end;

  { READ TRACK synthesis uses each sector's size (data at
    120/350/708/1322, GAP5 padding from 2388) }
  clear_sent(m, $6000, $2000);
  fdc_type3(m, $01, 0, $E0, $60, 6000000);
  Check(m^.fdc.irq = 1, 'size: readtrack irq');
  Check(bus_read8(m, $6000 + 120) = $11, 'size: rt s1 a');
  Check(bus_read8(m, $6000 + 247) = $11, 'size: rt s1 b');
  Check(bus_read8(m, $6000 + 350) = $22, 'size: rt s2 a');
  Check(bus_read8(m, $6000 + 605) = $22, 'size: rt s2 b');
  Check(bus_read8(m, $6000 + 708) = $33, 'size: rt s3 a');
  Check(bus_read8(m, $6000 + 1219) = $33, 'size: rt s3 b');
  Check(bus_read8(m, $6000 + 1322) = $44, 'size: rt s4 a');
  Check(bus_read8(m, $6000 + 2345) = $44, 'size: rt s4 b');
  Check(bus_read8(m, $6000 + 2400) = $4E, 'size: rt pad a');
  Check(bus_read8(m, $6000 + 6267) = $4E, 'size: rt pad b');

  { variable bit rate scales with the sector size: the 128-byte
    timing sector (word $0100) reads at ~2x the plain 128-byte rate }
  plain := measure_read(m, $01, 0, 1, $60) / 128.0;
  timed := measure_read(m, $01, 3, 1, $60) / 128.0;
  Check((plain > 250.0) and (plain < 265.0), 'size: plain rate');
  Check((timed / plain > 1.8) and (timed / plain < 2.2), 'size: timed rate');

  Check(fdc_eject_image(m, 0) = 0, 'size: eject');
  machine_destroy(m);
  DeleteFile(path);
end;

begin
  path := '/tmp/test_fdc_pascal.st';
  FillChar(sector[0], 512, $5A);
  FillChar(zero[0], 512, 0);
  Assign(f, path);
  Rewrite(f, 1);
  for i := 0 to (80 * 1 * 9 * 512) div 512 - 1 do
  begin
    if i = 0 then BlockWrite(f, sector[0], 512)
    else BlockWrite(f, zero[0], 512);
  end;
  Close(f);

  m := machine_create(1, 512 * 1024);
  bus_write32(m, 0, $8000);
  bus_write32(m, 4, $1000);
  bus_write16(m, $1000, $60FE); { bra.s * — spin while the FDC works }
  machine_reset(m);
  Check(fdc_open_image(m, 0, path) = 0, 'open image');

  fd := @m^.fdc;
  { emulate TOS-style access: select FDC registers via the control word
    (0xFF8606) and read/write them through the data word (0xFF8604) }
  fdc_write(m, $FF8606, $82); fdc_write(m, $FF8604, 0);    { track = 0 }
  fdc_write(m, $FF8606, $84); fdc_write(m, $FF8604, 1);    { sector = 1 }
  fdc_write(m, $FF8609, $00);                               { dma addr high }
  fdc_write(m, $FF860B, $40);                               { dma addr mid }
  fdc_write(m, $FF860D, $00);                               { dma addr low }
  fdc_write(m, $FF8606, $80);                               { select cmd/status }
  fdc_write(m, $FF8604, $80); { READ SECTOR (single) }
  machine_run(m, 3000000); { rotational latency + 512 bytes at 32 us/byte }
  Check(bus_read8(m, $4000) = $5A, 'byte0');
  Check(bus_read8(m, $4000 + 511) = $5A, 'byte511');
  Check(fd^.irq = 1, 'irq');

  { runtime eject (M7 disk UI): present cleared, idempotent, and a
    subsequent read on the empty drive reports the error status bit }
  Check(fdc_eject_image(m, 0) = 0, 'eject ok');
  Check(fd^.present[0] = 0, 'eject clears present');
  Check(fd^.img_name[0] = '', 'eject clears name');
  Check(fdc_eject_image(m, 0) = 0, 'eject idempotent');
  Check(fdc_eject_image(m, 2) = -1, 'eject invalid drive');
  fdc_write(m, $FF8606, $84); fdc_write(m, $FF8604, 1);
  fdc_write(m, $FF8606, $80); fdc_write(m, $FF8604, $80);
  machine_run(m, 1000);
  Check((fd^.status and $04) <> 0, 'read on empty drive errors');

  { ---- MSA image (M4): magic-detected, RLE-decoded, read-only ---- }
  mpath := '/tmp/test_fdc_pascal.msa';
  mhdr[0] := $0E; mhdr[1] := $0F; mhdr[2] := $00; mhdr[3] := $09;
  mhdr[4] := $00; mhdr[5] := $01; mhdr[6] := $00; mhdr[7] := $00;
  mhdr[8] := $00; mhdr[9] := $01;   { magic, spt=9, sides-1=1, tracks 0..1 }
  Assign(mf, mpath);
  Rewrite(mf, 1);
  BlockWrite(mf, mhdr[0], 10);
  { t0s0: raw track, sector 1 = $5A, rest 0 }
  mlen[0] := $12; mlen[1] := $00;   { 4608 = 9*512 raw }
  BlockWrite(mf, mlen[0], 2);
  FillChar(sector[0], 512, $5A); BlockWrite(mf, sector[0], 512);
  FillChar(sector[0], 512, 0);
  for i := 1 to 8 do BlockWrite(mf, sector[0], 512);
  { t0s1: RLE: 16 literals $10..$1F, run 496 x $A5, run 4096 x 0 }
  for i := 0 to 15 do mt24[i] := $10 + i;
  mt24[16] := $E5; mt24[17] := $A5; mt24[18] := $01; mt24[19] := $F0;
  mt24[20] := $E5; mt24[21] := $00; mt24[22] := $10; mt24[23] := $00;
  mlen[0] := $00; mlen[1] := $18;   { 24 bytes }
  BlockWrite(mf, mlen[0], 2);
  BlockWrite(mf, mt24[0], 24);
  { t1s0: RLE with literal $E5: run 1 x $E5, run 511 x $5A, run 4096 x 0 }
  mt12[0] := $E5; mt12[1] := $E5; mt12[2] := $00; mt12[3] := $01;
  mt12[4] := $E5; mt12[5] := $5A; mt12[6] := $01; mt12[7] := $FF;
  mt12[8] := $E5; mt12[9] := $00; mt12[10] := $10; mt12[11] := $00;
  mlen[0] := $00; mlen[1] := $0C;   { 12 bytes }
  BlockWrite(mf, mlen[0], 2);
  BlockWrite(mf, mt12[0], 12);
  { t1s1: raw track, sector 1 = $C3, rest 0 }
  mlen[0] := $12; mlen[1] := $00;
  BlockWrite(mf, mlen[0], 2);
  FillChar(sector[0], 512, $C3); BlockWrite(mf, sector[0], 512);
  FillChar(sector[0], 512, 0);
  for i := 1 to 8 do BlockWrite(mf, sector[0], 512);
  Close(mf);

  Check(fdc_open_image(m, 0, mpath) = 0, 'msa open');
  Check(fd^.present[0] = 1, 'msa present');
  Check(fd^.img_readonly[0] = 1, 'msa readonly');
  Check(fd^.img_name[0] = mpath, 'msa name');
  Check((fd^.geom_spt[0] = 9) and (fd^.geom_heads[0] = 2) and
        (fd^.geom_tracks[0] = 2), 'msa geom');

  { t0s0s1: raw track reads back $5A (porta $01 = drive A side 0) }
  fdc_read_sector(m, $01, 0, 1, $40);
  Check(bus_read8(m, $4000) = $5A, 'msa t0s0 byte0');
  Check(bus_read8(m, $4000 + 511) = $5A, 'msa t0s0 byte511');

  { t0s1s1: RLE track — literals then run (porta $00 = side 1) }
  fdc_read_sector(m, $00, 0, 1, $42);
  Check(bus_read8(m, $4200) = $10, 'msa rle literal0');
  Check(bus_read8(m, $4200 + 15) = $1F, 'msa rle literal15');
  Check(bus_read8(m, $4200 + 16) = $A5, 'msa rle run start');
  Check(bus_read8(m, $4200 + 511) = $A5, 'msa rle run end');

  { t1s0s1: literal $E5 via run, then $5A run }
  fdc_read_sector(m, $01, 1, 1, $44);
  Check(bus_read8(m, $4400) = $E5, 'msa literal E5');
  Check(bus_read8(m, $4400 + 1) = $5A, 'msa t1s0 byte1');
  Check(bus_read8(m, $4400 + 511) = $5A, 'msa t1s0 byte511');

  { t1s1s1: second raw track at the correct absolute offset }
  fdc_read_sector(m, $00, 1, 1, $46);
  Check(bus_read8(m, $4600) = $C3, 'msa t1s1 byte0');
  { t1s1s9: last sector of the image is zero-filled raw data }
  fdc_read_sector(m, $00, 1, 9, $46);
  Check(bus_read8(m, $4600) = $00, 'msa t1s1s9 zero');

  { write attempt on the read-only MSA image: write-protect error }
  fdc_set_porta(m, $01);
  fdc_write(m, $FF8609, $00); fdc_write(m, $FF860B, $48); fdc_write(m, $FF860D, $00);
  fdc_write(m, $FF8606, $82); fdc_write(m, $FF8604, 0);
  fdc_write(m, $FF8606, $84); fdc_write(m, $FF8604, 1);
  fdc_write(m, $FF8606, $80); fdc_write(m, $FF8604, $A0);
  machine_run(m, 1000);
  Check((fd^.status and $40) <> 0, 'msa write protect');
  { data untouched }
  fdc_read_sector(m, $01, 0, 1, $40);
  Check(bus_read8(m, $4000) = $5A, 'msa data untouched');

  { state round-trip: read-only flag recomputed on load }
  Check(machine_save_state(m, '/tmp/test_fdc_msa_pas.stst') = 0, 'msa state save');
  m2 := machine_create(1, 512 * 1024);
  Check(machine_load_state(m2, '/tmp/test_fdc_msa_pas.stst') = 0, 'msa state load');
  Check(m2^.fdc.present[0] = 1, 'msa state present');
  Check(m2^.fdc.img_readonly[0] = 1, 'msa state readonly');
  Check(m2^.fdc.img_name[0] = mpath, 'msa state name');
  fdc_read_sector(m2, $01, 0, 1, $40);
  Check(bus_read8(m2, $4000) = $5A, 'msa state read');
  machine_destroy(m2);
  DeleteFile('/tmp/test_fdc_msa_pas.stst');

  { corrupt MSA files are rejected }
  bhdr[0] := $0E; bhdr[1] := $0F; bhdr[2] := $00; bhdr[3] := $09;
  bhdr[4] := $00; bhdr[5] := $01; bhdr[6] := $00; bhdr[7] := $00;
  bhdr[8] := $00; bhdr[9] := $01;
  Assign(mf, '/tmp/test_fdc_bad.msa');
  Rewrite(mf, 1);
  BlockWrite(mf, bhdr[0], 4);   { truncated header }
  Close(mf);
  Check(fdc_open_image(m, 0, '/tmp/test_fdc_bad.msa') = -1, 'msa truncated rejected');
  Assign(mf, '/tmp/test_fdc_bad.msa');
  Rewrite(mf, 1);
  bhdr[2] := $00; bhdr[3] := $00;   { spt = 0: invalid }
  BlockWrite(mf, bhdr[0], 10);
  Close(mf);
  Check(fdc_open_image(m, 0, '/tmp/test_fdc_bad.msa') = -1, 'msa bad spt rejected');
  DeleteFile('/tmp/test_fdc_bad.msa');
  DeleteFile(mpath);

  test_stx;
  test_stx_protection;
  test_stx_rawtrack;
  test_stx_timing;
  test_precise_timing;
  test_fdc_gaps;
  test_stx_sectorsize;

  machine_destroy(m);
  DeleteFile(path);
  if failures = 0 then WriteLn('test_fdc: ALL PASS');
  if failures <> 0 then Halt(1);
end.
