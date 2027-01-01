{ Copyright (c) 2026 Andrew Christison. GPL version 2 or later, see LICENSE. }
{ asm68k_main.pas — asm68k command line.  Ported from tools/asm68k/src/main.c
  Build: fpc -O2 asm68k_main.pas }
program asm68k_main;

{$mode objfpc}{$H+}

uses
  SysUtils, asm_types, asm68k;

procedure usage(const prog: string);
begin
  WriteLn(StdErr,
    'usage: ' + prog + ' [-c] [-O] [-o out] [-l list.txt] [-I incdir] file.s' + LineEnding +
    '  -c        object mode: emit a relocatable .o68 for ld68k' + LineEnding +
    '  -O        optimize: relax branches to .s when they fit' + LineEnding +
    '  -o FILE   output file (default: input name with .bin, or .o68 with -c)' + LineEnding +
    '  -l FILE   write a listing file' + LineEnding +
    '  -I DIR    add an include search directory');
end;

var
  out_, list_, input, incdir: string;
  outbuf: string;
  dot: Integer;
  objmode, optimize: Integer;
  i: Integer;
  arg: string;
  a: AsmState;
  f: File;
  wrc: Integer;
begin
  out_ := ''; list_ := ''; input := ''; incdir := '';
  objmode := 0; optimize := 0;

  i := 1;
  while i <= ParamCount do
  begin
    arg := ParamStr(i);
    if (arg = '-o') and (i + 1 <= ParamCount) then begin Inc(i); out_ := ParamStr(i); end
    else if (arg = '-l') and (i + 1 <= ParamCount) then begin Inc(i); list_ := ParamStr(i); end
    else if (arg = '-I') and (i + 1 <= ParamCount) then begin Inc(i); incdir := ParamStr(i); end
    else if arg = '-c' then objmode := 1
    else if arg = '-O' then optimize := 1
    else if (Length(arg) > 0) and (arg[1] = '-') then begin usage(ParamStr(0)); Halt(1); end
    else input := arg;
    Inc(i);
  end;
  if input = '' then begin usage(ParamStr(0)); Halt(1); end;

  if out_ = '' then
  begin
    outbuf := input;
    dot := 0;
    for i := Length(outbuf) downto 1 do
      if outbuf[i] = '.' then begin dot := i; Break; end;
    if (dot > 0) and (Pos('/', Copy(outbuf, dot, MaxInt)) = 0) then
      outbuf := Copy(outbuf, 1, dot - 1);
    if objmode <> 0 then out_ := outbuf + '.o68' else out_ := outbuf + '.bin';
  end;

  asm_init(a);
  a.incdir := incdir;
  a.object_mode := objmode;
  a.optimize := optimize;
  if list_ <> '' then
  begin
    Assign(a.listing, list_);
    {$I-} Rewrite(a.listing); {$I+}
    if IOResult <> 0 then
    begin
      WriteLn(StdErr, 'asm68k: cannot open listing ', list_);
      Halt(1);
    end;
    a.listing_open := True;
  end;

  if asm_file(a, input) <> 0 then
  begin
    WriteLn(StdErr, 'asm68k: ' + IntToStr(a.errors) + ' error(s), no output written');
    asm_free(a);
    Halt(1);
  end;

  Assign(f, out_);
  {$I-} Rewrite(f, 1); {$I+}
  if IOResult <> 0 then
  begin
    WriteLn(StdErr, 'asm68k: cannot open output ', out_);
    asm_free(a);
    Halt(1);
  end;
  if objmode <> 0 then wrc := asm_write_obj(a, f) else wrc := asm_write_bin(a, f);
  Close(f);
  if wrc <> 0 then
  begin
    WriteLn(StdErr, 'asm68k: error writing ', out_);
    asm_free(a);
    Halt(1);
  end;

  if objmode <> 0 then
    WriteLn(StdErr, 'asm68k: ' + input + ' -> ' + out_ + ' (object: ' +
      IntToStr(a.sec_img[0].size) + ' text + ' + IntToStr(a.sec_img[1].size) +
      ' data + ' + IntToStr(a.sec_pc[2]) + ' bss bytes, ' +
      IntToStr(a.prev.count) + ' symbols, ' + IntToStr(a.nrelocs) + ' relocs)')
  else
    WriteLn(StdErr, 'asm68k: ' + input + ' -> ' + out_ + ' (' +
      IntToStr(a.img.size) + ' bytes at $' + IntToHex(a.img.base, 6) + ', ' +
      IntToStr(a.prev.count) + ' symbols)');

  if a.listing_open then Close(a.listing);
  asm_free(a);
end.
