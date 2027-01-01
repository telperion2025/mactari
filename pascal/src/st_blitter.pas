{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE.
   Based in part on do_blit() in EmuTOS vdi/vdi_raster.c:
   Copyright 2002 Joachim Hoenig (blitter)
   Copyright 2003-2025 The EmuTOS development team
   GPL, version 2 or at your option any later version. }
{ st_blitter.pas — Atari ST blitter (STE/Mega ST), functional model.
  Ported from src/blitter.c.

  The blit algorithm is a direct port of do_blit() in EmuTOS vdi/vdi_raster.c
  (EmuTOS's own blitter emulator), extended with the HOP stage that do_blit()
  omits because EmuTOS always calls it with HOP_SOURCE_ONLY.
  Register map per EmuTOS include/blitter.h.

  Timing model: the blit runs to completion synchronously when BUSY is
  written to the status register.  y_count is consumed (decremented to 0)
  like the real hardware's line counter, so the CPU's `tas` polling
  write-back (which re-sets BUSY) cannot re-run a finished blit; x_count is
  preserved because it is a per-line reload value (EmuTOS vdi_line.c arms
  it once outside its per-plane loop).  The done interrupt (MFP GPIP3) is
  pulsed deferred via blitter_tick(). }
unit st_blitter;

{$mode objfpc}{$H+}

interface

uses
  st_types, st_sys, st_mfp;

procedure blitter_reset(m: PMachine);
function  blitter_read8(m: PMachine; a: LongWord): Byte;
function  blitter_read16(m: PMachine; a: LongWord): Word;
procedure blitter_write8(m: PMachine; a: LongWord; v: Byte);
procedure blitter_write16(m: PMachine; a: LongWord; v: Word);
procedure blitter_tick(m: PMachine);
procedure blitter_advance(m: PMachine; cpu_cycles: QWord);

implementation

const
  ADDR_MASK = $FFFFFF;

function rd16(m: PMachine; a: LongWord): Word;
begin
  Result := bus_read16(m, a and ADDR_MASK);
end;

procedure wr16(m: PMachine; a: LongWord; v: Word);
begin
  bus_write16(m, a and ADDR_MASK, v);
end;

{ Logic op: op bits select minterms bit0=S&D, bit1=S&~D, bit2=~S&D,
  bit3=~S&~D (table verbatim from EmuTOS do_blit / vdi_raster.c BM_* cases). }
function logic_op(op: Integer; s, d: Word): Word;
begin
  case op and $0F of
    0:  Result := 0;                       { BM_ALL_WHITE }
    1:  Result := s and d;                 { BM_S_AND_D }
    2:  Result := s and Word(not d);       { BM_S_AND_NOTD }
    3:  Result := s;                       { BM_S_ONLY }
    4:  Result := Word(not s) and d;       { BM_NOTS_AND_D }
    5:  Result := d;                       { BM_D_ONLY }
    6:  Result := s xor d;                 { BM_S_XOR_D }
    7:  Result := s or d;                  { BM_S_OR_D }
    8:  Result := Word(not s) and Word(not d); { BM_NOT_SORD }
    9:  Result := Word(not s) xor d;       { BM_NOT_SXORD }
    10: Result := Word(not d);             { BM_NOT_D }
    11: Result := s or Word(not d);        { BM_S_OR_NOTD }
    12: Result := Word(not s);             { BM_NOT_S }
    13: Result := Word(not s) or d;        { BM_NOTS_OR_D }
    14: Result := Word(not s) or Word(not d); { BM_NOT_SANDD }
  else
    Result := $FFFF;                       { BM_ALL_BLACK }
  end;
end;

procedure blitter_run(m: PMachine);
var
  b: PBlitter;
  src, dst: LongWord;
  src_x, src_y, dst_x, dst_y: Integer;
  skew, fxrs, nfsr, hop, op, lineno: Integer;
  yc, xc: LongWord;
  first, last: Boolean;
  src_in: LongWord;
  ht, s, d, r, mask, outw: Word;
begin
  b := @m^.blitter;
  src := b^.src_addr and ADDR_MASK;
  dst := b^.dst_addr and ADDR_MASK;
  src_x := b^.src_x_incr; src_y := b^.src_y_incr;
  dst_x := b^.dst_x_incr; dst_y := b^.dst_y_incr;
  skew := b^.skew and BLIT_SKEW_MASK;
  fxrs := b^.skew and BLIT_SKEW_FXSR;
  nfsr := b^.skew and BLIT_SKEW_NFSR;
  hop := b^.hop and $03; op := b^.op and $0F;
  lineno := b^.status and BLIT_STATUS_LINE;
  yc := b^.y_count;

  if (b^.x_count = 0) or (yc = 0) then Exit;

  while yc > 0 do
  begin
    Dec(yc);
    xc := b^.x_count;
    first := True;
    src_in := 0;
    ht := b^.halftone[lineno and $0F];
    while xc > 0 do
    begin
      last := (xc = 1);
      { read source into the 32-bit shift register (verbatim do_blit) }
      if src_x >= 0 then
      begin
        if first and (fxrs <> 0) then
        begin
          src_in := rd16(m, src);
          src := src + LongWord(LongInt(src_x));
        end;
        src_in := src_in shl 16;
        if last and (nfsr <> 0) then
          src := src - LongWord(LongInt(src_x))
        else
        begin
          src_in := src_in or rd16(m, src);
          if not last then src := src + LongWord(LongInt(src_x));
        end;
      end
      else
      begin
        if first and (fxrs <> 0) then
        begin
          src_in := rd16(m, src);
          src := src + LongWord(LongInt(src_x));
        end
        else
          src_in := src_in shr 16;
        if last and (nfsr <> 0) then
          src := src - LongWord(LongInt(src_x))
        else
        begin
          src_in := src_in or (LongWord(rd16(m, src)) shl 16);
          if not last then src := src + LongWord(LongInt(src_x));
        end;
      end;
      s := Word(src_in shr skew);
      { HOP: combine source with halftone before the logic op }
      case hop of
        BLIT_HOP_ALL_ONES:   s := $FFFF;
        BLIT_HOP_HALFTONE:   s := ht;
        BLIT_HOP_SOURCE:     begin end;
        BLIT_HOP_SRC_AND_HT: s := s and ht;
      end;
      d := rd16(m, dst);
      r := logic_op(op, s, d);
      { endmask: merge op result with destination }
      if first then mask := b^.endmask_1
      else if last then mask := b^.endmask_3
      else mask := b^.endmask_2;
      outw := Word((r and mask) or (d and Word(not mask)));
      wr16(m, dst, outw);
      if not last then dst := dst + LongWord(LongInt(dst_x));
      first := False;
      Dec(xc);
    end;
    if dst_y >= 0 then lineno := (lineno + 1) and $0F
    else lineno := (lineno + 15) and $0F;
    src := src + LongWord(LongInt(src_y));
    dst := dst + LongWord(LongInt(dst_y));
  end;

  b^.src_addr := src and ADDR_MASK;
  b^.dst_addr := dst and ADDR_MASK;
  b^.y_count := 0;                       { line counter consumed }
  b^.status := Byte((b^.status and $70) or lineno); { BUSY cleared, final line # }
  b^.done_pulse := 1;
end;

procedure blitter_reset(m: PMachine);
begin
  FillChar(m^.blitter, SizeOf(m^.blitter), 0);
end;

function reg_read16(b: PBlitter; off: LongWord): Word;
begin
  if off < $20 then Exit(b^.halftone[off shr 1]);
  case off of
    BLIT_SRC_X_INC:   Exit(Word(b^.src_x_incr));
    BLIT_SRC_Y_INC:   Exit(Word(b^.src_y_incr));
    BLIT_SRC_ADDR_HI: Exit(Word(b^.src_addr shr 16));
    BLIT_SRC_ADDR_LO: Exit(Word(b^.src_addr));
    BLIT_ENDMASK1:    Exit(b^.endmask_1);
    BLIT_ENDMASK2:    Exit(b^.endmask_2);
    BLIT_ENDMASK3:    Exit(b^.endmask_3);
    BLIT_DST_X_INC:   Exit(Word(b^.dst_x_incr));
    BLIT_DST_Y_INC:   Exit(Word(b^.dst_y_incr));
    BLIT_DST_ADDR_HI: Exit(Word(b^.dst_addr shr 16));
    BLIT_DST_ADDR_LO: Exit(Word(b^.dst_addr));
    BLIT_X_COUNT:     Exit(b^.x_count);
    BLIT_Y_COUNT:     Exit(b^.y_count);
    BLIT_HOP_OP:      Exit((Word(b^.hop) shl 8) or b^.op);
    BLIT_STATUS_SKEW: Exit((Word(b^.status) shl 8) or b^.skew);
  else
    Result := $FFFF;
  end;
end;

function blitter_read16(m: PMachine; a: LongWord): Word;
begin
  Result := reg_read16(@m^.blitter, (a - BLIT_BASE) and $3E);
end;

function blitter_read8(m: PMachine; a: LongWord): Byte;
var
  off: LongWord;
  w: Word;
begin
  off := (a - BLIT_BASE) and $3F;
  w := reg_read16(@m^.blitter, off and $3E);
  if (off and 1) <> 0 then Result := Byte(w and $FF)
  else Result := Byte(w shr 8);
end;

procedure reg_write16(m: PMachine; off: LongWord; v: Word);
var
  b: PBlitter;
begin
  b := @m^.blitter;
  if off < $20 then begin b^.halftone[off shr 1] := v; Exit; end;
  case off of
    BLIT_SRC_X_INC:   b^.src_x_incr := SmallInt(v);
    BLIT_SRC_Y_INC:   b^.src_y_incr := SmallInt(v);
    BLIT_SRC_ADDR_HI: b^.src_addr := (b^.src_addr and $FFFF) or (LongWord(v) shl 16);
    BLIT_SRC_ADDR_LO: b^.src_addr := (b^.src_addr and $FF0000) or v;
    BLIT_ENDMASK1:    b^.endmask_1 := v;
    BLIT_ENDMASK2:    b^.endmask_2 := v;
    BLIT_ENDMASK3:    b^.endmask_3 := v;
    BLIT_DST_X_INC:   b^.dst_x_incr := SmallInt(v);
    BLIT_DST_Y_INC:   b^.dst_y_incr := SmallInt(v);
    BLIT_DST_ADDR_HI: b^.dst_addr := (b^.dst_addr and $FFFF) or (LongWord(v) shl 16);
    BLIT_DST_ADDR_LO: b^.dst_addr := (b^.dst_addr and $FF0000) or v;
    BLIT_X_COUNT:     b^.x_count := v;
    BLIT_Y_COUNT:     b^.y_count := v;
    BLIT_HOP_OP:      begin b^.hop := Byte(v shr 8); b^.op := Byte(v); end;
    BLIT_STATUS_SKEW:
      begin
        b^.skew := Byte(v);
        b^.status := Byte(v shr 8);
        if (b^.status and BLIT_STATUS_BUSY) <> 0 then
        begin
          mfp_set_gpip(m, 3, 0);   { release done line on new start }
          blitter_run(m);
        end;
      end;
  end;
end;

procedure blitter_write16(m: PMachine; a: LongWord; v: Word);
begin
  reg_write16(m, (a - BLIT_BASE) and $3E, v);
end;

procedure blitter_write8(m: PMachine; a: LongWord; v: Byte);
var
  b: PBlitter;
  off: LongWord;
  w: Word;
begin
  b := @m^.blitter;
  off := (a - BLIT_BASE) and $3F;
  if off >= $3A then
  begin
    { byte-wide registers: HOP, OP, status, skew }
    case off of
      $3A: b^.hop := v;
      $3B: b^.op := v;
      $3C:
        begin
          b^.status := v;
          if (v and BLIT_STATUS_BUSY) <> 0 then
          begin
            mfp_set_gpip(m, 3, 0);
            blitter_run(m);
          end;
        end;
      $3D: b^.skew := v;
    end;
    Exit;
  end;
  { byte write into a word register: read-modify-write }
  w := reg_read16(b, off and $3E);
  if (off and 1) <> 0 then w := (w and $FF00) or v
  else w := (w and $00FF) or (Word(v) shl 8);
  reg_write16(m, off and $3E, w);
end;

procedure blitter_tick(m: PMachine);
var
  b: PBlitter;
begin
  b := @m^.blitter;
  if b^.done_pulse <> 0 then
  begin
    b^.done_pulse := 0;
    mfp_set_gpip(m, 3, 1);   { blitter done -> GPIP3 (active low) }
  end;
end;

procedure blitter_advance(m: PMachine; cpu_cycles: QWord);
begin
  { bulk advance: the blit itself runs synchronously on start }
  blitter_tick(m);
end;

end.
