{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ asm_image.pas — flat binary image with absolute-address writes and gap filling.
  Ported from tools/asm68k/src/image.c }
unit asm_image;

{$mode objfpc}{$H+}

interface

uses
  asm_types;

procedure image_init(var im: Image);
procedure image_free(var im: Image);
procedure image_put8(im: PImage; addr: LongWord; v: Byte);
procedure image_put16(im: PImage; addr: LongWord; v: Word);
procedure image_put32(im: PImage; addr: LongWord; v: LongWord);

implementation

procedure image_init(var im: Image);
begin
  im.data := nil;
  im.base := 0;
  im.size := 0;
  im.cap := 0;
end;

procedure image_free(var im: Image);
begin
  FreeMem(im.data);
  im.data := nil;
  im.base := 0;
  im.size := 0;
  im.cap := 0;
end;

procedure image_reserve(im: PImage; addr: LongWord; n: LongWord);
var
  shift, off, need, cap: LongWord;
begin
  if im^.size = 0 then
    im^.base := addr
  else if addr < im^.base then
  begin
    shift := im^.base - addr;
    need := im^.size + shift;
    if need > im^.cap then
    begin
      if im^.cap = 0 then cap := 256 else cap := im^.cap;
      while cap < need do cap := cap * 2;
      ReallocMem(im^.data, cap);
      im^.cap := cap;
    end;
    Move(im^.data^, PByte(PtrUInt(im^.data) + shift)^, im^.size);
    FillChar(im^.data^, shift, 0);
    im^.base := addr;
    im^.size := need;
    Exit;
  end;
  off := addr - im^.base;
  need := off + n;
  if need > im^.cap then
  begin
    if im^.cap = 0 then cap := 256 else cap := im^.cap;
    while cap < need do cap := cap * 2;
    ReallocMem(im^.data, cap);
    im^.cap := cap;
  end;
  if need > im^.size then
  begin
    FillChar(PByte(PtrUInt(im^.data) + im^.size)^, need - im^.size, 0);
    im^.size := need;
  end;
end;

procedure image_put8(im: PImage; addr: LongWord; v: Byte);
begin
  image_reserve(im, addr, 1);
  (im^.data + (addr - im^.base))^ := v;
end;

procedure image_put16(im: PImage; addr: LongWord; v: Word);
var
  o: LongWord;
begin
  image_reserve(im, addr, 2);
  o := addr - im^.base;
  (im^.data + o)^ := Byte(v shr 8);
  (im^.data + o + 1)^ := Byte(v and $FF);
end;

procedure image_put32(im: PImage; addr: LongWord; v: LongWord);
begin
  image_put16(im, addr, Word(v shr 16));
  image_put16(im, addr + 2, Word(v and $FFFF));
end;

end.
