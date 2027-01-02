{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ st_fdc.pas — WD1772 floppy controller + DMA + ACSI.  Ported from src/fdc.c. }
unit st_fdc;

{$mode objfpc}{$H+}

interface

uses
  st_types, st_sys, st_mfp;

const
  ST_SPT = 9;
  ST_TRACKS = 80;
  ST_SECTOR = 512;

  { WD1772 timing model (mirrors include/fdc.h): bytes shift at 32 us
    each (250 kbit/s), one revolution is 200 ms (300 RPM), step rates
    are 6/12/2/3 ms by command bits 0-1, head settle is 15 ms (v flag,
    bit 2) and the E flag (bit 4) adds a 15 ms pre-delay. }
  FDC_BYTE_US = 32.0;
  FDC_REV_MS = 200.0;
  FDC_SETTLE_MS = 15.0;
  FDC_ID_LEAD_BYTES = 40;

procedure fdc_reset(m: PMachine);
procedure fdc_write(m: PMachine; a: LongWord; v: Word);
function  fdc_read(m: PMachine; a: LongWord): Word;
procedure fdc_tick(m: PMachine);
procedure fdc_advance(m: PMachine; cpu_cycles: QWord);
procedure fdc_set_porta(m: PMachine; porta: Byte); { PSG port A: drive/side select }
function  fdc_open_image(m: PMachine; drive: Integer; const path: string): Integer;
{ Close any image on a drive and free its STX protection metadata. }
procedure fdc_unload_image(m: PMachine; drive: Integer);
function  fdc_open_hd(m: PMachine; const path: string): Integer;
{ eject a floppy at runtime: close image, clear present, abort any
  in-progress DMA on that drive so the CPU cannot hang on DRQ }
function  fdc_eject_image(m: PMachine; drive: Integer): Integer;
procedure fdc_close(m: PMachine);

implementation

uses
  SysUtils, BaseUnix;   { GetTempDir/DeleteFile/IntToStr, fpGetPid }

const
  { Default timing table for revision-0 files (Hatari TimingDataDefault,
    Macrodos): 1 unit = 32 FDC cycles + 28 per 16-byte block, so
    $7f/$80 is a standard block (4092-4124 cycles) }
  stx_timing_default: array[0..31] of Word = (
    $7f,$7f,$7f,$7f,$7f,$7f,$7f,$7f,
    $85,$85,$85,$85,$85,$85,$85,$85,
    $79,$79,$79,$79,$79,$79,$79,$79,
    $7f,$7f,$7f,$7f,$7f,$7f,$7f,$7f);

var
  msa_counter: Integer = 0;
  stx_counter: Integer = 0;

procedure fdc_reset(m: PMachine);
var
  f: PFdc;
  i: Integer;
begin
  f := @m^.fdc;
  f^.status := $00;
  f^.track := 0; f^.sector := 1; f^.data := 0;
  f^.cmd := 0;
  f^.irq := 0; f^.drq := 0;
  f^.dma_addr := 0; f^.dma_mode := 0; f^.sector_count := 0;
  f^.dma_active := 0; f^.pending_cmd := 0; f^.sector_bytes_left := 0;
  f^.dma_next_sector := 0;
  f^.cur_drive := 0; f^.cur_side := 0; f^.selected := 0;
  for i := 0 to 1 do
  begin
    f^.geom_spt[i] := ST_SPT;
    f^.geom_heads[i] := 1;
    f^.geom_tracks[i] := ST_TRACKS;
  end;
end;

procedure fdc_close(m: PMachine);
var
  f: PFdc;
  i: Integer;
begin
  f := @m^.fdc;
  for i := 0 to 1 do
    fdc_unload_image(m, i);
  if f^.hd_name <> '' then
  begin
    Close(f^.hd_img);
    f^.hd_name := '';
  end;
end;

procedure detect_geom(f: PFdc; drive: Integer);
var
  size, sectors: Int64;
begin
  size := FileSize(f^.img[drive]);
  sectors := size div ST_SECTOR;
  f^.geom_tracks[drive] := ST_TRACKS;
  if sectors > ST_SPT * ST_TRACKS then f^.geom_heads[drive] := 2
  else f^.geom_heads[drive] := 1;
  f^.geom_spt[drive] := ST_SPT;
  f^.present[drive] := 1;
end;

