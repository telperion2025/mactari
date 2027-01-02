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
  Check(fdc_open_image(tm, 0, bad) = -1, 'stx size code rejected');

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
  test_precise_timing;

  machine_destroy(m);
  DeleteFile(path);
  if failures = 0 then WriteLn('test_fdc: ALL PASS');
  if failures <> 0 then Halt(1);
end.
