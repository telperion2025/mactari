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

procedure fdc_reset(m: PMachine);
procedure fdc_write(m: PMachine; a: LongWord; v: Word);
function  fdc_read(m: PMachine; a: LongWord): Word;
procedure fdc_tick(m: PMachine);
procedure fdc_advance(m: PMachine; cpu_cycles: QWord);
function  fdc_open_image(m: PMachine; drive: Integer; const path: string): Integer;
function  fdc_open_hd(m: PMachine; const path: string): Integer;
procedure fdc_close(m: PMachine);

implementation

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
  f^.cur_drive := 0; f^.cur_side := 0;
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
    if f^.present[i] <> 0 then
    begin
      Close(f^.img[i]);
      f^.present[i] := 0;
    end;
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

function fdc_open_image(m: PMachine; drive: Integer; const path: string): Integer;
var
  f: PFdc;
begin
  f := @m^.fdc;
  if (drive < 0) or (drive > 1) then Exit(-1);
  if f^.present[drive] <> 0 then
  begin
    Close(f^.img[drive]);
    f^.present[drive] := 0;
  end;
  if not open_rw(f^.img[drive], path) then Exit(-1);
  f^.img_name[drive] := path;
  f^.present[drive] := 1;
  detect_geom(f, drive);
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

procedure fdc_irq(m: PMachine; on_: Integer);
begin
  m^.fdc.irq := on_;
  mfp_set_gpip(m, 5, on_);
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
begin
  Result := (Int64(f^.track) * f^.geom_heads[drive] + f^.cur_side) *
            f^.geom_spt[drive] + (f^.sector - 1);
  Result := Result * ST_SECTOR;
end;

procedure fdc_do_read_sector(m: PMachine);
var
  f: PFdc;
begin
  f := @m^.fdc;
  if f^.present[f^.cur_drive] = 0 then
  begin
    f^.status := f^.status or $04;
    fdc_complete_cmd(m);
    Exit;
  end;
  Seek(f^.img[f^.cur_drive], sector_offset(f, f^.cur_drive) div 1);
  f^.sector_bytes_left := ST_SECTOR;
  f^.dma_active := 1;
  f^.drq := 1;
  f^.byte_cycle := m^.cycles + 16;
  f^.dma_dir := 0;
end;

procedure fdc_do_write_sector(m: PMachine);
var
  f: PFdc;
begin
  f := @m^.fdc;
  f^.sector_bytes_left := ST_SECTOR;
  f^.dma_active := 1;
  f^.drq := 1;
  f^.byte_cycle := m^.cycles + 16;
  f^.dma_dir := 1;
end;

procedure fdc_command(m: PMachine; cmd: Byte);
var
  f: PFdc;
begin
  f := @m^.fdc;
  f^.cmd := cmd;
  f^.status := f^.status or $01;
  if (cmd and $08) <> 0 then f^.motor := 1;
  case cmd and $F0 of
    $00: begin { restore }
      f^.track := 0; f^.data := 0;
      f^.status := (f^.status and (not $10)) or $04;
      fdc_complete_cmd(m);
    end;
    $10: begin { seek }
      f^.track := f^.data;
      f^.status := f^.status and (not $10);
      if f^.track = 0 then f^.status := f^.status or $04
      else f^.status := f^.status and (not $04);
      fdc_complete_cmd(m);
    end;
    $20, $30, $40, $50, $60, $70: begin { step variants }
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
      fdc_complete_cmd(m);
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
      if (cmd and $08) <> 0 then fdc_irq(m, 1) else fdc_irq(m, 0);
    end;
    $C0, $E0, $F0: fdc_complete_cmd(m);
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

function dma_status(f: PFdc): Word;
begin
  if f^.sector_count = 0 then Result := $01 else Result := $00;
end;

function fdc_read(m: PMachine; a: LongWord): Word;
var
  f: PFdc;
begin
  f := @m^.fdc;
  if a = $FF8604 then Exit(dma_status(f));
  if a = $FF8606 then
  begin
    if (f^.dma_mode and $100) <> 0 then Exit(dma_status(f));
    if (f^.dma_mode and $80) <> 0 then
    begin
      if f^.acsi_buf_len > f^.acsi_buf_pos then
      begin
        Result := f^.acsi_buf[f^.acsi_buf_pos];
        Inc(f^.acsi_buf_pos);
        Exit;
      end;
      Exit(0);
    end;
    case f^.cmd_sel of
      1: Exit(f^.track);
      2: Exit(f^.sector);
      3: Exit(f^.data);
    else
      Exit(f^.status);
    end;
  end;
  Result := $FFFF;
end;

procedure fdc_write(m: PMachine; a: LongWord; v: Word);
var
  f: PFdc;
begin
  f := @m^.fdc;
  if a = $FF8604 then begin f^.dma_mode := v and $1FF; Exit; end;
  if a = $FF8606 then
  begin
    if (f^.dma_mode and $100) <> 0 then begin f^.sector_count := v and $FF; Exit; end;
    if (f^.dma_mode and $80) <> 0 then
    begin
      if f^.acsi_len < 10 then
      begin
        f^.acsi_cmd[f^.acsi_len] := v and $FF;
        Inc(f^.acsi_len);
      end;
      if f^.acsi_len = 6 then
        fdc_acsi_exec(m);
      Exit;
    end;
    if (v and $80) <> 0 then
    begin
      f^.cmd_sel := (v shr 1) and 3;
      if (f^.cmd_sel = 0) and ((f^.status and $01) = 0) then
        fdc_command(m, Byte(v));
      Exit;
    end;
    case f^.cmd_sel of
      0: if (f^.status and $01) = 0 then fdc_command(m, Byte(v));
      1: f^.track := v and $FF;
      2: f^.sector := v and $FF;
      3: f^.data := v and $FF;
    end;
    Exit;
  end;
  if a = $FF8609 then f^.dma_addr := (f^.dma_addr and $00FFFF) or (LongWord(v and $FF) shl 16);
  if a = $FF860B then f^.dma_addr := (f^.dma_addr and $FF00FF) or (LongWord(v and $FF) shl 8);
  if a = $FF860D then f^.dma_addr := (f^.dma_addr and $FFFF00) or (v and $FF);
end;

procedure fdc_advance(m: PMachine; cpu_cycles: QWord);
var
  f: PFdc;
begin
  f := @m^.fdc;
  if f^.dma_active = 0 then Exit;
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
begin
  f := @m^.fdc;
  if (f^.dma_active <> 0) and (m^.cycles >= f^.byte_cycle) then
  begin
    f^.byte_cycle := m^.cycles + 8;
    if f^.dma_dir = 0 then
    begin
      b := 0;
      if f^.present[f^.cur_drive] <> 0 then
        BlockRead(f^.img[f^.cur_drive], b, 1, n);
      bus_write8(m, f^.dma_addr and $FFFFFF, b);
    end
    else
    begin
      b := bus_read8(m, f^.dma_addr and $FFFFFF);
      if f^.present[f^.cur_drive] <> 0 then
      begin
        pos := FilePos(f^.img[f^.cur_drive]);
        Seek(f^.img[f^.cur_drive],
             sector_offset(f, f^.cur_drive) + (ST_SECTOR - f^.sector_bytes_left));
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
      Inc(f^.sector);
      fdc_complete_cmd(m);
      f^.pending_cmd := 0;
    end;
  end;
end;

end.