function open_rw(var f: File; const path: string): Boolean;
begin
  Assign(f, path);
  FileMode := 2;
  {$I-} Reset(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    FileMode := 0;
    {$I-} Reset(f, 1); {$I+}
    if IOResult <> 0 then Exit(False);
  end;
  Result := True;
end;

{ MSA (Magic Shadow Archiver) support, ported from src/fdc.c.
  Format (all words big-endian): header = magic $0E0F, sectors/track,
  sides-1, starting track, ending track; then one block per track+side
  in alternating side order: word data length + data. Length = 512*spt
  means a raw track; shorter means RLE ($E5 <byte> <word count BE> runs,
  everything else literal). The decode lands in a temp file in absolute
  .ST layout (tracks before the starting track zero-filled) and is
  read-only: writes get the WD1772 write-protect error. }

function msa_tmpname(drive: Integer): string;
begin
  Inc(msa_counter);
  Result := GetTempDir + 'mactari_msa_' + IntToStr(fpGetPid) + '_' +
    IntToStr(drive) + '_' + IntToStr(msa_counter) + '.tmp';
end;

function msa_open(m: PMachine; drive: Integer; const path: string): Integer;
var
  f: PFdc;
  fin, fout: File;
  hdr: array[0..9] of Byte;
  lenb: array[0..1] of Byte;
  zero: array[0..ST_SECTOR - 1] of Byte;
  buf, raw: array of Byte;
  spt, sides, trk0, trk1, t, s, track_bytes: Integer;
  len, n, i, produced, c, d, run: Integer;
  tmp: string;

  procedure fail;
  begin
    Close(fin);
    Close(fout);
    DeleteFile(tmp);
  end;

begin
  f := @m^.fdc;
  Result := -1;
  Assign(fin, path);
  {$I-} Reset(fin, 1); {$I+}
  if IOResult <> 0 then Exit;
  n := 0;
  BlockRead(fin, hdr[0], 10, n);
  if n <> 10 then begin Close(fin); Exit; end;
  spt := (hdr[2] shl 8) or hdr[3];
  sides := ((hdr[4] shl 8) or hdr[5]) + 1;
  trk0 := (hdr[6] shl 8) or hdr[7];
  trk1 := (hdr[8] shl 8) or hdr[9];
  if (spt < 1) or (spt > 32) or (sides < 1) or (sides > 2) or
     (trk0 > trk1) or (trk1 > 255) then
  begin
    Close(fin);
    Exit;
  end;
  track_bytes := spt * ST_SECTOR;
  SetLength(buf, track_bytes);
  tmp := msa_tmpname(drive);
  Assign(fout, tmp);
  {$I-} Rewrite(fout, 1); {$I+}
  if IOResult <> 0 then begin Close(fin); Exit; end;

  FillChar(zero[0], ST_SECTOR, 0);
  { zero-fill tracks before the starting track (absolute offsets) }
  for t := 0 to trk0 * sides - 1 do
    for s := 0 to spt - 1 do
      BlockWrite(fout, zero[0], ST_SECTOR);

  for t := trk0 to trk1 do
    for s := 0 to sides - 1 do
    begin
      n := 0;
      BlockRead(fin, lenb[0], 2, n);
      if n <> 2 then begin fail; Exit; end;
      len := (lenb[0] shl 8) or lenb[1];
      if len = track_bytes then
      begin
        { uncompressed track }
        n := 0;
        BlockRead(fin, buf[0], track_bytes, n);
        if n <> track_bytes then begin fail; Exit; end;
      end
      else if len < track_bytes then
      begin
        { RLE-compressed track: decode from a memory copy of the data }
        SetLength(raw, len);
        n := 0;
        if len > 0 then BlockRead(fin, raw[0], len, n);
        if n <> len then begin fail; Exit; end;
        produced := 0;
        i := 0;
        while (i < len) and (produced < track_bytes) do
        begin
          c := raw[i];
          Inc(i);
          if c <> $E5 then
          begin
            buf[produced] := c;
            Inc(produced);
          end
          else
          begin
            if i + 2 >= len then begin fail; Exit; end;
            d := raw[i];
            run := (raw[i + 1] shl 8) or raw[i + 2];
            Inc(i, 3);
            if (run < 1) or (produced + run > track_bytes) then begin fail; Exit; end;
            FillChar(buf[produced], run, Byte(d));
            Inc(produced, run);
          end;
        end;
        if produced <> track_bytes then begin fail; Exit; end; { under-run }
      end
      else
      begin
        fail; { length larger than a whole track: corrupt }
        Exit;
      end;
      BlockWrite(fout, buf[0], track_bytes);
    end;

  Close(fin);
  Close(fout);
  { reopen the temp file read-only as the drive image }
  Assign(f^.img[drive], tmp);
  FileMode := 0;
  {$I-} Reset(f^.img[drive], 1); {$I+}
  if IOResult <> 0 then begin DeleteFile(tmp); Exit; end;
  f^.img_name[drive] := path;
  f^.img_tmpname[drive] := tmp;
  f^.geom_spt[drive] := spt;
  f^.geom_heads[drive] := sides;
  f^.geom_tracks[drive] := trk1 + 1;
  f^.present[drive] := 1;
  f^.img_readonly[drive] := 1;
  Result := 0;
end;

{ STX (Pasti) support, ported from src/fdc.c.  All multi-byte values
  little-endian.  File header (16 bytes): "RSY\0" magic, word version,
  word tool, word reserved, byte track record count, byte revision,
  long reserved.  Then one track record per track+side, advanced by the
  record size: 16-byte track header (long record size, long fuzzy mask
  size, word sector count, word flags (bit 0 = sector descriptors,
  bit 6 = raw MFM track image, bit 7 = image sync word), word track
  length, byte track number (bit 7 = side), byte type).  Simple tracks
  (flags bit 0 clear) store sectorCount x 512 bytes right after the
  header, sectors 1..N in order; complex tracks (bit 0 set) store
  sectorCount 16-byte descriptors (long data offset relative to the
  data area, word bit position, word read time, byte address track,
  head, sector number, size code (128 << code), word CRC, byte flags
  (bit 7 fuzzy, bit 5 deleted, bit 4 RNF, bit 3 CRC error, bit 0
  timing), byte reserved) then the data area.  The decode lands in a
  temp file in absolute .ST layout and is read-only.  Protection
  features this emulator cannot represent (raw track images, fuzzy
  masks/bytes, deleted/RNF/CRC-error sectors, non-512-byte sectors,
  timing records) are rejected with a clear error on stderr. }

function stx_tmpname(drive: Integer): string;
begin
  Inc(stx_counter);
  Result := GetTempDir + 'mactari_stx_' + IntToStr(fpGetPid) + '_' +
    IntToStr(drive) + '_' + IntToStr(stx_counter) + '.tmp';
end;

function stx_u16(const buf: array of Byte; p: Integer): Integer;
begin
  Result := buf[p] or (buf[p + 1] shl 8);
end;

function stx_u32(const buf: array of Byte; p: Integer): LongWord;
begin
  Result := LongWord(buf[p]) or (LongWord(buf[p + 1]) shl 8) or
            (LongWord(buf[p + 2]) shl 16) or (LongWord(buf[p + 3]) shl 24);
end;

{ ---- STX protection metadata helpers ---- }
{ lookup by (cyl, side, sector); nil when the drive has no metadata }
function stx_meta_find(f: PFdc; drive, cyl, side, sector: Integer): PStxSectorMeta;
var
  idx: LongWord;
begin
  Result := nil;
  if (f^.stx_meta[drive] = nil) or (sector < 1) or (cyl < 0) or (side < 0) then Exit;
  idx := LongWord(cyl * f^.geom_heads[drive] + side) * LongWord(f^.geom_spt[drive])
         + LongWord(sector - 1);
  if idx >= f^.stx_meta_count[drive] then Exit;
  Result := @f^.stx_meta[drive][idx];
end;

{ deterministic per-byte random source for fuzzy bits: reads at
  different cycle counts give different bits, and a saved state
  replays identically (hash of cycles + position) }
function stx_fuzzy_rand(m: PMachine; salt: LongWord): Byte;
var
  h: LongWord;
begin
  h := LongWord(m^.cycles) * LongWord(2654435761);
  h := h xor (salt * LongWord(2246822519));
  h := h xor (LongWord(m^.fdc.track) * 40503 + LongWord(m^.fdc.sector) * 277
       + LongWord(m^.fdc.cur_side) * 131 + LongWord(m^.fdc.cur_drive) * 17);
  h := h xor (h shr 15); h := h * LongWord(3266489917); h := h xor (h shr 16);
  Result := Byte(h);
end;

procedure fdc_unload_image(m: PMachine; drive: Integer);
var
  f: PFdc;
begin
  f := @m^.fdc;
  if (drive < 0) or (drive > 1) then Exit;
  if f^.present[drive] <> 0 then
  begin
    Close(f^.img[drive]);
    if f^.img_readonly[drive] <> 0 then DeleteFile(f^.img_tmpname[drive]);
  end;
  if f^.stx_meta[drive] <> nil then
  begin
    FreeMem(f^.stx_meta[drive]);
    f^.stx_meta[drive] := nil;
  end;
  f^.stx_meta_count[drive] := 0;
  if f^.stx_fuzzy[drive] <> nil then
  begin
    FreeMem(f^.stx_fuzzy[drive]);
    f^.stx_fuzzy[drive] := nil;
  end;
  f^.stx_fuzzy_size[drive] := 0;
  if f^.stx_raw[drive] <> nil then
  begin
    FreeMem(f^.stx_raw[drive]);
    f^.stx_raw[drive] := nil;
  end;
  f^.stx_raw_count[drive] := 0;
  if f^.stx_track_blob[drive] <> nil then
  begin
    FreeMem(f^.stx_track_blob[drive]);
    f^.stx_track_blob[drive] := nil;
  end;
  f^.stx_track_blob_size[drive] := 0;
  if f^.stx_timing[drive] <> nil then
  begin
    FreeMem(f^.stx_timing[drive]);
    f^.stx_timing[drive] := nil;
  end;
  f^.stx_timing_size[drive] := 0;
  if f^.wt_buf[drive] <> nil then
  begin
    FreeMem(f^.wt_buf[drive]);
    f^.wt_buf[drive] := nil;
  end;
  f^.wt_size[drive] := 0;
  f^.wt_valid[drive] := 0;
  f^.dma_next_sector := 0;
  f^.present[drive] := 0;
  f^.img_readonly[drive] := 0;
  f^.img_tmpname[drive] := '';
  f^.img_name[drive] := '';
end;

function stx_open(m: PMachine; drive: Integer; const path: string): Integer;
var
  f: PFdc;
  fin, fout: File;
  buf: array of Byte;
  zero: array[0..ST_SECTOR - 1] of Byte;
  size: Int64;
  p, t, s, n, i, total: Integer;
  track_count, cyl, side, spt, heads, tracks, snum: Integer;
  sector_count, flags, sflags, scode, mfm_size: Integer;
  rec_size, fuzzy, off: LongWord;
  fuzzy_needed, fuzzy_total, fuzzy_base, fuzzy_cur: LongWord;
  raw_total, raw_base: LongWord;
  timing_words_total, timing_base, default_timing_off: LongWord;
  max_end, track_timing_words: LongWord;
  ssize, copy, layout_total, run: LongWord;
  data_area, src, dest: Integer;
  track_data: Int64;
  hdr, img_size, img_hdr, revision: Integer;
  any_meta, saw_descr, saw_raw, saw_rev0_timing, simple: Boolean;
  tmp: string;
  meta: PStxSectorMeta;
  ti: PStxTrackInfo;
  idx, tbase: LongWord;

  procedure fail;
  begin
    Close(fout);
    DeleteFile(tmp);
  end;

  procedure free_meta;
  begin
    if f^.stx_meta[drive] <> nil then
    begin
      FreeMem(f^.stx_meta[drive]);
      f^.stx_meta[drive] := nil;
    end;
    f^.stx_meta_count[drive] := 0;
    if f^.stx_fuzzy[drive] <> nil then
    begin
      FreeMem(f^.stx_fuzzy[drive]);
      f^.stx_fuzzy[drive] := nil;
    end;
    f^.stx_fuzzy_size[drive] := 0;
    if f^.stx_raw[drive] <> nil then
    begin
      FreeMem(f^.stx_raw[drive]);
      f^.stx_raw[drive] := nil;
    end;
    f^.stx_raw_count[drive] := 0;
    if f^.stx_track_blob[drive] <> nil then
    begin
      FreeMem(f^.stx_track_blob[drive]);
      f^.stx_track_blob[drive] := nil;
    end;
    f^.stx_track_blob_size[drive] := 0;
    if f^.stx_timing[drive] <> nil then
    begin
      FreeMem(f^.stx_timing[drive]);
      f^.stx_timing[drive] := nil;
    end;
    f^.stx_timing_size[drive] := 0;
  end;

begin
  f := @m^.fdc;
  Result := -1;
  spt := 0; heads := 0; tracks := 0;
  any_meta := False; saw_descr := False; saw_raw := False;
  saw_rev0_timing := False;
  fuzzy_needed := 0; fuzzy_total := 0; raw_total := 0;
  timing_words_total := 0; default_timing_off := 0; revision := 0;
  Assign(fin, path);
  {$I-} Reset(fin, 1); {$I+}
  if IOResult <> 0 then Exit;
  size := FileSize(fin);
  if (size < 16) or (size > 32 * 1024 * 1024) then
  begin
    Close(fin);
    Exit;
  end;
  SetLength(buf, Integer(size));
  n := 0;
  BlockRead(fin, buf[0], Integer(size), n);
  Close(fin);
  if n <> size then Exit;
  if (buf[0] <> $52) or (buf[1] <> $53) or (buf[2] <> $59) or (buf[3] <> 0) then
    Exit;
  track_count := buf[10];
  if track_count < 1 then Exit;
  revision := buf[11];

  { pass 1: validate every track record and compute the geometry }
  p := 16;
  for t := 0 to track_count - 1 do
  begin
    if p + 16 > size then Exit;
    rec_size := stx_u32(buf, p);
    fuzzy := stx_u32(buf, p + 4);
    sector_count := stx_u16(buf, p + 8);
    flags := stx_u16(buf, p + 10);
    mfm_size := stx_u16(buf, p + 12);
    cyl := buf[p + 14] and $7F;
    side := buf[p + 14] shr 7;
    max_end := 0; track_timing_words := 0;
    img_hdr := 0; img_size := 0;
    if (rec_size < 16) or (Int64(p) + Int64(rec_size) > Int64(size)) then
    begin
      WriteLn(StdErr, 'stx: track record ', t, ': bad record size');
      Exit;
    end;
    if cyl + 1 > tracks then tracks := cyl + 1;
    if side + 1 > heads then heads := side + 1;
    { Hatari STX_BuildTrack: a track with sectors and no descriptor
      block is a simple track (image flags ignored); everything else
      carries the fuzzy mask and the optional raw track image }
    simple := (sector_count > 0) and ((flags and STX_TRACK_SECTORS) = 0);
    if not simple then
    begin
      { validate the fuzzy mask and the optional raw image header
        (sync word + size word precede the image; sector data follows
        the image) }
      track_data := Int64(p) + 16 + Int64(sector_count) * 16 + Int64(fuzzy);
      if p + 16 + sector_count * 16 > p + Integer(rec_size) then
      begin
        WriteLn(StdErr, 'stx: track ', cyl, ' side ', side,
          ': descriptors outside record');
        Exit;
      end;
      if track_data > Int64(p) + Int64(rec_size) then
      begin
        WriteLn(StdErr, 'stx: track ', cyl, ' side ', side,
          ': fuzzy mask outside record');
        Exit;
      end;
      fuzzy_total := fuzzy_total + fuzzy;
      if (flags and STX_TRACK_IMAGE) <> 0 then
      begin
        if (flags and STX_TRACK_IMAGE_SYNC) <> 0 then img_hdr := 4 else img_hdr := 2;
        if track_data + img_hdr > Int64(p) + Int64(rec_size) then
        begin
          WriteLn(StdErr, 'stx: track ', cyl, ' side ', side,
            ': image header outside record');
          Exit;
        end;
        if (flags and STX_TRACK_IMAGE_SYNC) <> 0 then
          img_size := stx_u16(buf, Integer(track_data) + 2)
        else
          img_size := stx_u16(buf, Integer(track_data));
        if track_data + img_hdr + img_size > Int64(p) + Int64(rec_size) then
        begin
          WriteLn(StdErr, 'stx: track ', cyl, ' side ', side,
            ': track image outside record');
          Exit;
        end;
        raw_total := raw_total + LongWord(img_size);
        saw_raw := True;
      end;
      if (flags and STX_TRACK_SECTORS) <> 0 then
      begin
        saw_descr := True;
        for s := 0 to sector_count - 1 do
        begin
        sflags := buf[p + 16 + s * 16 + 14];
        scode := buf[p + 16 + s * 16 + 11];
        snum := buf[p + 16 + s * 16 + 10];
        if (sflags and STX_SECTOR_RNF) <> 0 then
        begin
          { RNF sectors carry no data and their ID fields may be
            garbage (Hatari skips size/offset checks) }
          any_meta := True;
          if (snum >= 1) and (snum <= 32) and (snum > spt) then spt := snum;
          Continue;
        end;
        { Hatari: SectorSize = 128 << (ID_Size and 3); high bits of the
          size code are masked off (warning only there, silent here) }
        ssize := LongWord(128) shl (scode and 3);
        off := stx_u32(buf, p + 16 + s * 16);
        if off + ssize > max_end then max_end := off + ssize;
        if (sflags and STX_SECTOR_TIMING) <> 0 then
          track_timing_words := track_timing_words + ssize div 16;
        if (sflags and STX_SECTOR_FUZZY) <> 0 then
          fuzzy_needed := fuzzy_needed + ssize;
        if (snum < 1) or (snum > 32) then
        begin
          WriteLn(StdErr, 'stx: track ', cyl, ' side ', side,
            ': bad sector number ', snum);
          Exit;
        end;
        if snum > spt then spt := snum;
        if (sflags and (STX_SECTOR_CRC or STX_SECTOR_DELETED or STX_SECTOR_FUZZY)) <> 0 then
          any_meta := True;
        end;
      end;
      if track_timing_words <> 0 then
      begin
        { Hatari: timings live after the sector data
          (pTrackData + MaxOffsetSectorEnd), or just after the track
          image when all sector data sits inside it }
        if track_data + max_end < track_data + img_hdr + img_size then
          hdr := img_hdr + img_size
        else
          hdr := Integer(max_end);
        if revision = 2 then
        begin
          if track_data + hdr + 4 + Int64(track_timing_words) * 2 >
             Int64(p) + Int64(rec_size) then
          begin
            WriteLn(StdErr, 'stx: track ', cyl, ' side ', side,
              ': timing data outside record');
            Exit;
          end;
          timing_words_total := timing_words_total + track_timing_words;
        end
        else
          saw_rev0_timing := True; { fixed default table (Hatari) }
      end;
    end
    else
    begin
      { simple track: sectorCount x 512 bytes follow the header }
      if (sector_count > 32) or
         (rec_size < LongWord(16) + LongWord(sector_count) * LongWord(ST_SECTOR)) then
      begin
        WriteLn(StdErr, 'stx: track ', cyl, ' side ', side,
          ': bad simple track layout');
        Exit;
      end;
      if sector_count > spt then spt := sector_count;
    end;
    p := p + Integer(rec_size);
  end;
  if (spt < 1) and saw_raw then spt := 1; { image-only tracks: dummy geometry }
  if (spt < 1) or (heads < 1) or (tracks < 1) then
  begin
    WriteLn(StdErr, 'stx: no decodable sectors');
    Exit;
  end;
  if fuzzy_needed > fuzzy_total then
  begin
    WriteLn(StdErr, 'stx: fuzzy mask too short (', fuzzy_total,
      ' bytes present, ', fuzzy_needed, ' needed)');
    Exit;
  end;

  { protection metadata + per-track raw image index (host state) }
  if any_meta or saw_descr then
  begin
    GetMem(f^.stx_meta[drive], PtrInt(LongWord(tracks) * LongWord(heads) * LongWord(spt)) * SizeOf(StxSectorMeta));
    f^.stx_meta_count[drive] := LongWord(tracks) * LongWord(heads) * LongWord(spt);
    if f^.stx_meta[drive] = nil then
    begin
      free_meta;
      Exit;
    end;
    FillChar(f^.stx_meta[drive][0],
      Integer(f^.stx_meta_count[drive]) * SizeOf(StxSectorMeta), 0);
    for i := 0 to Integer(f^.stx_meta_count[drive]) - 1 do
    begin
      f^.stx_meta[drive][i].fuzzy_off := STX_NO_FUZZY;
      f^.stx_meta[drive][i].timing_off := STX_NO_TIMING;
    end;
  end;
  if fuzzy_total <> 0 then
  begin
    GetMem(f^.stx_fuzzy[drive], PtrInt(fuzzy_total));
    f^.stx_fuzzy_size[drive] := fuzzy_total;
    if f^.stx_fuzzy[drive] = nil then
    begin
      free_meta;
      Exit;
    end;
  end;
  GetMem(f^.stx_raw[drive], PtrInt(LongWord(tracks) * LongWord(heads)) * SizeOf(StxTrackInfo));
  f^.stx_raw_count[drive] := LongWord(tracks) * LongWord(heads);
  if f^.stx_raw[drive] = nil then
  begin
    free_meta;
    Exit;
  end;
  FillChar(f^.stx_raw[drive][0],
    Integer(f^.stx_raw_count[drive]) * SizeOf(StxTrackInfo), 0);
  for i := 0 to Integer(f^.stx_raw_count[drive]) - 1 do
    f^.stx_raw[drive][i].raw_off := STX_RAW_NONE;
  if raw_total <> 0 then
  begin
    GetMem(f^.stx_track_blob[drive], PtrInt(raw_total));
    f^.stx_track_blob_size[drive] := raw_total;
    if f^.stx_track_blob[drive] = nil then
    begin
      free_meta;
      Exit;
    end;
  end;
  if (timing_words_total <> 0) or saw_rev0_timing then
  begin
    GetMem(f^.stx_timing[drive], PtrInt(timing_words_total +
      LongWord(32 * Ord(saw_rev0_timing))) * SizeOf(Word));
    f^.stx_timing_size[drive] := timing_words_total +
      LongWord(32 * Ord(saw_rev0_timing));
    if f^.stx_timing[drive] = nil then
    begin
      free_meta;
      Exit;
    end;
    if saw_rev0_timing then
    begin
      default_timing_off := timing_words_total;
      Move(stx_timing_default[0], f^.stx_timing[drive][default_timing_off],
        SizeOf(stx_timing_default));
    end;
  end;

  { sector-size layout (DEVLOG §27): when any descriptor exists every
    slot gets an explicit offset+size in the decoded temp image so
    variable-size sectors pack correctly; slots without a descriptor
    keep 512-byte zero fill. Without descriptors the fixed .ST formula
    applies (all simple tracks are 512-byte). }
  layout_total := LongWord(tracks) * LongWord(heads) * LongWord(spt) * ST_SECTOR;
  if f^.stx_meta[drive] <> nil then
  begin
    run := 0;
    for i := 0 to Integer(f^.stx_meta_count[drive]) - 1 do
      f^.stx_meta[drive][i].data_size := ST_SECTOR;
    p := 16;
    for t := 0 to track_count - 1 do
    begin
      rec_size := stx_u32(buf, p);
      sector_count := stx_u16(buf, p + 8);
      flags := stx_u16(buf, p + 10);
      cyl := buf[p + 14] and $7F;
      side := buf[p + 14] shr 7;
      if (flags and STX_TRACK_SECTORS) <> 0 then
        for s := 0 to sector_count - 1 do
        begin
          if ((buf[p + 16 + s * 16 + 14] and STX_SECTOR_RNF) <> 0) or
             (buf[p + 16 + s * 16 + 10] < 1) or
             (buf[p + 16 + s * 16 + 10] > spt) then Continue;
          idx := LongWord(cyl * heads + side) * LongWord(spt) +
            LongWord(buf[p + 16 + s * 16 + 10] - 1);
          if idx < f^.stx_meta_count[drive] then
            f^.stx_meta[drive][idx].data_size :=
              Word(LongWord(128) shl (buf[p + 16 + s * 16 + 11] and 3));
        end;
      p := p + Integer(rec_size);
    end;
    for i := 0 to Integer(f^.stx_meta_count[drive]) - 1 do
    begin
      f^.stx_meta[drive][i].data_off := run;
      run := run + LongWord(f^.stx_meta[drive][i].data_size);
    end;
    layout_total := run;
  end;

  { pass 2: decode into a temp file in absolute .ST layout }
  tmp := stx_tmpname(drive);
  Assign(fout, tmp);
  {$I-} Rewrite(fout, 1); {$I+}
  if IOResult <> 0 then begin free_meta; Exit; end;
  FillChar(zero[0], ST_SECTOR, 0);
  total := Integer(layout_total);
  i := 0;
  while i < total do
  begin
    if total - i < ST_SECTOR then n := total - i else n := ST_SECTOR;
    BlockWrite(fout, zero[0], n);
    i := i + n;
  end;

  fuzzy_base := 0;
  raw_base := 0;
  timing_base := 0;
  p := 16;
  for t := 0 to track_count - 1 do
  begin
    rec_size := stx_u32(buf, p);
    fuzzy := stx_u32(buf, p + 4);
    sector_count := stx_u16(buf, p + 8);
    flags := stx_u16(buf, p + 10);
    mfm_size := stx_u16(buf, p + 12);
    cyl := buf[p + 14] and $7F;
    side := buf[p + 14] shr 7;
    simple := (sector_count > 0) and ((flags and STX_TRACK_SECTORS) = 0);
    max_end := 0; track_timing_words := 0;
    img_hdr := 0; img_size := 0;
    fuzzy_cur := 0;
    track_data := Int64(p) + 16 + Int64(sector_count) * 16 + Int64(fuzzy);
    data_area := Integer(track_data);
    ti := nil;
    if LongWord(cyl * heads + side) < f^.stx_raw_count[drive] then
      ti := @f^.stx_raw[drive][cyl * heads + side];
    if ti <> nil then
    begin
      ti^.mfm_size := Word(mfm_size);
      if simple then ti^.is_simple := 1 else ti^.is_simple := 0;
      ti^.has_descr := 0;
      if (not simple) and (sector_count > 0) and
         ((flags and STX_TRACK_SECTORS) <> 0) then
        ti^.has_descr := 1;
    end;
    if not simple then
    begin
      if (flags and STX_TRACK_IMAGE) <> 0 then
      begin
        if (flags and STX_TRACK_IMAGE_SYNC) <> 0 then img_hdr := 4 else img_hdr := 2;
        if (flags and STX_TRACK_IMAGE_SYNC) <> 0 then
          img_size := stx_u16(buf, Integer(track_data) + 2)
        else
          img_size := stx_u16(buf, Integer(track_data));
        if ti <> nil then
        begin
          ti^.raw_off := raw_base;
          ti^.raw_size := Word(img_size);
          if (flags and STX_TRACK_IMAGE_SYNC) <> 0 then
            ti^.sync_pos := stx_u16(buf, Integer(track_data))
          else
            ti^.sync_pos := 0;
        end;
        if (f^.stx_track_blob[drive] <> nil) and (img_size <> 0) then
          Move(buf[Integer(track_data) + img_hdr],
            f^.stx_track_blob[drive][raw_base], img_size);
        raw_base := raw_base + LongWord(img_size);
        { NB: descriptor DataOffsets are relative to track_data (Pasti
          doc), so sector data may sit inside or after the image }
      end;
      if (f^.stx_fuzzy[drive] <> nil) and (fuzzy <> 0) then
        Move(buf[p + 16 + sector_count * 16], f^.stx_fuzzy[drive][fuzzy_base], fuzzy);
      if (flags and STX_TRACK_SECTORS) <> 0 then
      for s := 0 to sector_count - 1 do
      begin
        sflags := buf[p + 16 + s * 16 + 14];
        snum := buf[p + 16 + s * 16 + 10];
        ssize := LongWord(128) shl (buf[p + 16 + s * 16 + 11] and 3);
        meta := nil;
        if (f^.stx_meta[drive] <> nil) and (snum >= 1) and (snum <= spt) then
        begin
          idx := LongWord(cyl * heads + side) * LongWord(spt) + LongWord(snum - 1);
          if idx < f^.stx_meta_count[drive] then
            meta := @f^.stx_meta[drive][idx];
        end;
        if meta <> nil then
        begin
          { ID field as mastered (returned by READ ADDRESS) }
          meta^.id_track := buf[p + 16 + s * 16 + 8];
          meta^.id_head := buf[p + 16 + s * 16 + 9];
          meta^.id_sector := buf[p + 16 + s * 16 + 10];
          meta^.id_size := buf[p + 16 + s * 16 + 11];
          meta^.id_crc := (Word(buf[p + 16 + s * 16 + 12]) shl 8) or
            Word(buf[p + 16 + s * 16 + 13]);
          meta^.bit_pos := stx_u16(buf, p + 16 + s * 16 + 4);
          meta^.id_valid := 1;
          meta^.read_time := stx_u16(buf, p + 16 + s * 16 + 6);
        end;
        if (sflags and STX_SECTOR_RNF) <> 0 then
        begin
          { record not found: no data in the image }
          if meta <> nil then
            meta^.flags := Byte(meta^.flags or STX_SECTOR_RNF);
          Continue;
        end;
        if meta <> nil then
        begin
          meta^.flags := Byte(meta^.flags or (sflags and (STX_SECTOR_CRC or STX_SECTOR_DELETED)));
          if (sflags and STX_SECTOR_FUZZY) <> 0 then
          begin
            { mask consumed SectorSize bytes per fuzzy sector, in
              descriptor order (Hatari) }
            meta^.flags := Byte(meta^.flags or STX_SECTOR_FUZZY);
            meta^.fuzzy_off := fuzzy_base + fuzzy_cur;
            fuzzy_cur := fuzzy_cur + ssize;
          end;
        end;
        off := stx_u32(buf, p + 16 + s * 16);
        if off + ssize > max_end then max_end := off + ssize;
        if (sflags and STX_SECTOR_TIMING) <> 0 then
          track_timing_words := track_timing_words + ssize div 16;
        copy := ssize;
        if meta <> nil then copy := LongWord(meta^.data_size);
        if Int64(data_area) + Int64(off) + Int64(copy) >
           Int64(p) + Int64(rec_size) then
        begin
          WriteLn(StdErr, 'stx: track ', cyl, ' side ', side, ' sector ', snum,
            ': data outside record');
          fail;
          free_meta;
          Exit;
        end;
        src := data_area + Integer(off);
        dest := ((cyl * heads + side) * spt + (snum - 1)) * ST_SECTOR;
        if meta <> nil then dest := Integer(meta^.data_off);
        Seek(fout, dest);
        BlockWrite(fout, buf[src], copy);
      end;
    end
    else
    begin
      for s := 0 to sector_count - 1 do
      begin
        src := p + 16 + s * ST_SECTOR;
        dest := ((cyl * heads + side) * spt + s) * ST_SECTOR;
        if f^.stx_meta[drive] <> nil then
        begin
          idx := LongWord(cyl * heads + side) * LongWord(spt) + LongWord(s);
          if idx < f^.stx_meta_count[drive] then
            dest := Integer(f^.stx_meta[drive][idx].data_off);
        end;
        Seek(fout, dest);
        BlockWrite(fout, buf[src], ST_SECTOR);
      end;
    end;
    if (not simple) and (track_timing_words <> 0) then
    begin
      { timing table location (Hatari): after the sector data, or just
        after the track image when all sector data sits inside it }
      if track_data + max_end < track_data + img_hdr + img_size then
        hdr := img_hdr + img_size
      else
        hdr := Integer(max_end);
      if revision = 2 then
      begin
        tbase := timing_base;
        for i := 0 to Integer(track_timing_words) - 1 do
          f^.stx_timing[drive][timing_base + LongWord(i)] :=
            (Word(buf[Integer(track_data) + hdr + 4 + i * 2]) shl 8) or
            Word(buf[Integer(track_data) + hdr + 4 + i * 2 + 1]);
        timing_base := timing_base + track_timing_words;
      end
      else
        tbase := default_timing_off; { shared rev-0 table }
      for s := 0 to sector_count - 1 do
      begin
        sflags := buf[p + 16 + s * 16 + 14];
        snum := buf[p + 16 + s * 16 + 10];
        if ((sflags and STX_SECTOR_RNF) <> 0) or
           ((sflags and STX_SECTOR_TIMING) = 0) then Continue;
        meta := nil;
        if (f^.stx_meta[drive] <> nil) and (snum >= 1) and (snum <= spt) then
        begin
          idx := LongWord(cyl * heads + side) * LongWord(spt) + LongWord(snum - 1);
          if idx < f^.stx_meta_count[drive] then
            meta := @f^.stx_meta[drive][idx];
        end;
        if meta <> nil then
        begin
          meta^.timing_off := tbase;
          tbase := tbase + (LongWord(128) shl
            (buf[p + 16 + s * 16 + 11] and 3)) div 16;
        end;
      end;
    end;
    if not simple then fuzzy_base := fuzzy_base + fuzzy;
    p := p + Integer(rec_size);
  end;

  Close(fout);
  { reopen the temp file read-only as the drive image }
  Assign(f^.img[drive], tmp);
  FileMode := 0;
  {$I-} Reset(f^.img[drive], 1); {$I+}
  if IOResult <> 0 then begin DeleteFile(tmp); free_meta; Exit; end;
  f^.img_name[drive] := path;
  f^.img_tmpname[drive] := tmp;
  f^.geom_spt[drive] := spt;
  f^.geom_heads[drive] := heads;
  f^.geom_tracks[drive] := tracks;
  f^.present[drive] := 1;
  f^.img_readonly[drive] := 1;
  Result := 0;
end;

function fdc_open_image(m: PMachine; drive: Integer; const path: string): Integer;
var
  f: PFdc;
  magic: array[0..3] of Byte;
  n: Integer;
begin
  f := @m^.fdc;
  if (drive < 0) or (drive > 1) then Exit(-1);
  fdc_unload_image(m, drive);
  if not open_rw(f^.img[drive], path) then Exit(-1);
  { format auto-detect by magic (same convention as other emulators) }
  n := 0;
  BlockRead(f^.img[drive], magic[0], 4, n);
  if (n >= 2) and (magic[0] = $0E) and (magic[1] = $0F) then
  begin
    Close(f^.img[drive]);
    Exit(msa_open(m, drive, path));
  end;
  if (n = 4) and (magic[0] = $52) and (magic[1] = $53) and
     (magic[2] = $59) and (magic[3] = 0) then
  begin
    Close(f^.img[drive]);
    Exit(stx_open(m, drive, path));
  end;
  Seek(f^.img[drive], 0);
  f^.img_name[drive] := path;
  detect_geom(f, drive); { sets present := 1 }
  Result := 0;
end;

function fdc_open_hd(m: PMachine; const path: string): Integer;
var
  f: PFdc;
begin
  f := @m^.fdc;
  if f^.hd_name <> '' then
  begin
    Close(f^.hd_img);
    f^.hd_name := '';
  end;
  if not open_rw(f^.hd_img, path) then Exit(-1);
  f^.hd_name := path;
  Result := 0;
end;

function fdc_eject_image(m: PMachine; drive: Integer): Integer;
var
  f: PFdc;
begin
  f := @m^.fdc;
  if (drive < 0) or (drive > 1) then Exit(-1);
  fdc_unload_image(m, drive);
  if f^.cur_drive = drive then
  begin
    { abort any in-progress transfer so the CPU cannot hang on DRQ }
    f^.dma_active := 0;
    f^.drq := 0;
    f^.status := f^.status and $FE;
    f^.pending_cmd := 0;
  end;
  Result := 0;
end;

procedure fdc_irq(m: PMachine; on_: Integer);
begin
  m^.fdc.irq := on_;
  mfp_set_gpip(m, 5, on_);
end;

procedure fdc_complete_cmd(m: PMachine); forward;

{ PSG port A (register 14) low bits, active low (see TOS floppy.c
  convert_drive_and_side): bit0 = side (0 = side 1), bit1 = drive 0
  select, bit2 = drive 1 select. }
procedure fdc_set_porta(m: PMachine; porta: Byte);
var
  f: PFdc;
begin
  f := @m^.fdc;
  if (porta and $02) = 0 then begin f^.cur_drive := 0; f^.selected := 1; end
  else if (porta and $04) = 0 then begin f^.cur_drive := 1; f^.selected := 1; end
  else f^.selected := 0; { no drive selected }
  if (porta and $01) <> 0 then f^.cur_side := 0 else f^.cur_side := 1;
end;

{ A stock ST always has the internal drive A: connected; drive B: exists
  only when media is attached.  A command issued to a drive that is not
  connected never completes (the TOS floppy driver times it out). }
function fdc_drive_connected(f: PFdc): Boolean;
begin
  if f^.selected = 0 then Exit(False);
  if f^.cur_drive = 0 then Exit(True);
  if f^.cur_drive = 1 then Exit(f^.present[1] <> 0);
  Result := False;
end;

{ ---- precise timing helpers (mirror src/fdc.c) ---- }
function fdc_cpu_hz(m: PMachine): Double;
begin
  if m^.machine_pal <> 0 then Result := CPU_HZ_PAL
  else Result := CPU_HZ_NTSC;
end;

{ one byte on the wire at 250 kbit/s (32 us), rounded to whole cycles }
function fdc_byte_cycles(m: PMachine): QWord;
begin
  Result := QWord(Trunc(FDC_BYTE_US * 1.0e-6 * fdc_cpu_hz(m) + 0.5));
end;

function fdc_ms_cycles(m: PMachine; ms: Double): QWord;
begin
  Result := QWord(Trunc(ms * 1.0e-3 * fdc_cpu_hz(m) + 0.5));
end;

{ one disk revolution at 300 RPM (index pulse period) }
function fdc_rev_cycles(m: PMachine): QWord;
begin
  Result := fdc_ms_cycles(m, FDC_REV_MS);
end;

{ WD1772 type-I stepping rate from command bits 0-1 (TOS seekrate
  encoding: 0=6ms, 1=12ms, 2=2ms, 3=3ms per track) }
function fdc_step_cycles(m: PMachine; cmd: Byte): QWord;
const
  rate_ms: array[0..3] of Double = (6.0, 12.0, 2.0, 3.0);
begin
  Result := fdc_ms_cycles(m, rate_ms[cmd and 3]);
end;

{ rotational latency until the requested sector rotates under the head:
  sectors lie sequentially from the index pulse; the phase free-runs
  from reset.  Plus the ID-field/data-mark lead before the first DRQ,
  and the E-flag (bit 4) pre-execution delay on type II/III commands. }
function fdc_rot_latency(m: PMachine): QWord;
var
  f: PFdc;
  rev, bc, pos, spt, target, lat: QWord;
  sector: Integer;
begin
  f := @m^.fdc;
  rev := fdc_rev_cycles(m);
  bc := fdc_byte_cycles(m);
  pos := m^.cycles mod rev;
  if f^.geom_spt[f^.cur_drive] <> 0 then
    spt := QWord(f^.geom_spt[f^.cur_drive])
  else
    spt := ST_SPT;
  sector := f^.sector;
  if sector < 1 then sector := 1;
  if QWord(sector) > spt then sector := Integer(spt);
  target := QWord(sector - 1) * (rev div spt);
  lat := (target + rev - pos) mod rev;
  Inc(lat, FDC_ID_LEAD_BYTES * bc);
  if (f^.cmd and $10) <> 0 then Inc(lat, fdc_ms_cycles(m, FDC_SETTLE_MS));
  Result := lat;
end;

{ WD1772 type-I status: bit2 = TRACK0 (head over track 0), bit4 = seek
  error.  Maintain TRACK0 from the head position after each type-I command. }
procedure fdc_type1_done(m: PMachine);
var
  f: PFdc;
begin
  f := @m^.fdc;
  if f^.track = 0 then f^.status := f^.status or $04
  else f^.status := f^.status and (not $04);
  f^.status := f^.status and (not $10); { clear seek error }
  fdc_complete_cmd(m);
end;

procedure fdc_complete_cmd(m: PMachine);
var
  f: PFdc;
begin
  f := @m^.fdc;
  f^.status := f^.status and (not $01);
  fdc_irq(m, 1);
end;

function sector_offset(f: PFdc; drive: Integer): Int64;
var
  meta: PStxSectorMeta;
begin
  meta := stx_meta_find(f, drive, f^.track, f^.cur_side, f^.sector);
  if (meta <> nil) and (meta^.data_size <> 0) then
  begin
    Result := Int64(meta^.data_off);
    Exit;
  end;
  Result := (Int64(f^.track) * f^.geom_heads[drive] + f^.cur_side) *
            f^.geom_spt[drive] + (f^.sector - 1);
  Result := Result * ST_SECTOR;
end;

{ size in bytes of the current sector: the STX descriptor's
  128 << (ID_Size and 3) when the drive has an STX layout, else 512 }
function fdc_sector_size(f: PFdc; drive: Integer): LongWord;
var
  meta: PStxSectorMeta;
begin
  meta := stx_meta_find(f, drive, f^.track, f^.cur_side, f^.sector);
  if (meta <> nil) and (meta^.data_size <> 0) then
    Result := LongWord(meta^.data_size)
  else
    Result := ST_SECTOR;
end;

{ ---- raw track images + READ TRACK / READ ADDRESS (DEVLOG §24) ---- }

{ CRC-16/CCITT-FALSE (poly 0x1021, preset 0xFFFF, MSB-first): the MFM
  CRC the WD1772 generates over address marks + data (Hatari crc16) }
function fdc_crc16_update(crc: Word; b: Byte): Word;
var
  i: Integer;
begin
  crc := crc xor (Word(b) shl 8);
  for i := 0 to 7 do
    if (crc and $8000) <> 0 then
      crc := Word((crc shl 1) xor $1021)
    else
      crc := Word(crc shl 1);
  Result := crc;
end;

function stx_raw_find(f: PFdc; drive, cyl, side: Integer): PStxTrackInfo;
var
  idx: LongWord;
begin
  Result := nil;
  if (f^.stx_raw[drive] = nil) or (cyl < 0) or (side < 0) then Exit;
  idx := LongWord(cyl * f^.geom_heads[drive] + side);
  if idx >= f^.stx_raw_count[drive] then Exit;
  Result := @f^.stx_raw[drive][idx];
end;

type
  TIdBytes = array[0..5] of Byte;

{ ID field (6 bytes) for a sector: mastered values from the STX
  descriptor when present, else physical values with a computed CRC }
procedure fdc_id_field(m: PMachine; sector: Integer; out id: TIdBytes);
var
  f: PFdc;
  meta: PStxSectorMeta;
  crc: Word;
  i: Integer;
begin
  f := @m^.fdc;
  meta := stx_meta_find(f, f^.cur_drive, f^.track, f^.cur_side, sector);
  if (meta <> nil) and (meta^.id_valid <> 0) then
  begin
    id[0] := meta^.id_track; id[1] := meta^.id_head;
    id[2] := meta^.id_sector; id[3] := meta^.id_size;
    id[4] := Byte(meta^.id_crc shr 8); id[5] := Byte(meta^.id_crc and $FF);
  end
  else
  begin
    crc := $FFFF;
    id[0] := f^.track; id[1] := Byte(f^.cur_side);
    id[2] := Byte(sector); id[3] := 2; { 512-byte sectors }
    for i := 0 to 2 do crc := fdc_crc16_update(crc, $A1);
    crc := fdc_crc16_update(crc, $FE);
    for i := 0 to 3 do crc := fdc_crc16_update(crc, id[i]);
    id[4] := Byte(crc shr 8); id[5] := Byte(crc and $FF);
  end;
end;

{ bytes in one track revolution: raw image size when present, else the
  track header's MFMSize (bits for simple tracks), else standard }
function fdc_track_size(m: PMachine): LongWord;
var
  f: PFdc;
  ti: PStxTrackInfo;
  sz: LongWord;
  d: Integer;
begin
  f := @m^.fdc;
  d := f^.cur_drive;
  if (f^.wt_valid[d] <> 0) and (f^.wt_track[d] = f^.track) and
     (f^.wt_side[d] = f^.cur_side) and (f^.wt_size[d] <> 0) then
  begin
    Result := f^.wt_size[d]; { written track takes precedence }
    Exit;
  end;
  ti := stx_raw_find(f, d, f^.track, f^.cur_side);
  if (ti <> nil) and (ti^.raw_off <> STX_RAW_NONE) and (ti^.raw_size <> 0) then
  begin
    Result := LongWord(ti^.raw_size);
    Exit;
  end;
  if (ti <> nil) and (ti^.mfm_size <> 0) then
  begin
    if ti^.is_simple <> 0 then sz := LongWord(ti^.mfm_size) div 8
    else sz := LongWord(ti^.mfm_size);
    if sz <> 0 then
    begin
      Result := sz;
      Exit;
    end;
  end;
  Result := FDC_TRACK_BYTES_STANDARD;
end;

{ one byte of the current track at position pos: the raw image when the
  STX record carries one, else a synthesized standard-layout track
  (Hatari FDC_ReadTrack_STX): GAP1, then per sector GAP2 + sync + ID
  field + GAP3a + GAP3b + data mark + data + CRC + GAP4, GAP5 padding }
function fdc_track_byte(m: PMachine; pos: LongWord): Byte;
var
  f: PFdc;
  ti: PStxTrackInfo;
  total: LongWord;
  spt: Integer;
  p: LongWord;
  s, i: Integer;
  id: TIdBytes;
  off: Int64;
  b: Byte;
  n: Integer;
  crc: Word;
  d: Integer;
  data_off: Int64;
  ssize: LongWord;
  m2: PStxSectorMeta;
begin
  f := @m^.fdc;
  ti := stx_raw_find(f, f^.cur_drive, f^.track, f^.cur_side);
  total := fdc_track_size(m);
  if f^.geom_spt[f^.cur_drive] <> 0 then spt := f^.geom_spt[f^.cur_drive]
  else spt := ST_SPT;
  d := f^.cur_drive;
  if (f^.wt_valid[d] <> 0) and (f^.wt_track[d] = f^.track) and
     (f^.wt_side[d] = f^.cur_side) and (pos < f^.wt_size[d]) then
  begin
    Result := f^.wt_buf[d][pos]; { written track takes precedence }
    Exit;
  end;
  if (ti <> nil) and (ti^.raw_off <> STX_RAW_NONE) and (pos < LongWord(ti^.raw_size)) then
  begin
    Result := f^.stx_track_blob[f^.cur_drive][ti^.raw_off + pos];
    Exit;
  end;
  if (pos >= total) or (pos < FDC_GAP1) then
  begin
    Result := $4E;
    Exit;
  end;
  p := FDC_GAP1;
  for s := 1 to spt do
  begin
    off := (Int64(f^.track) * f^.geom_heads[f^.cur_drive] + f^.cur_side) * spt + (s - 1);
    data_off := off * ST_SECTOR;
    ssize := ST_SECTOR;
    m2 := stx_meta_find(f, f^.cur_drive, f^.track, f^.cur_side, s);
    if (ti <> nil) and (ti^.has_descr <> 0) then
    begin
      { synthesize only sectors that actually have a descriptor
        (Hatari iterates the track's real sectors) }
      if (m2 = nil) or (m2^.id_valid = 0) then Continue;
    end;
    if (m2 <> nil) and (m2^.data_size <> 0) then
    begin
      ssize := LongWord(m2^.data_size);
      data_off := Int64(m2^.data_off);
    end;
    if p + 102 + ssize >= total then Break; { sector would not fit: pad (Hatari) }
    if pos < p + FDC_GAP2 then begin Result := $00; Exit; end;
    Inc(p, FDC_GAP2);
    if pos < p + 4 then
    begin
      if pos - p < 3 then Result := $A1 else Result := $FE;
      Exit;
    end;
    Inc(p, 4);
    fdc_id_field(m, s, id);
    if pos < p + 6 then begin Result := id[pos - p]; Exit; end;
    Inc(p, 6);
    if pos < p + FDC_GAP3A then begin Result := $4E; Exit; end;
    Inc(p, FDC_GAP3A);
    if pos < p + FDC_GAP3B then begin Result := $00; Exit; end;
    Inc(p, FDC_GAP3B);
    if pos < p + 4 then
    begin
      if pos - p < 3 then Result := $A1 else Result := $FB;
      Exit;
    end;
    Inc(p, 4);
    if pos < p + ssize then
    begin
      b := 0;
      if f^.present[f^.cur_drive] <> 0 then
      begin
        Seek(f^.img[f^.cur_drive], data_off + Int64(pos - p));
        BlockRead(f^.img[f^.cur_drive], b, 1, n);
      end;
      Result := b;
      Exit;
    end;
    Inc(p, ssize);
    if pos < p + 2 then
    begin
      crc := $FFFF;
      for i := 0 to 2 do crc := fdc_crc16_update(crc, $A1);
      crc := fdc_crc16_update(crc, $FB);
      for i := 0 to Integer(ssize) - 1 do
      begin
        b := 0;
        if f^.present[f^.cur_drive] <> 0 then
        begin
          Seek(f^.img[f^.cur_drive], data_off + i);
          BlockRead(f^.img[f^.cur_drive], b, 1, n);
        end;
        crc := fdc_crc16_update(crc, b);
      end;
      if pos - p = 0 then Result := Byte(crc shr 8)
      else Result := Byte(crc and $FF);
      Exit;
    end;
    Inc(p, 2);
    if pos < p + FDC_GAP4 then begin Result := $4E; Exit; end;
    Inc(p, FDC_GAP4);
  end;
  Result := $4E; { GAP5 padding }
end;

{ one byte of the READ ADDRESS stream (the 6 ID-field bytes) }
function fdc_id_byte(m: PMachine; i: LongWord): Byte;
var
  f: PFdc;
  id: TIdBytes;
  next, spt: Integer;
  rev, slot: QWord;
begin
  f := @m^.fdc;
  next := f^.dma_next_sector;
  if next < 1 then
  begin
    { resumed from a save state: approximate the next ID field from
      the current rotational position (documented deviation) }
    rev := fdc_rev_cycles(m);
    if f^.geom_spt[f^.cur_drive] <> 0 then spt := f^.geom_spt[f^.cur_drive]
    else spt := ST_SPT;
    slot := rev div QWord(spt);
    next := Integer((m^.cycles mod rev) div slot) + 1;
    if next > spt then next := 1;
  end;
  fdc_id_field(m, next, id);
  if i < 6 then Result := id[i] else Result := 0;
end;

{ round a / 2^shift to nearest, ties to even (C rint semantics, kept in
  integer arithmetic so C and Pascal agree bit-for-bit) }
function rint_shr(a: LongWord; shift: Integer): LongWord;
var
  q, r, half: LongWord;
begin
  q := a shr shift;
  r := a and ((LongWord(1) shl shift) - 1);
  half := LongWord(1) shl (shift - 1);
  if r > half then Inc(q)
  else if r = half then q := q + (q and 1);
  Result := q;
end;

{ CPU cycles for the gap before byte idx of the current sector read:
  per-16-byte-block timing table when the descriptor carries one
  (Hatari: block cycles = word * 32 + 28, distributed over the block
  with rint rounding), else the whole-sector ReadTime (us), else the
  standard 32 us/byte }
function fdc_sector_byte_delay(m: PMachine; idx: LongWord): QWord;
var
  f: PFdc;
  meta: PStxSectorMeta;
  delay_fdc, w, b, total, ssize: LongWord;
  cpu: QWord;
  shift: Integer;
begin
  f := @m^.fdc;
  ssize := fdc_sector_size(f, f^.cur_drive);
  if idx >= ssize then
  begin
    Result := fdc_byte_cycles(m);
    Exit;
  end;
  meta := stx_meta_find(f, f^.cur_drive, f^.track, f^.cur_side, f^.sector);
  if (meta <> nil) and (meta^.timing_off <> STX_NO_TIMING) and
     (meta^.timing_off + (idx shr 4) < f^.stx_timing_size[f^.cur_drive]) then
  begin
    w := idx and 15;
    b := LongWord(f^.stx_timing[f^.cur_drive][meta^.timing_off + (idx shr 4)])
         * 32 + 28;
    delay_fdc := rint_shr(b * (w + 1), 4) - rint_shr(b * w, 4);
  end
  else if (meta <> nil) and (meta^.read_time <> 0) then
  begin
    total := LongWord(meta^.read_time) * 8; { us -> FDC cycles at 8 MHz }
    shift := 0;
    while (LongWord(1) shl shift) < ssize do Inc(shift);
    delay_fdc := rint_shr(total * (idx + 1), shift) -
      rint_shr(total * idx, shift);
  end
  else
  begin
    Result := fdc_byte_cycles(m);
    Exit;
  end;
  { FDC cycles at 8 MHz -> CPU cycles (1 FDC cycle = 0.125 us) }
  cpu := Trunc(delay_fdc * 0.125e-6 * fdc_cpu_hz(m) + 0.5);
  if cpu = 0 then cpu := 1;
  Result := cpu;
end;

procedure fdc_do_write_track(m: PMachine);
var
  f: PFdc;
  rev, pos, lat: QWord;
  size: LongWord;
  d: Integer;
begin
  f := @m^.fdc;
  d := f^.cur_drive;
  if f^.present[d] = 0 then
  begin
    f^.status := f^.status or $04;
    fdc_complete_cmd(m);
    Exit;
  end;
  if f^.stx_raw[d] = nil then
  begin
    { ST/MSA: write track not supported (Hatari FDC_WriteTrack_ST
      returns lost-data) }
    f^.status := f^.status or $04;
    fdc_complete_cmd(m);
    Exit;
  end;
  size := fdc_track_size(m);
  if f^.wt_buf[d] <> nil then
  begin
    FreeMem(f^.wt_buf[d]);
    f^.wt_buf[d] := nil;
  end;
  if size > 0 then GetMem(f^.wt_buf[d], size)
  else GetMem(f^.wt_buf[d], 1);
  f^.wt_size[d] := size;
  f^.wt_track[d] := f^.track;
  f^.wt_side[d] := f^.cur_side;
  f^.wt_valid[d] := 0; { valid only once the transfer completes }
  { type III: wait for the index pulse, then stream the whole track }
  rev := fdc_rev_cycles(m);
  pos := m^.cycles mod rev;
  lat := (rev - pos) mod rev;
  f^.sector_bytes_left := Integer(size);
  f^.dma_active := 1;
  f^.drq := 1;
  f^.dma_dir := 1; { memory -> FDC }
  f^.byte_cycle := m^.cycles + lat;
end;

procedure fdc_do_read_track(m: PMachine);
var
  f: PFdc;
  rev, pos, lat: QWord;
begin
  f := @m^.fdc;
  if f^.present[f^.cur_drive] = 0 then
  begin
    f^.status := f^.status or $04;
    fdc_complete_cmd(m);
    Exit;
  end;
  { type III: wait for the index pulse, then stream the whole track }
  rev := fdc_rev_cycles(m);
  pos := m^.cycles mod rev;
  lat := (rev - pos) mod rev;
  f^.sector_bytes_left := Integer(fdc_track_size(m));
  f^.dma_active := 1;
  f^.drq := 1;
  f^.dma_dir := 0;
  f^.byte_cycle := m^.cycles + lat;
end;

procedure fdc_do_read_address(m: PMachine);
var
  f: PFdc;
  rev, slot, pos, lat: QWord;
  spt, next: Integer;
  meta: PStxSectorMeta;
  ti: PStxTrackInfo;
  guard: Integer;
begin
  f := @m^.fdc;
  if f^.present[f^.cur_drive] = 0 then
  begin
    f^.status := f^.status or $04;
    fdc_complete_cmd(m);
    Exit;
  end;
  { the next ID field to rotate under the head (uniform sector model,
    like fdc_rot_latency) }
  if f^.geom_spt[f^.cur_drive] <> 0 then spt := f^.geom_spt[f^.cur_drive]
  else spt := ST_SPT;
  rev := fdc_rev_cycles(m);
  slot := rev div QWord(spt);
  pos := m^.cycles mod rev;
  next := Integer(pos div slot) + 1;
  if next > spt then next := 1;
  { descriptor tracks: the next ID field is the next sector that actually
    has a descriptor (absent sectors are skipped) }
  ti := stx_raw_find(f, f^.cur_drive, f^.track, f^.cur_side);
  if (ti <> nil) and (ti^.has_descr <> 0) then
  begin
    guard := 0;
    while guard < spt do
    begin
      Inc(guard);
      meta := stx_meta_find(f, f^.cur_drive, f^.track, f^.cur_side, next);
      if (meta <> nil) and (meta^.id_valid <> 0) then Break;
      Inc(next);
      if next > spt then next := 1;
    end;
  end;
  f^.dma_next_sector := next;
  lat := (QWord(next - 1) * slot + rev - pos) mod rev;
  { Hatari: an ID field with both RNF and CRC set reports a CRC error }
  meta := stx_meta_find(f, f^.cur_drive, f^.track, f^.cur_side, next);
  if (meta <> nil) and ((meta^.flags and STX_SECTOR_RNF) <> 0) and
     ((meta^.flags and STX_SECTOR_CRC) <> 0) then
    f^.status := Byte(f^.status or STX_SECTOR_CRC);
  f^.sector_bytes_left := 6;
  f^.dma_active := 1;
  f^.drq := 1;
  f^.dma_dir := 0;
  f^.byte_cycle := m^.cycles + lat;
end;

procedure fdc_do_read_sector(m: PMachine);
var
  f: PFdc;
  meta: PStxSectorMeta;
  ti: PStxTrackInfo;
begin
  f := @m^.fdc;
  if f^.present[f^.cur_drive] = 0 then
  begin
    f^.status := f^.status or $04;
    fdc_complete_cmd(m);
    Exit;
  end;
  meta := stx_meta_find(f, f^.cur_drive, f^.track, f^.cur_side, f^.sector);
  if (meta <> nil) and ((meta^.flags and STX_SECTOR_RNF) <> 0) then
  begin
    { record not found: no data transfer, status bit 4 + IRQ }
    f^.status := Byte(f^.status or STX_SECTOR_RNF);
    fdc_complete_cmd(m);
    Exit;
  end;
  ti := stx_raw_find(f, f^.cur_drive, f^.track, f^.cur_side);
  if (ti <> nil) and (ti^.has_descr <> 0) and
     ((meta = nil) or (meta^.id_valid = 0)) then
  begin
    { descriptor tracks: a sector with no descriptor is absent from the
      image -> RNF (Hatari STX_FindSector fails). Simple tracks and
      non-STX images keep the zero-fill behavior. }
    f^.status := Byte(f^.status or STX_SECTOR_RNF);
    fdc_complete_cmd(m);
    Exit;
  end;
  if meta <> nil then
    f^.status := Byte(f^.status or (meta^.flags and (STX_SECTOR_CRC or STX_SECTOR_DELETED)));
  Seek(f^.img[f^.cur_drive], sector_offset(f, f^.cur_drive) div 1);
  f^.sector_bytes_left := Integer(fdc_sector_size(f, f^.cur_drive));
  f^.dma_active := 1;
  f^.drq := 1;
  { first byte after the rotational latency (media present) }
  f^.byte_cycle := m^.cycles + fdc_rot_latency(m);
  f^.dma_dir := 0;
end;

procedure fdc_do_write_sector(m: PMachine);
var
  f: PFdc;
begin
  f := @m^.fdc;
  if f^.img_readonly[f^.cur_drive] <> 0 then
  begin
    { MSA image: write-protect error (WD1772 status bit 6) }
    f^.status := f^.status or $40;
    fdc_complete_cmd(m);
    Exit;
  end;
  f^.sector_bytes_left := Integer(fdc_sector_size(f, f^.cur_drive));
  f^.dma_active := 1;
  f^.drq := 1;
  if f^.present[f^.cur_drive] <> 0 then
    f^.byte_cycle := m^.cycles + fdc_rot_latency(m)
  else
    f^.byte_cycle := m^.cycles + fdc_byte_cycles(m);
  f^.dma_dir := 1;
end;

{ type-I completion deferred by the step rate (+ verify settle): the
  track register updates immediately (as before), the busy clear and
  IRQ wait for the head to arrive.  Modeled only with media present;
  empty drives keep the legacy instant completion. }
procedure fdc_schedule_type1(m: PMachine; tracks: QWord);
var
  f: PFdc;
  delay: QWord;
begin
  f := @m^.fdc;
  delay := tracks * fdc_step_cycles(m, f^.cmd);
  if (f^.cmd and $04) <> 0 then
    Inc(delay, fdc_ms_cycles(m, FDC_SETTLE_MS)); { v flag }
  f^.cmd_done_cycle := m^.cycles + delay;
  f^.pending_cmd := 2; { type-I completion pending }
end;

procedure fdc_command(m: PMachine; cmd: Byte);
var
  f: PFdc;
  tracks: QWord;
begin
  f := @m^.fdc;
  f^.cmd := cmd;
  { a new command clears the status error bits (the WD1772 keeps only
    the motor-on bit); busy sets }
  f^.status := Byte((f^.status and $80) or $01);
  if (cmd and $08) <> 0 then f^.motor := 1;
  case cmd and $F0 of
    $00: begin { restore }
      if fdc_drive_connected(f) then { no drive: never completes }
      begin
        if f^.present[f^.cur_drive] <> 0 then
        begin
          tracks := QWord(f^.track);
          f^.track := 0; f^.data := 0;
          fdc_schedule_type1(m, tracks);
        end
        else
        begin
          f^.track := 0; f^.data := 0;
          fdc_type1_done(m);
        end;
      end;
    end;
    $10: begin { seek }
      if fdc_drive_connected(f) then
      begin
        if f^.present[f^.cur_drive] <> 0 then
        begin
          if f^.data > f^.track then tracks := QWord(f^.data - f^.track)
          else tracks := QWord(f^.track - f^.data);
          f^.track := f^.data;
          fdc_schedule_type1(m, tracks);
        end
        else
        begin
          f^.track := f^.data;
          fdc_type1_done(m);
        end;
      end;
    end;
    $20, $30, $40, $50, $60, $70: begin { step variants }
      if fdc_drive_connected(f) then
      begin
        if (cmd and $10) <> 0 then
        begin
          if (cmd and $20) <> 0 then Inc(f^.track)
          else if f^.track > 0 then Dec(f^.track);
        end;
        if (cmd and $40) <> 0 then
        begin
          if f^.track < 255 then Inc(f^.track);
        end;
        if ((cmd and $20) <> 0) and ((cmd and $40) = 0) then
        begin
          if f^.track > 0 then Dec(f^.track);
        end;
        if f^.present[f^.cur_drive] <> 0 then fdc_schedule_type1(m, 1)
        else fdc_type1_done(m);
      end;
    end;
    $80, $90: begin { read sector }
      fdc_do_read_sector(m);
      f^.pending_cmd := 1;
    end;
    $A0, $B0: begin { write sector }
      fdc_do_write_sector(m);
      f^.pending_cmd := 1;
    end;
    $D0: begin { force interrupt }
      f^.status := f^.status and (not $01);
      f^.dma_active := 0;
      f^.pending_cmd := 0; { aborts a pending type-I completion too }
      if (cmd and $08) <> 0 then fdc_irq(m, 1) else fdc_irq(m, 0);
    end;
    $C0: begin { read address }
      fdc_do_read_address(m);
      f^.pending_cmd := 1;
    end;
    $E0: begin { read track }
      fdc_do_read_track(m);
      f^.pending_cmd := 1;
    end;
    $F0: begin { write track }
      fdc_do_write_track(m);
      f^.pending_cmd := 1;
    end;
  else
    fdc_complete_cmd(m);
  end;
end;

procedure fdc_acsi_exec(m: PMachine);
var
  f: PFdc;
  cmd: Byte;
  lba: LongWord;
  len: LongWord;
  n: Integer;
begin
  f := @m^.fdc;
  f^.acsi_buf_len := 0; f^.acsi_buf_pos := 0;
  if f^.hd_name = '' then begin fdc_irq(m, 1); Exit; end;
  cmd := f^.acsi_cmd[0] and $1F;
  lba := (LongWord(f^.acsi_cmd[1]) shl 16) or (LongWord(f^.acsi_cmd[2]) shl 8) or f^.acsi_cmd[3];
  len := f^.acsi_cmd[4];
  case cmd of
    $08, $28: begin { READ SECTOR }
      Seek(f^.hd_img, Int64(lba) * 512);
      BlockRead(f^.hd_img, f^.acsi_buf[0], SizeOf(f^.acsi_buf), n);
      f^.acsi_buf_len := n;
    end;
    $0A, $2A: begin fdc_irq(m, 1); Exit; end;
    $12: begin { INQUIRY }
      FillChar(f^.acsi_buf[0], 36, 0);
      f^.acsi_buf[0] := 0; f^.acsi_buf[2] := 0; f^.acsi_buf_len := 36;
      Move(PChar('VIBE    ')^, f^.acsi_buf[8], 8);
      Move(PChar('ATARI HD        ')^, f^.acsi_buf[16], 16);
    end;
    $00, $1A: f^.acsi_buf_len := 0;
  else
    f^.acsi_buf_len := 0;
  end;
  fdc_irq(m, 1);
end;

function fdc_read(m: PMachine; a: LongWord): Word;
var
  f: PFdc;
begin
  f := @m^.fdc;
  case a of
    $FF8600, $FF8604:
      begin
        if (f^.dma_mode and $10) <> 0 then Exit(f^.sector_count);
        if (f^.dma_mode and $08) <> 0 then
        begin
          if f^.acsi_buf_len > 0 then Exit(f^.acsi_buf[f^.acsi_buf_pos])
          else Exit(0);
        end;
        case (f^.dma_mode shr 1) and 3 of
          0: Exit(Word(f^.status));
          1: Exit(Word(f^.track));
          2: Exit(Word(f^.sector));
        else
          Exit(Word(f^.data));
        end;
      end;
    $FF8602, $FF8606:
      begin
        Result := $0001;
        if f^.sector_count <> 0 then Result := Result or $0002;
        if f^.drq <> 0 then Result := Result or $0004;
        Exit;
      end;
    $FF8609: Exit(Word((f^.dma_addr shr 16) and $FF));
    $FF860B: Exit(Word((f^.dma_addr shr 8) and $FF));
    $FF860D: Exit(Word(f^.dma_addr and $FF));
  else
    Result := $FFFF;
  end;
end;

procedure fdc_write(m: PMachine; a: LongWord; v: Word);
var
  f: PFdc;
begin
  f := @m^.fdc;
  case a of
    $FF8602, $FF8606:
      begin
        f^.dma_mode := v; { control/select word }
        Exit;
      end;
    $FF8600, $FF8604:
      begin
        if (f^.dma_mode and $10) <> 0 then begin f^.sector_count := v; Exit; end;
        if (f^.dma_mode and $08) <> 0 then
        begin { ACSI command byte }
          if f^.acsi_len < 10 then
          begin
            f^.acsi_cmd[f^.acsi_len] := v and $FF;
            Inc(f^.acsi_len);
          end;
          if f^.acsi_len = 6 then
            fdc_acsi_exec(m);
          Exit;
        end;
        case (f^.dma_mode shr 1) and 3 of
          0: { type-IV (force interrupt, 0xD0) is accepted even while
               busy: it aborts the command in progress }
            if ((f^.status and $01) = 0) or ((v and $F0) = $D0) then
              fdc_command(m, Byte(v));
          1: f^.track := v and $FF;
          2: f^.sector := v and $FF;
          3: f^.data := v and $FF;
        end;
        Exit;
      end;
    $FF8609: begin
      f^.dma_addr := (f^.dma_addr and $00FFFF) or (LongWord(v and $FF) shl 16);
      Exit;
    end;
    $FF860B: begin
      f^.dma_addr := (f^.dma_addr and $FF00FF) or (LongWord(v and $FF) shl 8);
      Exit;
    end;
    $FF860D: begin
      f^.dma_addr := (f^.dma_addr and $FFFF00) or (v and $FF);
      Exit;
    end;
  else
    Exit; { 0xFF860F modectl and pads: ignored }
  end;
end;

procedure fdc_advance(m: PMachine; cpu_cycles: QWord);
var
  f: PFdc;
begin
  f := @m^.fdc;
  { the C version also logs an index pulse once per revolution
    (DBG_EV_FDC_INDEX); Pascal has no debug event log, so only the
    functional timing (rotational latency) is mirrored here. }
  { deferred type-I completion (seek/step/restore with media) }
  if (f^.pending_cmd = 2) and (m^.cycles >= f^.cmd_done_cycle) then
  begin
    f^.pending_cmd := 0;
    fdc_type1_done(m);
  end;
  if f^.dma_active = 0 then Exit; { fast path: nothing happening }
  while cpu_cycles > 0 do
  begin
    Dec(cpu_cycles);
    fdc_tick(m);
  end;
end;

procedure fdc_tick(m: PMachine);
var
  f: PFdc;
  b: Byte;
  n: Integer;
  pos: Int64;
  meta: PStxSectorMeta;
  mask: Byte;
  i: Integer;
  d: Integer;
  idx: LongWord;
begin
  f := @m^.fdc;
  if (f^.dma_active <> 0) and (m^.cycles >= f^.byte_cycle) then
  begin
    if ((f^.cmd and $F0) = $80) or ((f^.cmd and $F0) = $90) then
      { gap before the next byte of a sector read (variable bit rate
        when the descriptor carries timing info) }
      f^.byte_cycle := m^.cycles + fdc_sector_byte_delay(m,
        (fdc_sector_size(f, f^.cur_drive) -
         LongWord(f^.sector_bytes_left)) + 1)
    else
      f^.byte_cycle := m^.cycles + fdc_byte_cycles(m); { 32 us per byte }
    if f^.dma_dir = 0 then
    begin
      b := 0;
      case f^.cmd and $F0 of
        $C0: { read address: 6 ID-field bytes }
          b := fdc_id_byte(m, LongWord(6 - f^.sector_bytes_left));
        $E0: { read track: raw image or synthesized track }
          b := fdc_track_byte(m, fdc_track_size(m) -
            LongWord(f^.sector_bytes_left));
      else
        if f^.present[f^.cur_drive] <> 0 then
          BlockRead(f^.img[f^.cur_drive], b, 1, n);
        { fuzzy bits: keep the bits the mask marks stable, randomize the
          rest (Hatari FDC_ReadSector_STX) }
        meta := stx_meta_find(f, f^.cur_drive, f^.track, f^.cur_side, f^.sector);
        if (meta <> nil) and ((meta^.flags and STX_SECTOR_FUZZY) <> 0) and
           (meta^.fuzzy_off <> STX_NO_FUZZY) then
        begin
          i := Integer(fdc_sector_size(f, f^.cur_drive)) - f^.sector_bytes_left;
          if meta^.fuzzy_off + LongWord(i) < f^.stx_fuzzy_size[f^.cur_drive] then
          begin
            mask := f^.stx_fuzzy[f^.cur_drive][meta^.fuzzy_off + LongWord(i)];
            b := Byte((b and mask) or (stx_fuzzy_rand(m, LongWord(i)) and (not mask)));
          end;
        end;
      end;
      bus_write8(m, f^.dma_addr and $FFFFFF, b);
    end
    else
    begin
      b := bus_read8(m, f^.dma_addr and $FFFFFF);
      if (f^.cmd and $F0) = $F0 then
      begin
        { write track: store into the save buffer }
        d := f^.cur_drive;
        idx := f^.wt_size[d] - LongWord(f^.sector_bytes_left);
        if (f^.wt_buf[d] <> nil) and (idx < f^.wt_size[d]) then
          f^.wt_buf[d][idx] := b;
      end
      else if f^.present[f^.cur_drive] <> 0 then
      begin
        pos := FilePos(f^.img[f^.cur_drive]);
        Seek(f^.img[f^.cur_drive],
             sector_offset(f, f^.cur_drive) +
             (Integer(fdc_sector_size(f, f^.cur_drive)) - f^.sector_bytes_left));
        BlockWrite(f^.img[f^.cur_drive], b, 1);
        Seek(f^.img[f^.cur_drive], pos);
      end;
    end;
    Inc(f^.dma_addr);
    Dec(f^.sector_bytes_left);
    if f^.sector_bytes_left <= 0 then
    begin
      f^.dma_active := 0;
      f^.drq := 0;
      if f^.sector_count > 0 then Dec(f^.sector_count);
      if (f^.cmd and $C0) = $80 then Inc(f^.sector); { type II only }
      if (f^.cmd and $F0) = $F0 then f^.wt_valid[f^.cur_drive] := 1;
      fdc_complete_cmd(m);
      f^.pending_cmd := 0;
    end;
  end;
end;

end.
